/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Decimation by 2, 4 or 8 for streams above what Apple's player accepts
 * (48 kHz): a cascade of half-band FIR stages over stereo int32 samples.
 *
 * Each stage is a linear-phase half-band filter (host-test/halfband.py
 * designs and measures them: 0.0003 dB ripple to 20 kHz, about 90 dB
 * rejection of what would fold into 0-20 kHz): 127 taps for the last stage,
 * whose transition band is narrow, and 27 for the stages before it, whose
 * band is wide. Output m of a stage is centred on input 2m,
 * so there is no delay: output sample m of the cascade is source sample
 * m << stages. Samples before the stream's start and after its end count as
 * zero, so the output has exactly ceil(n / 2) samples per stage.
 *
 * Built as ARM: the 64-bit multiply-accumulate is one instruction there. */

#ifndef HALFBAND_H
#define HALFBAND_H

#include <stdint.h>

#define HB_MAX_STAGES 3
#define HB_RING 128               /* holds the longest window, 127 inputs */
#define HB_UNKNOWN 0xffffffffu

struct hb_stage {
    int32_t ring[2][2 * HB_RING]; /* each input stored twice: windows are contiguous */
    uint32_t next_in;             /* index of the next input */
    uint32_t next_out;            /* index of the next output */
    uint32_t in_total;            /* inputs there are, or HB_UNKNOWN */
    const int32_t *taps;          /* Q24, at offsets 1, 3, ..., half */
    uint32_t pairs, half;         /* half = 2 pairs - 1 */
};

struct hb {
    uint32_t stages;
    struct hb_stage st[HB_MAX_STAGES];
};

/* Sets up `stages` stages (1 to HB_MAX_STAGES), ready for output 0. */
void hb_init(struct hb *h, uint32_t stages);

/* Prepares to produce output from `first_out` on. Returns the source sample
 * to feed from: far enough back that every output is computed from real
 * input, as if the stream had played from its start. */
uint32_t hb_reset(struct hb *h, uint32_t first_out);

/* Feeds `n` source frames (`left`, `right`). Writes the outputs they
 * complete to `out`, interleaved, and returns how many frames: at most
 * (n >> stages) + stages. */
uint32_t hb_push(struct hb *h, const int32_t *left, const int32_t *right, uint32_t n,
                 int32_t *out);

/* After the source's last frame: the outputs still owed, up to `cap`
 * frames. Sets *done once every output has been written. */
uint32_t hb_flush(struct hb *h, int32_t *out, uint32_t cap, int *done);

/* Samples out of `n` in: ceil(n / 2) per stage. */
uint32_t hb_output_count(uint32_t n, uint32_t stages);

#endif
