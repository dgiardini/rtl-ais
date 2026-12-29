
/*
 *	receiver.h
 *
 *	(c) Ruben Undheim 2008
 *	(c) Heikki Hannikainen 2008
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


#ifndef INC_RECEIVER_H
#define INC_RECEIVER_H
#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>

#include "protodec.h"
#include "callbacks.h"

/*
 * Number of decoders per channel (see BIT SYNCHRONIZATION in receiver.c).
 * Multiphase bit sampling uses one for each sample of a bit: 48000 / 9600 = 5.
 * The original PLL picks a single sample per bit, so it needs only one.
 */
#ifdef USE_PLL_BIT_SYNC
#define RX_PHASES 1
#else
#define RX_PHASES 5

/*
 * How many samples are averaged to estimate the frequency offset (see
 * FREQUENCY OFFSET in receiver.c). They have to be:
 *  - multiples of 4 bits, the period of the preamble.
 *  - RX_HOLD multiple of RX_HUNT, so both thresholds use the same scale.
 *  - shorter than the 15 bits needed to detect a preamble, so that nothing
 *    but preamble gets into the average.
 */
#define RX_HUNT (4 * RX_PHASES)		/* 4 bits, while looking for a preamble */
#define RX_HOLD (8 * RX_PHASES)		/* 8 bits, once found, for the whole frame */
#endif

struct receiver {
	struct filter *filter;
	char name;
	int num_ch;
	int ch_ofs;
#ifdef USE_PLL_BIT_SYNC
	int lastbit;
	unsigned int pll;
	unsigned int pllinc;
	int prev;
#else
	int phase;			/* phase of the next sample: 0 to RX_PHASES - 1 */
	int lastbit[RX_PHASES];		/* previous bit of each phase, for NRZI */
	int history[RX_HOLD];		/* last samples of the channel, circular */
	int history_pos;		/* where the next one goes (the oldest is there) */
	int sum_hunt;			/* sum of the last RX_HUNT samples */
	int sum_hold;			/* sum of the last RX_HOLD samples */
	int center[RX_PHASES];		/* slicer threshold of each phase * RX_HOLD */
#endif
	struct demod_state_t decoder[RX_PHASES];
	struct frame_group frames;	/* shared by all the decoders of the channel */
	time_t last_levellog;
    unsigned long samplenum;
};

extern struct receiver *init_receiver(char name, int num_ch, int ch_ofs, int add_sample_num);
extern void free_receiver(struct receiver *rx);

extern void receiver_run(struct receiver *rx, short *buf, int len);

#ifdef __cplusplus
}
#endif
#endif
