// ------------------------------------------------------------
// tcp_listener.c
// Written by Peter Schultz, hp@hpes.dk
// ------------------------------------------------------------
#include <getopt.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <pthread.h>
#include <sys/time.h>

#if defined (__WIN32__)
	#include <winsock2.h>
	#include <ws2tcpip.h>
#else
	#include <netdb.h>
	#include <sys/socket.h>
	#include <netinet/in.h>
    #include <arpa/inet.h>
	#include <sys/select.h>
	#include <fcntl.h>
#endif

// A client that disconnects while we are sending must not raise SIGPIPE
// (where MSG_NOSIGNAL is missing, SO_NOSIGPIPE is used if available)
#ifdef MSG_NOSIGNAL
	#define SEND_FLAGS MSG_NOSIGNAL
#else
	#define SEND_FLAGS 0
#endif

typedef struct t_sockIo {
	int sock;
	pthread_t thread_t;
	int sesion_active;
	int streaming;	// up to date: new messages are sent from add_nmea_ais_message()
	struct sockaddr_in cli_addr;
	char from_ip[20];
	struct t_sockIo *next;

} TCP_SOCK, *P_TCP_SOCK;

static int sockfd;
static int _debug_nmea = 0;
static int _debug = 0;
static int _tcp_keep_ais_time = 15;
static int _tcp_stream_forever = 0;
static int portno;
// protects both lists: clients and ais messages
pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;

// Linked list vars.
P_TCP_SOCK head = (P_TCP_SOCK) NULL;
P_TCP_SOCK end = (P_TCP_SOCK) NULL;

pthread_t tcp_listener_thread;

typedef struct t_ais_mess {
	char message[100];  // max on nmea message is 83 char's
	char *plmess;
	int length;
	unsigned long seq;	// order number, starts at 1
	struct timeval timestamp;
	struct t_ais_mess *next;

} AIS_MESS, *P_AIS_MESS;

// Linked list ais messages.
P_AIS_MESS ais_head = (P_AIS_MESS) NULL;
P_AIS_MESS ais_end = (P_AIS_MESS) NULL;
static unsigned long ais_last_seq = 0;

// Local Prototypes
P_TCP_SOCK init_node();
void add_node(P_TCP_SOCK new_node);
void delete_node(P_TCP_SOCK p);
int accept_c(P_TCP_SOCK p_tcp_sock);
int error_category(int rc);
static void *tcp_listener_fn(void *arg);
void *handle_remote_close(void *arg);
void delete_ais_node(P_AIS_MESS p);
void remove_old_ais_messages( );
static int send_saved_messages(P_TCP_SOCK t);
static int set_nonblocking(int s);

#include "tcp_listener.h"

int initTcpSocket(const char *portnumber, int debug_nmea, int tcp_keep_ais_time, int tcp_stream_forever) {

	_debug_nmea = debug_nmea;
	_tcp_keep_ais_time = tcp_keep_ais_time;
	_tcp_stream_forever = tcp_stream_forever;
	struct sockaddr_in serv_addr;
#if defined (__WIN32__)
	WSADATA wsaData;
	WORD wVersionRequested;
	wVersionRequested = MAKEWORD(2, 2);
	WSAStartup(wVersionRequested, &wsaData);
#endif
	if ((sockfd = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
		fprintf(stderr, "Failed to create socket! error %d\n", errno);
		return 0;
	}
#if !defined (__WIN32__)
	// allow restarting right away, while the old port is still in TIME_WAIT
	// (on Windows SO_REUSEADDR would let other programs steal the port)
	int reuse = 1;
	if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, (char *) &reuse, sizeof(reuse)) < 0)
		fprintf(stderr, "Warning: setsockopt(SO_REUSEADDR) failed, error %d\n", errno);
#endif
	memset((char *) &serv_addr, 0, sizeof(serv_addr));
	portno = atoi(portnumber);
	serv_addr.sin_family = AF_INET;
	serv_addr.sin_addr.s_addr = INADDR_ANY;
	serv_addr.sin_port = htons(portno);
	if (bind(sockfd, (struct sockaddr *) &serv_addr, sizeof(serv_addr)) < 0) {
		fprintf(stderr, "Failed to bind socket! error %d\n", errno);
		return 0;
	}

	if (listen(sockfd, MAX_TCP_CONNECTIONS) < 0) {
		fprintf(stderr, "listen failed with error %d\n", errno);
		return 0;
	}

	pthread_create(&tcp_listener_thread, NULL, tcp_listener_fn, (void *) NULL);

	return 1;
}

void closeTcpSocket() {

	// wait for socket shutdown complete
	shutdown( sockfd,2);
#if defined (__WIN32__)
	Sleep(3000);
	closesocket(sockfd);
#else
	sleep(3);
	close(sockfd);
#endif
}

