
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
 *
 *
 * FREQUENCY OFFSET
 *
 * The problem: after the FM demodulator the value of a sample is the
 * frequency of the signal: above the channel center is positive, below is
 * negative. So a bit is read by comparing the sample with 0. But neither the
 * transmitter nor the dongle are exactly on frequency, and that error moves
 * the whole signal up or down:
 *
 *      on frequency               off frequency
 *
 *                                  __    __       <- 1
 *       __    __       <- 1       /  \  /  \
 *   0 -/--\--/--\--             /    \/    \      <- 0, too close to the limit
 *     /    \/    \    <- 0   0 ------------------
 *
 * With a small error one of the two levels is closer to 0 and some noise is
 * enough to read it wrong. With a big one all the bits are read as 1 (or 0).
 * Every ship has its own error, so -p (ppm) can't correct them all.
 *
 * The fix: compare with the center of the signal of each burst, instead of
 * with 0. The center is measured in the preamble, the fixed pattern that
 * starts every AIS message. On the air it is 2 bits high and 2 bits low:
 *
 *    1  1  0  0  1  1  0  0  1  1  0  0 ...
 *   <- 4 bits -><- 4 bits -><- 4 bits ->
 *
 * Every 4 bits there are as many high samples as low ones. They cancel out in
 * the average, and what is left is the offset. It doesn't matter where the 4
 * bits start, so one average is good for all the phases.
 *
 * Step by step, for each sample:
 *
 *  1. Update the sums of the last 4 and 8 bits.
 *  2. If this phase is still looking for a preamble, its threshold is the
 *     average of the last 4 bits: short, to be ready soon after the burst
 *     starts.
 *  3. Compare the sample with the threshold to get the bit, and decode it.
 *  4. If that bit completed the preamble, change the threshold to the average
 *     of the last 8 bits: longer, so less noisy.
 *  5. From there to the end of the frame the threshold is not touched. The
 *     data doesn't have as many ones as zeros, so its average is not the
 *     offset. When the frame ends or is dropped, the phase goes back to 2.
 *
 * CPU: each sum needs one addition and one subtraction per sample, whatever
 * its length is, and there are no divisions: instead of comparing the sample
 * with sum / RX_HOLD, sample * RX_HOLD is compared with the sum.
 */
static void multiphase_bit_sampling(struct receiver *rx, const float *filtered, int len)
{
	int i, bit, phase, sample, pos, oldest_hunt;
	struct demod_state_t *d;
	char b;

	for (i = 0; i < len; i++) {
		rx->samplenum++;

		/* whose turn it is; kept in rx because a bit can be split
		 * between two buffers */
		phase = rx->phase;
		d = &rx->decoder[phase];

		/* Step 1: running sums. Add the new sample and subtract the one
		 * that is now too old: 8 bits ago for sum_hold (it is where the
		 * new one goes) and 4 bits ago for sum_hunt. They are integers
		 * because with floats the rounding errors would pile up. */
		sample = (int)filtered[i];
		pos = rx->history_pos;
		oldest_hunt = pos - RX_HUNT;
		if (oldest_hunt < 0)
			oldest_hunt += RX_HOLD;		/* circular buffer */
		rx->sum_hold += sample - rx->history[pos];
		rx->sum_hunt += sample - rx->history[oldest_hunt];
		rx->history[pos] = sample;
		if (++rx->history_pos == RX_HOLD)
			rx->history_pos = 0;

		/* Step 2: no preamble yet (ST_SKURR), so the threshold follows
		 * the last 4 bits. center is always average * RX_HOLD, and here
		 * the sum is only of RX_HUNT samples: scale it. */
		if (d->state == ST_SKURR)
			rx->center[phase] = rx->sum_hunt * (RX_HOLD / RX_HUNT);

		/* Step 3: slice. Above the center is 1, below is 0. It is
		 * sample > center / RX_HOLD, without the division. */
		bit = (sample * RX_HOLD > rx->center[phase]);

		/* NRZI: no change is a 1, a change is a 0. Compare with the
		 * previous bit of this same phase (5 samples ago), not with
		 * the previous sample */
		b = !(bit ^ rx->lastbit[phase]);
		rx->lastbit[phase] = bit;

		/* each phase has its own decoder, with its own state */
		if (d->state == ST_SKURR) {
			protodec_decode(&b, 1, d, rx->samplenum);

			/* Step 4: this bit completed the preamble. The last 8
			 * bits are all preamble: use their average. */
			if (d->state == ST_PREAMBLE)
				rx->center[phase] = rx->sum_hold;
		} else {
			/* Step 5: inside a frame, center stays as it is */
			protodec_decode(&b, 1, d, rx->samplenum);
		}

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

