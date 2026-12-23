CFLAGS?=-O2 -g -Wall  
CFLAGS+= -I./aisdecoder -I ./aisdecoder/lib -I./tcp_listener 
LD_EXTRA_PATHS= -L /usr/lib/arm-linux-gnueabihf -L /usr/lib/i386-linux-gnu -L /usr/lib/x86_64-linux-gnu
LDFLAGS+=-lpthread -lm $(LD_EXTRA_PATHS)
ifeq ($(PREFIX),)
    PREFIX := /usr/local
endif
UNAME := $(shell uname)
# Windows builds (MSYS/MinGW/Cygwin) report e.g. MINGW64_NT-10.0
IS_WINDOWS := $(filter MINGW% MSYS% CYGWIN%,$(UNAME))
ifeq ($(IS_WINDOWS)$(filter Darwin,$(UNAME)),)
#Conditional for Linux and other Unix-like systems (GNU/Hurd, *BSD...)
CFLAGS+= $(shell pkg-config --cflags librtlsdr)
LD_LIBRTLSDR=$(shell pkg-config --libs librtlsdr)
#Ugly hack. Check if the output of pkg-config is long enough to be valid
LD_LIBRTLSDR_LENGTH := $(shell echo "$(LD_LIBRTLSDR)" | wc -c)
ifeq ($(shell test $(LD_LIBRTLSDR_LENGTH) -gt 13; echo $$?),0)
#The  pkg-config output seem to be ok, let's use it
	LDFLAGS+=$(shell pkg-config --libs librtlsdr)
else
#The  pkg-config output seem to be too short, use the default lib name and default paths
	LDFLAGS+=-lrtlsdr
endif

else
#
#ADD THE CORRECT PATH FOR LIBUSB AND RTLSDR
#TODO:
#    CMAKE will be much better or create a conditional pkg-config


# RTLSDR
RTLSDR_INCLUDE=/tmp/rtl-sdr/include
RTLSDR_LIB=/tmp/rtl-sdr/build/src

# LIBUSB
LIBUSB_INCLUDE=/tmp/libusb/include/libusb-1.0
LIBUSB_LIB=/tmp/libusb/lib

ifeq ($(UNAME),Darwin)
#Conditional for OSX
CFLAGS+= -I/usr/local/include/ -I/opt/homebrew/include -I$(LIBUSB_INCLUDE) -I$(RTLSDR_INCLUDE)
LDFLAGS+= -L/usr/local/lib -L/opt/homebrew/lib -L$(LIBUSB_LIB) -L$(RTLSDR_LIB) -lrtlsdr -lusb-1.0 
else
#Conditional for Windows
ifneq ($(MSYSTEM_PREFIX),)
# MSYS2 (sets MSYSTEM_PREFIX): rtl-sdr built in C:\tmp\rtl-sdr, libusb from
# the MSYS2 package of the current environment (/usr, /mingw64, ...)
RTLSDR_INCLUDE=/c/tmp/rtl-sdr/include
RTLSDR_LIB=/c/tmp/rtl-sdr/build/src
LIBUSB_INCLUDE=$(MSYSTEM_PREFIX)/include/libusb-1.0
LIBUSB_LIB=$(MSYSTEM_PREFIX)/lib
endif
# Old MSYS 1.0 / MinGW (Windows XP builds) uses the /tmp paths above
CFLAGS+=-I $(LIBUSB_INCLUDE) -I $(RTLSDR_INCLUDE)
LDFLAGS+=-L$(LIBUSB_LIB) -L$(RTLSDR_LIB) -L/usr/lib -lusb-1.0 -lrtlsdr
# Only native MinGW builds use Winsock; MSYS/Cygwin use their POSIX sockets
ifneq ($(filter MINGW%,$(UNAME)),)
LDFLAGS+=-lWs2_32
endif
endif


endif

CC?=gcc
SOURCES= \
	main.c rtl_ais.c convenience.c \
	./aisdecoder/aisdecoder.c \
	./aisdecoder/sounddecoder.c \
	./aisdecoder/lib/receiver.c \
	./aisdecoder/lib/protodec.c \
	./aisdecoder/lib/hmalloc.c \
	./aisdecoder/lib/filter.c \
	./tcp_listener/tcp_listener.c

OBJECTS=$(SOURCES:.c=.o)
EXECUTABLE=rtl_ais

all: $(SOURCES) $(EXECUTABLE)
    
$(EXECUTABLE): $(OBJECTS) 
	$(CC) $(OBJECTS) -o $@ $(LDFLAGS)

.c.o:
	$(CC) -c $< -o $@ $(CFLAGS)

clean:
	rm -f $(OBJECTS) $(EXECUTABLE) $(EXECUTABLE).exe

install:
	install -d -m 755 $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(EXECUTABLE) "$(DESTDIR)$(PREFIX)/bin/"


