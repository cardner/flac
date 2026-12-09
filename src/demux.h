/* SPDX-License-Identifier: GPL-3.0-only
 *
 * A FLAC demuxer object for Apple's player in OSOS 2.0.5.
 *
 * Apple's track sources make a demuxer per track through the factory
 * FUN_08200064 and drive it only through its vtable. This object copies the
 * contract of Apple's WAV demuxer (vtable 089af230, docs/firmware-notes.md): it hands
 * out 16-bit little-endian stereo PCM, which the player takes as codec 2, in
 * packets of 1024 frames, decoded from the FLAC file by flacsrc.
 *
 * The file and the memory come from the port functions below, so the same
 * object runs on the iPod (port_osos.c) and in the Mac harness. */

#ifndef DEMUX_H
#define DEMUX_H

#include <stdint.h>

#include "flacsrc.h"

#define DEMUX_PACKET_FRAMES 1024u
#define DEMUX_PACKET_BYTES (DEMUX_PACKET_FRAMES * 4u)
#define DEMUX_MIN_RATE 8000u  /* the range Apple's WAV demuxer accepts; */
#define DEMUX_MAX_RATE 48000u /* files above it are decimated to it */

/* Apple's result codes. */
enum {
    DEMUX_OK = 0,
    DEMUX_END = 1,     /* read: the packets handed out are the last */
    DEMUX_ABORTED = 2, /* read: the abort byte was set */
    DEMUX_FAIL = 3,
};

/* The file is read only in whole blocks of this size, at multiples of it,
 * into a cache-line-aligned buffer: the firmware corrupts reads at other
 * offsets (docs/firmware-notes.md). */
#define DEMUX_BLOCK_BYTES 65536u
#define DEMUX_CACHE_LINE 32u

/* ---- Port: supplied by the platform -------------------------------------- */

/* Opens `path` as Apple's player names it; 0 on success. */
int demux_port_open(const char *path, void **file, uint32_t *size);
/* Reads up to `bytes` at `offset` (a multiple of DEMUX_BLOCK_BYTES); 0 on
 * success with *got the bytes read. */
int demux_port_read(void *file, uint32_t offset, void *buffer, uint32_t bytes, uint32_t *got);
void demux_port_close(void *file);
/* Zeroed memory, or NULL. */
void *demux_port_alloc(uint32_t bytes);
void demux_port_free(void *block);

/* ---- The object ---------------------------------------------------------- */

struct flac_demux;

/* Apple's demuxer vtable, as the WAV demuxer fills it. Every slot is
 * filled; slots Apple's base leaves at its defaults point at ours. */
struct demux_vtable {
    struct flac_demux *(*destruct)(struct flac_demux *self);              /* +0x00 */
    void (*destroy)(struct flac_demux *self);                             /* +0x04 */
    uint32_t (*open)(struct flac_demux *self, const char *path);          /* +0x08 */
    uint32_t (*slot_0c)(struct flac_demux *self);                         /* +0x0c */
    uint32_t (*seek)(struct flac_demux *self, uint32_t ms);               /* +0x10 */
    uint32_t (*read)(struct flac_demux *self, uint8_t *buffer, uint32_t size, uint32_t stream,
                     const volatile uint8_t *abort);                      /* +0x14 */
    uint32_t (*info)(struct flac_demux *self, uint32_t *out);             /* +0x18 */
    uint32_t (*options)(struct flac_demux *self, void *options);          /* +0x1c */
    uint32_t (*slot_20)(struct flac_demux *self);                         /* +0x20 */
    uint32_t (*close)(struct flac_demux *self);                           /* +0x24 */
    uint32_t (*unused[6])(struct flac_demux *self);                       /* +0x28..+0x3c */
};

/* Counters for the self-test screen; updated by every object. */
struct demux_stats {
    uint32_t factory_calls; /* every track the player opened, any format */
    uint32_t created, opened, open_failed, last_open_error;
    uint32_t reads, packets, ends, aborts, errors, seeks;
    uint32_t live;          /* objects not yet destroyed */
    uint32_t read_us_max;   /* the longest read call */
    uint32_t last_rate;     /* the last file's rate, before decimation */
};
extern struct demux_stats demux_stats;

/* 1: dither as flacx does by default. Host tests set 0 for output they can
 * compare exactly. */
extern uint8_t demux_dither;

/* A new, unopened demuxer, or NULL. Its first word is the vtable pointer;
 * Apple destroys it through vtable +4. */
struct flac_demux *flac_demux_create(void);

/* The stream's info while open, or NULL. */
const struct flacx_info *flac_demux_stream_info(const struct flac_demux *self);

/* Microseconds, for the read timing statistic; the port supplies it. */
uint32_t demux_port_microseconds(void);

/* True when `path` ends in ".flac", in any case. */
int demux_is_flac_path(const char *path);

#endif
