/* SPDX-License-Identifier: GPL-3.0-only
 *
 * A FLAC stream on top of Rockbox's libffmpegFLAC: header and seektable
 * parsing, buffered reads, sample-accurate seeking, resync past damaged
 * frames, decimation of rates above the output's, and output as interleaved
 * S16 stereo.
 *
 * The stream logic is adapted from Rockbox lib/rbcodec/codecs/flac.c
 * (Copyright (C) 2005 Dave Chapman, GPL-2.0-or-later), with Rockbox's codec
 * API replaced by the I/O and allocator callbacks below, so the same code
 * builds for the RVX extension and for the host test harness. */

#ifndef FLACSRC_H
#define FLACSRC_H

#include <stdint.h>

struct flacx_io {
    void *ctx;
    /* Reads up to `bytes` at the current file position; returns the bytes
     * read, 0 at the end, or a negative error. */
    int32_t (*read)(void *ctx, void *buffer, uint32_t bytes);
    /* Moves the file position to `position`; 0 on success. */
    int (*seek)(void *ctx, uint32_t position);
    void *(*alloc)(void *ctx, uint32_t bytes);
    void (*free)(void *ctx, void *block);
    uint32_t size; /* file size in bytes */
};

enum flacx_status {
    FLACX_OK = 0,
    FLACX_END = 1,             /* flacx_read: no more audio */
    FLACX_ERR_IO = -1,
    FLACX_ERR_NOT_FLAC = -2,   /* no fLaC marker or no STREAMINFO */
    FLACX_ERR_UNSUPPORTED = -3,/* channels, block size or rate out of range */
    FLACX_ERR_NO_MEMORY = -4,
    FLACX_ERR_STREAM = -5,     /* damage the resync could not get past */
    FLACX_ERR_SEEK = -6,
};

struct flacx_info {
    uint32_t sample_rate;
    uint32_t channels;      /* in the file; output is always stereo */
    uint32_t bits;          /* bits per sample in the file */
    uint32_t total_samples; /* per channel; 0 when STREAMINFO leaves it out */
    uint32_t duration_ms;
    /* What flacx_read hands out: sample_rate and total_samples unless
     * flacx_set_output decimates. Reads, seeks and tells count out_rate
     * samples. */
    uint32_t out_rate;
    uint32_t out_samples;   /* per channel; 0 when total_samples is */
    uint32_t first_frame;   /* byte offset of the first audio frame */
    /* Live counters, for diagnostics. */
    uint32_t io_errors;     /* reads that failed */
    uint32_t early_end;     /* file offset where a read returned 0 before io.size, or 0 */
    uint32_t crc_errors;    /* frames whose CRC-16 did not match their bytes */
    uint32_t crc_first;     /* file offset of the first such frame */
};

struct flacx;

/* Opens the stream that `io` reads; the io struct is copied. The file may
 * start with an ID3v2 tag. */
int flacx_open(struct flacx **out, const struct flacx_io *io);
void flacx_close(struct flacx *stream);
const struct flacx_info *flacx_get_info(const struct flacx *stream);

enum flacx_dither {
    FLACX_DITHER_AUTO, /* when the output is not the file's samples exactly */
    FLACX_DITHER_ON,
    FLACX_DITHER_OFF,  /* truncate: for exact comparisons in tests */
};

/* Halves the output rate (up to three times) until it is at most
 * `max_rate`, and sets the dither. Call before the first read; then the
 * stream starts at output sample 0. FLACX_ERR_UNSUPPORTED when halving
 * cannot reach `max_rate`. */
int flacx_set_output(struct flacx *stream, uint32_t max_rate, enum flacx_dither dither);

/* Writes up to `frames` interleaved S16 stereo frames to `out`. Returns the
 * frames written (> 0), 0 at the end of the stream, or a negative status.
 * Streams of up to 16 bits come out bit-exact unless decimated; deeper or
 * decimated ones are dithered (TPDF) to 16 bits. Mono is copied to both channels; more than two
 * channels are downmixed as Rockbox does. */
int32_t flacx_read(struct flacx *stream, int16_t *out, uint32_t frames);

/* The next flacx_read starts at `sample` (per channel, at out_rate). A
 * sample at or past the end goes to the last sample. Decimated output after
 * a seek equals the output of playing from the start. */
int flacx_seek(struct flacx *stream, uint32_t sample);

/* The sample the next flacx_read starts at. */
uint32_t flacx_tell(const struct flacx *stream);

#endif
