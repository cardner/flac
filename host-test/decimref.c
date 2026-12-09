/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Reference for src/halfband.c: decimates a whole signal at once, as the
 * definition reads, with none of the streaming code's ring, cascade, flush
 * or seek state. Only the coefficients are shared (halfband.py checks them).
 *
 *   decimref STAGES CHANNELS FROM IN.raw
 *
 * IN.raw is the source as sox writes it with `-e signed -b 32` (left-
 * justified 32-bit samples, interleaved). Prints the FNV-1a hash of the
 * S16 stereo output from output frame FROM on, truncated without dither,
 * and the output frame count: what `flac2wav --no-dither` and `demuxtest
 * --no-dither` must print. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/halfband.c" /* hb_taps, hb_taps_early, HB_Q */

#define DEPTH 29 /* the decoder left-justifies samples to 29 bits (decoder.h) */

/* y[m] = sum over t of h[t] x[2m + t], x = 0 outside [0, n). */
static int32_t *stage(const int32_t *x, uint32_t n, uint32_t *out_n, const int32_t *h, int pairs)
{
    uint32_t m_n = n / 2 + (n & 1);
    int32_t *y = malloc((m_n ? m_n : 1) * sizeof *y);
    for (uint32_t m = 0; m < m_n; m++) {
        int64_t c = 2 * (int64_t)m;
        int64_t acc = (int64_t)x[c] * (1 << (HB_Q - 1));
        for (int k = 0; k < pairs; k++) {
            int64_t d = 2 * k + 1;
            int64_t lo = c - d >= 0 ? x[c - d] : 0;
            int64_t hi = c + d < (int64_t)n ? x[c + d] : 0;
            acc += (int64_t)h[k] * (lo + hi);
        }
        y[m] = (int32_t)((acc + (1 << (HB_Q - 1))) >> HB_Q);
    }
    *out_n = m_n;
    return y;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: decimref STAGES CHANNELS FROM IN.raw\n");
        return 2;
    }
    uint32_t stages = (uint32_t)atoi(argv[1]), channels = (uint32_t)atoi(argv[2]);
    uint32_t from = (uint32_t)strtoul(argv[3], NULL, 0);
    FILE *f = fopen(argv[4], "rb");
    if (!f || (channels != 1 && channels != 2))
        return 2;
    fseek(f, 0, SEEK_END);
    uint32_t n = (uint32_t)(ftell(f) / 4 / channels);
    fseek(f, 0, SEEK_SET);
    int32_t *raw = malloc((size_t)n * channels * 4);
    if (fread(raw, 4, (size_t)n * channels, f) != (size_t)n * channels)
        return 1;
    fclose(f);

    int32_t *ch[2];
    uint32_t len = n;
    for (uint32_t c = 0; c < channels; c++) {
        int32_t *x = malloc((size_t)n * 4);
        for (uint32_t i = 0; i < n; i++)
            x[i] = raw[i * channels + c] >> (32 - DEPTH);
        len = n;
        for (uint32_t s = 0; s < stages; s++) {
            uint32_t next;
            /* The last stage has the long filter, the ones before the short. */
            int last = s + 1 == stages;
            int32_t *y = stage(x, len, &next, last ? hb_taps : hb_taps_early,
                               last ? (int)PAIRS(hb_taps) : (int)PAIRS(hb_taps_early));
            free(x);
            x = y;
            len = next;
        }
        ch[c] = x;
    }
    if (channels == 1)
        ch[1] = ch[0];

    uint32_t hash = 2166136261u;
    for (uint32_t m = from; m < len; m++) {
        for (int c = 0; c < 2; c++) {
            int32_t v = ch[c][m] >> (DEPTH - 16);
            int16_t s = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
            uint16_t u = (uint16_t)s;
            hash = (hash ^ (u & 0xff)) * 16777619u;
            hash = (hash ^ (u >> 8)) * 16777619u;
        }
    }
    printf("%08x %u\n", hash, len);
    return 0;
}