// ------------------------------------------------------------
// The main listener loop thread
// ------------------------------------------------------------
static void *tcp_listener_fn(void *arg) {
	int rc;
	arg=arg; // not used, avoid compiling warnings
	P_TCP_SOCK t;

	fprintf(stderr, "Tcp listen port %d\nAis message timeout with %d\n", portno, _tcp_keep_ais_time);
	fprintf(stderr, "Tcp streaming of new messages %s\n", _tcp_stream_forever ? "ON" : "OFF (use -k to enable)");

	while (1) {

		t = init_node();

		rc = accept_c(t);

		if ( rc == -1)
			break;

		if (rc == -2) {
#if defined (__WIN32__)
			closesocket(t->sock);
#else		
			close(t->sock);
#endif		
			free(t);
			continue;
		}
		add_node(t);
		pthread_create(&t->thread_t, NULL, handle_remote_close, (void *) t);

	}
		shutdown( sockfd,2);
#if defined (__WIN32__)
		closesocket(t->sock);
#else		
		close(t->sock);
#endif		
	return 0;
	
	
}

// ------------------------------------------------------------
// Set a socket to non blocking mode
// ------------------------------------------------------------
static int set_nonblocking(int s) {
#if defined (__WIN32__)
	u_long on = 1;
	return ioctlsocket(s, FIONBIO, &on) == 0 ? 0 : -1;
#else
	int flags = fcntl(s, F_GETFL, 0);
	if (flags < 0)
		return -1;
	return fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0 ? -1 : 0;
#endif
}

// ------------------------------------------------------------
// Send the saved messages to a new client. They are copied with the
// lock held and sent without it, so a slow client only blocks its own
// thread. With -k, once there is nothing left to send the client is
// switched to streaming, under the same lock: no message is lost or
// repeated. Returns 0 if ok, -1 if the client must be closed.
// ------------------------------------------------------------
static int send_saved_messages(P_TCP_SOCK t) {
	unsigned long last_seq = 0;
	P_AIS_MESS m;
	char *buff;
	int len, sent, rc;

	pthread_mutex_lock(&lock);
	// get rid of old messages before send
	remove_old_ais_messages();

	while (1) {
		len = 0;
		for (m = ais_head; m != NULL; m = m->next)
			if (m->seq > last_seq)
				len += m->length;
		if (len == 0)
			break;

		buff = malloc(len);
		if (buff == NULL) {
			pthread_mutex_unlock(&lock);
			return -1;
		}
		len = 0;
		for (m = ais_head; m != NULL; m = m->next) {
			if (m->seq > last_seq) {
				memcpy(buff + len, m->plmess != NULL ? m->plmess : m->message, m->length);
				len += m->length;
			}
		}
		last_seq = ais_last_seq;
		pthread_mutex_unlock(&lock);

		// the socket is still in blocking mode here
		for (sent = 0; sent < len; sent += rc) {
			rc = send(t->sock, buff + sent, len - sent, SEND_FLAGS);
			if (rc <= 0) {
				free(buff);
				return -1;
			}
		}
		if( _debug)
			fprintf( stdout, "Sent %d bytes of saved messages to %s\n", len, t->from_ip);
		free(buff);

		pthread_mutex_lock(&lock);
		if (!_tcp_stream_forever)
			break;
	}

	rc = 0;
	if (_tcp_stream_forever) {
		rc = set_nonblocking(t->sock);
		if (rc == 0)
			t->streaming = 1;
	}
	pthread_mutex_unlock(&lock);
	return rc;
}

// ------------------------------------------------------------
// thread func for each client: sends the saved messages and then waits
// for the client to close. New messages (-k) are not sent from here, see
// add_nmea_ais_message()
// ------------------------------------------------------------
void *handle_remote_close(void *arg) {
	char buff[100];
	int rc, active;
	P_TCP_SOCK t = (P_TCP_SOCK) arg;
	struct timeval timeout;
	fd_set fds;

	// nobody joins this thread
	pthread_detach(pthread_self());

	active = (send_saved_messages(t) == 0);

	while (active) {
		FD_ZERO(&fds);
		FD_SET(t->sock, &fds);
		timeout.tv_sec = 1;
		timeout.tv_usec = 0;
		rc = select(t->sock + 1, &fds, NULL, NULL, &timeout);

		// add_nmea_ais_message() clears it if the client can't be served
		pthread_mutex_lock(&lock);
		active = t->sesion_active;
		pthread_mutex_unlock(&lock);
		if (!active || rc == 0)
			continue;
#if !defined (__WIN32__)
		if (rc < 0 && errno == EINTR)
			continue;
#endif
		if (rc < 0)
			break;

		rc = recv(t->sock, buff, sizeof(buff), 0);
		if (rc <= 0) {
			if( _debug)
				fprintf( stdout, "client %s closed the socket, rc=%d\n", t->from_ip, rc);
			break;
		}
		// Data from the client: ignored with -k, otherwise close the socket
		if (!_tcp_stream_forever)
			break;
	}

	// no more sends to this socket before closing it
	pthread_mutex_lock(&lock);
	t->streaming = 0;
	pthread_mutex_unlock(&lock);

	shutdown(t->sock, 2);
#if defined (__WIN32__)
		closesocket(t->sock);
#else		
		close(t->sock);
#endif		
	delete_node(t);
	return 0;
}



