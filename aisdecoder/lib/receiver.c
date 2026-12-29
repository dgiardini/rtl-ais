
/*
 *	receiver.c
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


//#include "config.h"

#include <string.h>
#include <time.h>

#include "receiver.h"
#include "hmalloc.h"
#include "filter.h"

static int sound_levellog=1;

receiver_on_level_changed on_sound_level_changed=NULL;

static float coeffs[]={
   2.5959e-55, 2.9479e-49, 1.4741e-43, 3.2462e-38, 3.1480e-33,
   1.3443e-28, 2.5280e-24, 2.0934e-20, 7.6339e-17, 1.2259e-13,
   8.6690e-11, 2.6996e-08, 3.7020e-06, 2.2355e-04, 5.9448e-03,
   6.9616e-02, 3.5899e-01, 8.1522e-01, 8.1522e-01, 3.5899e-01,
   6.9616e-02, 5.9448e-03, 2.2355e-04, 3.7020e-06, 2.6996e-08,
   8.6690e-11, 1.2259e-13, 7.6339e-17, 2.0934e-20, 2.5280e-24,
   1.3443e-28, 3.1480e-33, 3.2462e-38, 1.4741e-43, 2.9479e-49,
   2.5959e-55
};
#define COEFFS_L 36 


struct receiver *init_receiver(char name, int num_ch, int ch_ofs, int add_sample_num)
{
	struct receiver *rx;
	int i;

	rx = (struct receiver *) hmalloc(sizeof(struct receiver));
	memset(rx, 0, sizeof(struct receiver));

	rx->filter = filter_init(COEFFS_L, coeffs);

	for (i = 0; i < RX_PHASES; i++)
		protodec_initialize(&rx->decoder[i], NULL, name, add_sample_num, &rx->frames);

    rx->name = name;
	rx->num_ch = num_ch;
	rx->ch_ofs = ch_ofs;
#ifdef USE_PLL_BIT_SYNC
	rx->lastbit = 0;
	rx->pll = 0;
	rx->pllinc = 0x10000 / 5;
	rx->prev = 0;
#endif
	rx->last_levellog = 0;

	return rx;
}

void free_receiver(struct receiver *rx)
{
	int i;

	if (rx) {
		filter_free(rx->filter);
		for (i = 0; i < RX_PHASES; i++)
			protodec_deinit(&rx->decoder[i]);
		hfree(rx);
	}
}

/*
 * BIT SYNCHRONIZATION: when to read each bit
 *
 * The signal has 5 samples per bit (48000 / 9600). Only the ones near the
 * center of the bit are reliable, but the receiver doesn't know which they
 * are: every ship transmits with its own timing.
 *
 * There are two schemes, chosen at compile time:
 *
 *  - Multiphase bit sampling (default): try the 5 positions at once.
 *  - PLL (original, -DUSE_PLL_BIT_SYNC): a clock that is adjusted little
 *    by little with each signal transition. AIS bursts are short, and often
 *    part of the message is gone before the clock is aligned.
 */

#ifdef USE_PLL_BIT_SYNC

#define	INC	16

/* PLL BIT SYNC: the original scheme, one decoder fed by a recovered clock */
static void pll_bit_sync(struct receiver *rx, const float *filtered, int len)
{
	float out;
	int curr, bit;
	char b;
	int i;

	for (i = 0; i < len; i++) {
        rx->samplenum++;

		out = filtered[i];
		curr = (out > 0);
		
		if ((curr ^ rx->prev) == 1) {
			if (rx->pll < (0x10000 / 2)) {
				rx->pll += rx->pllinc / INC;
			} else {
				rx->pll -= rx->pllinc / INC;
			}
		}
		rx->prev = curr;

		rx->pll += rx->pllinc;

		if (rx->pll > 0xffff) {
			/* slice */
			bit = (out > 0);
			/* nrzi decode */
			b = !(bit ^ rx->lastbit);
			/* feed to the decoder */
			protodec_decode(&b, 1, rx->decoder, rx->samplenum);

			rx->lastbit = bit;
			rx->pll &= 0xffff;
		}
	}
}

#else

/*
 * MULTIPHASE BIT SAMPLING
 *
 * Samples are dealt in turns to 5 independent decoders, one per phase:
 *
 *   sample:   0  1  2  3  4 | 5  6  7  8  9 | 10 11 12 13 14
 *   phase:    0  1  2  3  4 | 0  1  2  3  4 |  0  1  2  3  4
 *             <--- bit ---> | <--- bit ---> | <--- bit ---->
 *
 * So each decoder gets one sample per bit, always at the same position:
 * decoder 2 gets samples 2, 7, 12... The bits may start at any phase, but
 * one decoder is always within half a sample (1/10 of a bit) of the center.
 *
 * There is no need to know which one it is: each decoder looks for its own
 * frames, and the CRC tells which are right. When several decoders get the
 * same frame, protodec_frame_end() lets only the first good one through.
 *
 * There is nothing to lock, so it works from the first bit of the burst.
 * The phase doesn't need to be corrected during a frame either: clock errors
 * of some tens of ppm are only a few hundredths of a bit in a 256 bit burst.
 *
 * CPU: each decoder runs once per bit, so there are 5 times more calls to
 * protodec_decode(), but the filters, the costly part, still run only once.
 */
static void multiphase_bit_sampling(struct receiver *rx, const float *filtered, int len)
{
	int i, bit, phase;
	char b;

	for (i = 0; i < len; i++) {
		rx->samplenum++;

		/* whose turn it is; kept in rx because a bit can be split
		 * between two buffers */
		phase = rx->phase;

		/* slice: positive is 1, negative is 0 */
		bit = (filtered[i] > 0);

		/* NRZI: no change is a 1, a change is a 0. Compare with the
		 * previous bit of this same phase (5 samples ago), not with
		 * the previous sample */
		b = !(bit ^ rx->lastbit[phase]);
		rx->lastbit[phase] = bit;

		/* each phase has its own decoder, with its own state */
		protodec_decode(&b, 1, &rx->decoder[phase], rx->samplenum);

		/* next sample, next phase: 0 1 2 3 4 0 1 2... */
		if (++rx->phase == RX_PHASES)
			rx->phase = 0;
	}
}

#endif

#define FILTERED_LEN 8192

void receiver_run(struct receiver *rx, short *buf, int len)
{
	short maxval = 0;
	int level_distance;
	float level;
	int rx_num_ch = rx->num_ch;
    float filtered[FILTERED_LEN];
	
	/* len is number of samples available in buffer for each
	 * channels - something like 1024, regardless of number of channels */
	
	buf += rx->ch_ofs;
	
	if (len > FILTERED_LEN)
		abort();

	maxval = filter_run_buf(rx->filter, buf, filtered, rx_num_ch, len);
	
#ifdef USE_PLL_BIT_SYNC
	pll_bit_sync(rx, filtered, len);		/* original scheme */
#else
	multiphase_bit_sampling(rx, filtered, len);
#endif

	/* calculate level, and log it */
	level = (float)maxval / (float)32768 * (float)100;
	level_distance = time(NULL) - rx->last_levellog;
	
    if (level > 95.0 && (level_distance >= 30 || level_distance >= sound_levellog)) {
        if (on_sound_level_changed != NULL) on_sound_level_changed(level, rx->ch_ofs, 1);
        time(&rx->last_levellog);
    } else if (sound_levellog != 0 && level_distance >= sound_levellog) {
        if (on_sound_level_changed != NULL) on_sound_level_changed(level, rx->ch_ofs, 0);
        time(&rx->last_levellog);
    }
}

