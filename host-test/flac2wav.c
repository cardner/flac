/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Host harness for flacsrc: decodes a FLAC file to a 16-bit stereo WAV
 * through the same code the extension runs.
 *
 *   flac2wav IN.flac OUT.wav                 whole file
 *   flac2wav IN.flac OUT.wav START COUNT     COUNT frames after a seek to START
 *   flac2wav --info IN.flac                  rate channels bits samples ms out-rate
 *                                            out-samples
 *   flac2wav --max-rate N ...                decimate to at most N Hz (flacx_set_output)
 *   flac2wav --no-dither ...                 truncate to 16 bits instead
 *   flac2wav --chunk N ...                   read N frames per call (default 1000)
 *   flac2wav --hash IN.flac                  FNV-1a of the whole S16 output, as the
 *                                            on-device self-test shows it
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flacsrc.h"

/* FLACX_FAIL_AT=N: the first read that covers byte N fails, as a device read
 * can; FLACX_MAX_READ=N: reads return at most N bytes. */
static long fail_at = -1, max_read = 0;

static int32_t io_read(void *ctx, void *buffer, uint32_t bytes)
{
    long at = ftell((FILE *)ctx);
    if (fail_at >= 0 && at <= fail_at && fail_at < at + (long)bytes) {
        fail_at = -1;
        return -1;
    }
    if (max_read && bytes > (uint32_t)max_read)
        bytes = (uint32_t)max_read;
    size_t got = fread(buffer, 1, bytes, ctx);
    return ferror((FILE *)ctx) ? -1 : (int32_t)got;
}

static int io_seek(void *ctx, uint32_t position) { return fseek(ctx, position, SEEK_SET); }

/* FLACX_BLOCK=1: the device self-test's block reader (whole aligned 64 KB
 * blocks, copied out), the same logic as src/main.c's block mode. */
#define BLOCK_BYTES 65536u
static uint8_t block[BLOCK_BYTES];
static uint32_t block_at, block_len, block_pos;
static int32_t block_read(void *ctx, void *buffer, uint32_t bytes)
{
    uint32_t got = 0;
    while (got < bytes) {
        uint32_t at = block_pos + got;
        if (!(at >= block_at && at < block_at + block_len)) {
            block_at = at & ~(BLOCK_BYTES - 1);
            block_len = 0;
            if (fseek(ctx, block_at, SEEK_SET))
                return got ? (int32_t)got : -1;
            uint32_t n = (uint32_t)fread(block, 1, BLOCK_BYTES, ctx);
            if (ferror((FILE *)ctx))
                return got ? (int32_t)got : -1;
            block_len = n;
            if (!(at < block_at + n))
                break;
        }
        uint32_t from = at - block_at, n = block_len - from;
        if (n > bytes - got)
            n = bytes - got;
        memcpy((uint8_t *)buffer + got, block + from, n);
        got += n;
    }
    block_pos += got;
    return (int32_t)got;
}
static int block_seek(void *ctx, uint32_t position)
{
    (void)ctx;
    block_pos = position;
    return 0;
}

static size_t live_blocks;
static void *io_alloc(void *ctx, uint32_t bytes)
{
    (void)ctx;
    live_blocks++;
    return malloc(bytes);
}
static void io_free(void *ctx, void *block)
{
    (void)ctx;
    live_blocks--;
    free(block);
}

static void put32(FILE *f, uint32_t v)
{
    unsigned char b[4] = {v, v >> 8, v >> 16, v >> 24};
    fwrite(b, 1, 4, f);
}
static void put16(FILE *f, uint16_t v)
{
    unsigned char b[2] = {v, v >> 8};
    fwrite(b, 1, 2, f);
}

static void wav_header(FILE *f, uint32_t rate, uint32_t frames)
{
    uint32_t data = frames * 4;
    fwrite("RIFF", 1, 4, f);
    put32(f, 36 + data);
    fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16);
    put16(f, 1);
    put16(f, 2);
    put32(f, rate);
    put32(f, rate * 4);
    put16(f, 4);
    put16(f, 16);
    fwrite("data", 1, 4, f);
    put32(f, data);
}