// ------------------------------------------------------------
// Accept call
// ------------------------------------------------------------
int accept_c(P_TCP_SOCK p_tcp_sock) {

	int optval = 1; // Keep alive
	socklen_t optlen = sizeof(optval);
	socklen_t clilen = sizeof(p_tcp_sock->cli_addr);

	/* wait for connection on local port.*/
	if ((p_tcp_sock->sock = accept(sockfd, (struct sockaddr*) &p_tcp_sock->cli_addr, &clilen)) < 0) {
		fprintf(stderr, "Failed to accept socket!, error = %d\n", errno);
		if( errno == 22) return -1;
		return error_category(errno);
	}

	if (setsockopt(p_tcp_sock->sock, SOL_SOCKET, SO_KEEPALIVE,(char *) &optval, optlen) < 0) {
		fprintf(stderr, "Failed to set option keepalive!, error = %d\n", errno);
		return error_category(errno);
	}

#if defined (SO_NOSIGPIPE)
	setsockopt(p_tcp_sock->sock, SOL_SOCKET, SO_NOSIGPIPE, (char *) &optval, optlen);
#endif
#if !defined (__WIN32__)
	// select() can't handle it
	if (p_tcp_sock->sock >= FD_SETSIZE) {
		fprintf(stderr, "Too many open sockets, client rejected\n");
		return -2;
	}
#endif

	sprintf(p_tcp_sock->from_ip, "%.*s", 19, inet_ntoa(p_tcp_sock->cli_addr.sin_addr));
	if (_debug) {
		fprintf(stdout, "connect from %s\n", p_tcp_sock->from_ip);
	}

	p_tcp_sock->sesion_active = 1;

	return 0;
}

// ------------------------------------------------------------
// Remove messages older than timeout. Call it with the lock held
// ------------------------------------------------------------
void remove_old_ais_messages( ) {
	struct timeval now;
	P_AIS_MESS temp_1;
	P_AIS_MESS temp;
	gettimeofday(&now, NULL);

	temp = ais_head;

	while (temp != NULL) {
		if ((int) (now.tv_sec - temp->timestamp.tv_sec) > _tcp_keep_ais_time) {
			if( _debug)
				fprintf(stdout, "remove mess <%.*s>, timeout %ld\n", temp->length, temp->message, (long) (now.tv_sec - temp->timestamp.tv_sec));
			temp_1 = temp->next;
			delete_ais_node(temp);
			temp = temp_1;
		} else {
			temp = temp->next;
		}
	}
}

// ------------------------------------------------------------
// save the ais message and, with -k, send it to all clients that are up
// to date. Called from the decoder: it must never block on a client
// ------------------------------------------------------------
int add_nmea_ais_message(const char * mess, unsigned int length) {

	P_AIS_MESS new_node;
	P_TCP_SOCK t;

	pthread_mutex_lock(&lock);

	// remove eventually old messages
	remove_old_ais_messages();

	// allocate an add the new message
	new_node = (P_AIS_MESS) malloc(sizeof(AIS_MESS));
	if (new_node == NULL) {
		pthread_mutex_unlock(&lock);
		return -1;
	}
	if (length>=sizeof(new_node->message)) {
		new_node->plmess = malloc(length);
		if(new_node->plmess == NULL) {
			free(new_node);
			pthread_mutex_unlock(&lock);
			return -1;
		} 
		strncpy(new_node->plmess, mess, length);
		new_node->message[0] = 0; // Just in case
	} else {
		new_node->plmess = NULL;
		strncpy(new_node->message, mess, length);
	}
	new_node->length = length;
	new_node->seq = ++ais_last_seq;
	gettimeofday(&new_node->timestamp, NULL);


	if (ais_head == NULL) {
		ais_head = new_node;
		ais_end = new_node;
	}
	ais_end->next = new_node;
	new_node->next = NULL;
	ais_end = new_node;

	for (t = head; t != NULL; t = t->next) {
		if (!t->streaming)
			continue;
		// Non blocking. On error, or if the client doesn't read and its
		// buffer is full, drop it: its thread closes the socket
		if (send(t->sock, mess, length, SEND_FLAGS) != (int) length) {
			fprintf(stderr, "Tcp client %s dropped: disconnected or too slow\n", t->from_ip);
			t->streaming = 0;
			t->sesion_active = 0;
		}
	}

	pthread_mutex_unlock(&lock);

	return 0;
}

