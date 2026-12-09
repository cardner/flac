/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Half-band decimation; see halfband.h. */

#include "halfband.h"

#ifdef FLACX_HOST
#include <string.h>
#else
#include "rv_libc.h"
#endif

#define HB_Q 24

/* Coefficients at offsets +-1, +-3, ... in Q24; the centre is 1/2. From
 * `python3 host-test/halfband.py --table`; `--check` measures them. */

/* 127 taps: passband ripple 0.0003 dB to 20 kHz, rejection 90.5 dB at 88.2 kHz in */
static const int32_t hb_taps[] = {
    5334663, -1763068, 1039868, -723871, 543936, -426191,
    342280, -279006, 229405, -189458, 156681, -129448,
    106642, -87463, 71314, -57730, 46341, -36838,
    28962, -22486, 17212, -12965, 9588, -6942,
    4904, -3364, 2226, -1408, 839, -459,
    218, -78,
};
/* 27 taps: passband ripple 0.0003 dB to 20 kHz, rejection 89.6 dB at 176.4 kHz in */
static const int32_t hb_taps_early[] = {
    5207913, -1416057, 557046, -202266, 57379, -10087,
    376,
};

#define PAIRS(t) (sizeof(t) / sizeof(t)[0])

/* One output frame from the windows centred on `c`, c[-half .. half] in
 * the left ring and the same place in the right ring, which follows it: the
 * two channels share each coefficient load. Inputs are at most 30 bits with
 * sign, so a pair's sum fits 31 and the products and their sum stay far
 * inside 64 bits. -O2: at -Os GCC turns the pointer walk back into indexed
 * loads with a multiply. */
__attribute__((optimize("O2")))
static void fir(const int32_t *c, const int32_t *taps, uint32_t pairs, int32_t *a, int32_t *b)
{
    enum { RIGHT = 2 * HB_RING }; /* ring[1] - ring[0] */
    int64_t l = (int64_t)c[0] << (HB_Q - 1);
    int64_t r = (int64_t)c[RIGHT] << (HB_Q - 1);
    const int32_t *lo = c - 1, *hi = c + 1;
    do {
        int64_t t = *taps++;
        l += t * (lo[0] + hi[0]);
        r += t * (lo[RIGHT] + hi[RIGHT]);
        lo -= 2;
        hi += 2;
    } while (--pairs);
    *a = (int32_t)((l + (1 << (HB_Q - 1))) >> HB_Q);
    *b = (int32_t)((r + (1 << (HB_Q - 1))) >> HB_Q);
}

/* Feeds one frame into stage `k`, and what it completes into the stages
 * after it; a frame out of the last stage goes to **out. */
static void push(struct hb *h, uint32_t k, int32_t a, int32_t b, int32_t **out)
{
    for (;;) {
        struct hb_stage *st = &h->st[k];
        uint32_t j = st->next_in++;
        uint32_t i = j & (HB_RING - 1);
        st->ring[0][i] = st->ring[0][i + HB_RING] = a;
        st->ring[1][i] = st->ring[1][i + HB_RING] = b;
        if (j != 2 * st->next_out + st->half)
            return;
        st->next_out++;
        /* The window, inputs j - 2 half .. j, is contiguous from where its
         * first input sits in the first copy; its centre is input j - half. */
        uint32_t c = ((j - 2 * st->half) & (HB_RING - 1)) + st->half;
        fir(&st->ring[0][c], st->taps, st->pairs, &a, &b);
        if (++k == h->stages) {
            (*out)[0] = a;
            (*out)[1] = b;
            *out += 2;
            return;
        }
    }
}

uint32_t hb_output_count(uint32_t n, uint32_t stages)
{
    while (stages--)
        n = n / 2 + (n & 1);
    return n;
}

void hb_init(struct hb *h, uint32_t stages)
{
    h->stages = stages;
    for (uint32_t k = 0; k < stages; k++) {
        struct hb_stage *st = &h->st[k];
        int last = k + 1 == stages;
        st->taps = last ? hb_taps : hb_taps_early;
        st->pairs = last ? PAIRS(hb_taps) : PAIRS(hb_taps_early);
        st->half = 2 * st->pairs - 1;
    }
    hb_reset(h, 0);
}

uint32_t hb_reset(struct hb *h, uint32_t first_out)
{
    uint32_t m = first_out;
    for (uint32_t k = h->stages; k-- > 0;) {
        struct hb_stage *st = &h->st[k];
        memset(st->ring, 0, sizeof st->ring);
        st->next_out = m;
        m = 2 * m > st->half ? 2 * m - st->half : 0;
        st->next_in = m;
        st->in_total = HB_UNKNOWN;
    }
    return m;
}

uint32_t hb_push(struct hb *h, const int32_t *left, const int32_t *right, uint32_t n,
                 int32_t *out)
{
    int32_t *o = out;
    for (uint32_t i = 0; i < n; i++)
        push(h, 0, left[i], right[i], &o);
    return (uint32_t)(o - out) / 2;
}

uint32_t hb_flush(struct hb *h, int32_t *out, uint32_t cap, int *done)
{
    int32_t *o = out;
    *done = 0;
    uint32_t k = 0;
    /* A zero fed to stage k can complete one output in each later stage. */
    while ((uint32_t)(o - out) / 2 + h->stages <= cap) {
        struct hb_stage *st = &h->st[k];
        /* Everything before stage k is done, so its input is complete. */
        if (st->in_total == HB_UNKNOWN)
            st->in_total = st->next_in;
        if (st->next_out >= hb_output_count(st->in_total, 1)) {
            if (++k == h->stages) {
                *done = 1;
                break;
            }
            continue;
        }
        push(h, k, 0, 0, &o);
    }
    return (uint32_t)(o - out) / 2;
}