int main(int argc, char **argv)
{
    uint32_t chunk = 1000;
    int info_only = 0, hash_only = 0, no_dither = 0;
    uint32_t max_rate = 0;
    if (getenv("FLACX_FAIL_AT"))
        fail_at = strtol(getenv("FLACX_FAIL_AT"), NULL, 0);
    if (getenv("FLACX_MAX_READ"))
        max_read = strtol(getenv("FLACX_MAX_READ"), NULL, 0);
    while (argc > 1 && argv[1][0] == '-' && argv[1][1] == '-') {
        if (!strcmp(argv[1], "--info") || !strcmp(argv[1], "--hash")) {
            info_only = !strcmp(argv[1], "--info");
            hash_only = !info_only;
            argv++, argc--;
        } else if (!strcmp(argv[1], "--max-rate") && argc > 2) {
            max_rate = (uint32_t)strtoul(argv[2], NULL, 0);
            argv += 2, argc -= 2;
        } else if (!strcmp(argv[1], "--no-dither")) {
            no_dither = 1;
            argv++, argc--;
        } else if (!strcmp(argv[1], "--chunk") && argc > 2) {
            chunk = (uint32_t)strtoul(argv[2], NULL, 0);
            argv += 2, argc -= 2;
        } else {
            break;
        }
    }
    if (argc < (info_only || hash_only ? 2 : 3) || chunk == 0) {
        fprintf(stderr, "usage: flac2wav [--chunk N] IN.flac OUT.wav [START COUNT] | --info IN.flac\n");
        return 2;
    }

    FILE *in = fopen(argv[1], "rb");
    if (!in) {
        perror(argv[1]);
        return 1;
    }
    fseek(in, 0, SEEK_END);
    struct flacx_io io = {in, io_read, io_seek, io_alloc, io_free, (uint32_t)ftell(in)};
    if (getenv("FLACX_BLOCK")) {
        io.read = block_read;
        io.seek = block_seek;
        block_at = block_len = 0xffffffffu;
    }

    struct flacx *s;
    int status = flacx_open(&s, &io);
    if (status) {
        fprintf(stderr, "flacx_open: %d\n", status);
        return 1;
    }
    const struct flacx_info *info = flacx_get_info(s);
    if (max_rate || no_dither) {
        status = flacx_set_output(s, max_rate ? max_rate : 0xffffffffu,
                                  no_dither ? FLACX_DITHER_OFF : FLACX_DITHER_AUTO);
        if (status) {
            fprintf(stderr, "flacx_set_output: %d\n", status);
            flacx_close(s);
            return 1;
        }
    }
    if (info_only) {
        printf("%u %u %u %u %u %u %u\n", info->sample_rate, info->channels, info->bits,
               info->total_samples, info->duration_ms, info->out_rate, info->out_samples);
        flacx_close(s);
        return live_blocks ? 3 : 0;
    }

    if (hash_only) {
        uint32_t hash = 2166136261u;
        int16_t buf[1024 * 2];
        int32_t got;
        while ((got = flacx_read(s, buf, 1024)) > 0)
            for (size_t i = 0; i < (size_t)got * 4; i++)
                hash = (hash ^ ((uint8_t *)buf)[i]) * 16777619u;
        printf("%08x\n", hash);
        if (got < 0)
            fprintf(stderr, "flacx_read: %d\n", got);
        if (info->crc_errors)
            fprintf(stderr, "crc errors: %u, first at %u\n", info->crc_errors, info->crc_first);
        flacx_close(s);
        return got < 0 ? 1 : live_blocks ? 3 : 0;
    }

    uint32_t limit = 0xffffffffu;
    if (argc >= 5) {
        uint32_t start = (uint32_t)strtoul(argv[3], NULL, 0);
        limit = (uint32_t)strtoul(argv[4], NULL, 0);
        if ((status = flacx_seek(s, start))) {
            fprintf(stderr, "flacx_seek(%u): %d\n", start, status);
            return 1;
        }
        if (flacx_tell(s) != start) {
            fprintf(stderr, "flacx_tell %u after seek to %u\n", flacx_tell(s), start);
            return 1;
        }
    }

    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        perror(argv[2]);
        return 1;
    }
    wav_header(out, info->out_rate, 0);
    int16_t *pcm = malloc(chunk * 4);
    uint32_t total = 0;
    for (;;) {
        uint32_t want = limit - total < chunk ? limit - total : chunk;
        if (!want)
            break;
        int32_t got = flacx_read(s, pcm, want);
        if (got < 0) {
            fprintf(stderr, "flacx_read: %d after %u frames\n", got, total);
            return 1;
        }
        if (got == 0)
            break;
        fwrite(pcm, 4, (size_t)got, out);
        total += (uint32_t)got;
    }
    fseek(out, 0, SEEK_SET);
    wav_header(out, info->out_rate, total);
    fclose(out);
    free(pcm);
    flacx_close(s);
    fclose(in);
    if (live_blocks) {
        fprintf(stderr, "leaked %zu blocks\n", live_blocks);
        return 3;
    }
    return 0;
}