// ------------------------------------------------------------
// deletes the specified node pointed to by 'p' from the list
// ------------------------------------------------------------
void delete_ais_node(P_AIS_MESS p) {
	P_AIS_MESS temp;
	P_AIS_MESS prev;

	temp = p;
	prev = ais_head;

	if (temp == prev) {
		ais_head = ais_head->next;
		if (ais_end == temp)
			ais_end = ais_end->next;
	} else {
		while (prev->next != temp) {
			prev = prev->next;
		}
		prev->next = temp->next;
		if (ais_end == temp)
			ais_end = prev;
	}
	if (p->plmess != NULL)
		free(p->plmess);
	free(p);
}

// ------------------------------------------------------------
// initnode : Allocates a theads data structure
// ------------------------------------------------------------
P_TCP_SOCK init_node() {
	P_TCP_SOCK ptr;

	ptr = (P_TCP_SOCK) malloc(sizeof(TCP_SOCK));

	memset(ptr, 0, sizeof(TCP_SOCK));

	if (ptr == NULL)
		return (P_TCP_SOCK) NULL;
	else {
		return ptr;
	}
}

// ------------------------------------------------------------
// adding to end of list.
// ------------------------------------------------------------
void add_node(P_TCP_SOCK new_node) {
	pthread_mutex_lock(&lock);
	if (head == NULL) {
		head = new_node;
		end = new_node;
	}
	end->next = new_node;
	new_node->next = NULL;
	end = new_node;
	pthread_mutex_unlock(&lock);
}

// ------------------------------------------------------------
// deletes the specified node pointed to by 'p' from the list
// ------------------------------------------------------------
void delete_node(P_TCP_SOCK p) {
	P_TCP_SOCK temp;
	P_TCP_SOCK prev;

	pthread_mutex_lock(&lock);
	temp = p;
	prev = head;

	if (temp == prev) {
		head = head->next;
		if (end == temp)
			end = end->next;
	} else {
		while (prev->next != temp) {
			prev = prev->next;
		}
		prev->next = temp->next;
		if (end == temp)
			end = prev;
	}
	free(p);
	pthread_mutex_unlock(&lock);

}

// ------------------------------------------------------------------
// Return error category. Some errors we can live with, some we can't
// ------------------------------------------------------------------
int error_category(int rc) {
#if defined (__WIN32__)
	rc=rc; 	    // Not used, avoid compiling warnings
	return -1; // Just work as sis
#else
	switch (rc) {
	// Fatal errors
	case EINVAL:		 	// The listen function was not invoked prior to accept.
	case ENOTSOCK:	    	// The descriptor is not a socket.
	case EOPNOTSUPP:	    // The referenced socket is not a type that supports connection-oriented service.
	case EPROTONOSUPPORT: 	// The specified protocol is not supported.
	case EPROTOTYPE:
	case EFAULT: 			// The addrlen parameter is too small or addr is not a valid part of the user address space.
	case EADDRINUSE:	    // The specified address is already in use.
		if( _debug)
			fprintf( stderr, "Socket fatal error: %d\n", rc);
		return -1;

	// Retry errors
	case ENETDOWN:	    	// The network subsystem has failed.
	case EINTR:				// The (blocking) call was canceled through.
	case EINPROGRESS:		// A blocking call is in progress, or the service provider is still processing a callback function.
	case EMFILE:			// The queue is nonempty upon entry to accept and there are no descriptors available.
	case ENOBUFS:			// No buffer space is available.
	case EWOULDBLOCK:		// The socket is marked as nonblocking and no connections are present to be accepted.
	case EALREADY:			// A nonblocking connect call is in progress on the specified socket.
	case EADDRNOTAVAIL: 	// The specified address is not available from the local machine.
	case EAFNOSUPPORT: 		// Addresses in the specified family cannot be used with this socket.
	case ECONNREFUSED:    	// The attempt to connect was forcefully rejected.
	case EISCONN:    		// The socket is already connected (connection-oriented sockets only).
	case ENETUNREACH:    	// The network cannot be reached from this host at this time.
	case ETIMEDOUT:			// Attempt to connect timed out without establishing a connection.
	case EACCES:			// Attempt to connect datagram socket to broadcast address failed because setsockopt option SO_BROADCAST is not enabled.
	case ECONNRESET:
		if( _debug)
			fprintf( stderr, "Socket retry error: %d\n", rc);
		return -2;

	default:
		// Fatal error
		if( _debug)
			fprintf( stderr, "Socket unknown error: %d\n", rc);
		return -1;

	}
#endif 
}

