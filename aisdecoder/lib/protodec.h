
/*
 *	protodec.h
 *
 *	(c) Ruben Undheim 2008
 *
 *    This program is free software; you can redistribute it and/or modify
 *    it under the terms of the GNU General Public License as published by
 *    the Free Software Foundation; either version 2 of the License, or
 *    (at your option) any later version.
 *
 *    This program is distributed in the hope that it will be useful,
 *    but WITHOUT ANY WARRANTY; without even the implied warranty of
 *    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *    GNU General Public License for more details.
 *
 *    You should have received a copy of the GNU General Public License
 *    along with this program; if not, write to the Free Software
 *    Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */


#ifndef INC_PROTODEC_H
#define INC_PROTODEC_H

#define ST_SKURR 1
#define ST_PREAMBLE 2
#define ST_STARTSIGN 3
#define ST_DATA 4
#define ST_STOPSIGN 5

#define DEMOD_BUFFER_LEN 450
#define MAX_AIS_PACKET_TYPE 27
#define NMEABUFFER_LEN 128

/* Outcome of a frame, worst to best */
#define FRAME_WRONG_SIZE 0
#define FRAME_WRONG_CRC 1
#define FRAME_OK 2

/* Shared by all the decoders that listen to the same channel, each one
 * with a different sampling phase */
struct frame_group {
	int count[3];		/* frames by outcome (FRAME_*) */
	unsigned char seqnr;
	int seen;		/* there was a previous frame */
	unsigned char best;	/* best outcome for the last frame */
	unsigned long last_end;	/* sample number where it ended */
};

struct demod_state_t {
	char chanid;
	int state;
	unsigned int offset;
	int nskurr, npreamble, nstartsign, ndata, nstopsign;
	
	int antallenner;
	unsigned char *buffer;
	unsigned char *rbuffer;
	char *tbuffer;
	int bufferpos;
	char last;
	int antallpreamble;
	int bitstuff;
	struct frame_group *group;

    unsigned long startsample;
    int add_sample_num;

	struct serial_state_t *serial;
	
	char *nmea;
};

void protodec_initialize(struct demod_state_t *d, struct serial_state_t *serial, char chanid, int add_sample_num, struct frame_group *group);
void protodec_deinit(struct demod_state_t *d);
void protodec_reset(struct demod_state_t *d);
void protodec_getdata(int bufferlengde, struct demod_state_t *d);
void protodec_decode(char *in, int count, struct demod_state_t *d, unsigned long samplenum);

#endif
