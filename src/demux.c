/* SPDX-License-Identifier: GPL-3.0-only
 *
 * The FLAC demuxer object; see demux.h. Built as ARM on the iPod: Apple's
 * code calls the vtable. */

#include "demux.h"

#include <stddef.h>

#ifdef FLACX_HOST
#include <string.h>
#else
#include "rv_libc.h"
#endif

struct demux_stats demux_stats;
uint8_t demux_dither = 1;

struct flac_demux {
    const struct demux_vtable *vtable; /* must stay the first word */
    struct flacx *stream;
    uint32_t rate;
    int ended;

    /* The block reader under flacsrc. */
    void *file;
    uint32_t size;
    uint8_t *block, *block_alloc;
    uint32_t block_at, block_len;
    uint32_t pos;
};

/* ---- I/O for flacsrc ----------------------------------------------------- */

static int32_t io_read(void *ctx, void *buffer, uint32_t bytes)
{
    struct flac_demux *d = ctx;
    uint32_t got = 0;
    int failed = 0;
    while (got < bytes) {
        uint32_t at = d->pos + got;
        if (!(at >= d->block_at && at < d->block_at + d->block_len)) {
            uint32_t n = 0;
            d->block_at = at & ~(DEMUX_BLOCK_BYTES - 1);
            d->block_len = 0;
            if (demux_port_read(d->file, d->block_at, d->block, DEMUX_BLOCK_BYTES, &n)) {
                failed = 1;
                break;
            }
            d->block_len = n;
            if (!(at < d->block_at + n))
                break; /* the end of the file */
        }
        uint32_t from = at - d->block_at, n = d->block_len - from;
        if (n > bytes - got)
            n = bytes - got;
        memcpy((uint8_t *)buffer + got, d->block + from, n);
        got += n;
    }
    d->pos += got;
    return failed && !got ? -1 : (int32_t)got;
}

static int io_seek(void *ctx, uint32_t position)
{
    ((struct flac_demux *)ctx)->pos = position; /* io_read reads when it needs a block */
    return 0;
}

static void *io_alloc(void *ctx, uint32_t bytes)
{
    (void)ctx;
    return demux_port_alloc(bytes);
}

static void io_free(void *ctx, void *block)
{
    (void)ctx;
    demux_port_free(block);
}

/* ---- Helpers ------------------------------------------------------------- */

static uint32_t frames_to_ms(const struct flac_demux *d, uint32_t frames)
{
    return d->rate ? (uint32_t)((uint64_t)frames * 1000u / d->rate) : 0;
}

int demux_is_flac_path(const char *path)
{
    if (!path)
        return 0;
    uint32_t n = 0;
    while (path[n])
        n++;
    if (n < 5)
        return 0;
    const char *e = path + n - 5;
    return e[0] == '.' && (e[1] | 32) == 'f' && (e[2] | 32) == 'l' && (e[3] | 32) == 'a' &&
           (e[4] | 32) == 'c';
}

const struct flacx_info *flac_demux_stream_info(const struct flac_demux *self)
{
    return self && self->stream ? flacx_get_info(self->stream) : NULL;
}

/* ---- The vtable ---------------------------------------------------------- */

/* +0x24: releases the stream and the file; the object stays. */
static uint32_t demux_close(struct flac_demux *d)
{
    flacx_close(d->stream);
    d->stream = NULL;
    if (d->file)
        demux_port_close(d->file);
    d->file = NULL;
    demux_port_free(d->block_alloc);
    d->block_alloc = d->block = NULL;
    d->block_at = d->block_len = d->pos = 0;
    return DEMUX_OK;
}

/* +0x00 */
static struct flac_demux *demux_destruct(struct flac_demux *d)
{
    demux_close(d);
    return d;
}

/* +0x04: Apple's deleting destructor. */
static void demux_destroy(struct flac_demux *d)
{
    if (!d)
        return;
    demux_close(d);
    demux_stats.live--;
    demux_port_free(d);
}

/* +0x08 */
static uint32_t demux_open(struct flac_demux *d, const char *path)
{
    demux_close(d);
    d->ended = 0;
    int status = FLACX_ERR_IO;
    if (demux_port_open(path, &d->file, &d->size))
        goto fail;
    status = FLACX_ERR_NO_MEMORY;
    d->block_alloc = demux_port_alloc(DEMUX_BLOCK_BYTES + DEMUX_CACHE_LINE);
    if (!d->block_alloc)
        goto fail;
    d->block = (uint8_t *)(((uintptr_t)d->block_alloc + DEMUX_CACHE_LINE - 1) &
                           ~(uintptr_t)(DEMUX_CACHE_LINE - 1));
    struct flacx_io io = {d, io_read, io_seek, io_alloc, io_free, d->size};
    status = flacx_open(&d->stream, &io);
    if (status)
        goto fail;
    demux_stats.last_rate = flacx_get_info(d->stream)->sample_rate;
    /* Above 48 kHz: halved until it is not (88.2 and 176.4 kHz to 44.1, 96
     * and 192 kHz to 48), as the sync tool lists such files. */
    status = flacx_set_output(d->stream, DEMUX_MAX_RATE,
                              demux_dither ? FLACX_DITHER_AUTO : FLACX_DITHER_OFF);
    if (status)
        goto fail;
    d->rate = flacx_get_info(d->stream)->out_rate;
    if (d->rate < DEMUX_MIN_RATE) {
        status = FLACX_ERR_UNSUPPORTED;
        goto fail;
    }
    demux_stats.opened++;
    return DEMUX_OK;
fail:
    demux_stats.open_failed++;
    demux_stats.last_open_error = (uint32_t)-status;
    demux_close(d);
    return DEMUX_FAIL;
}

/* +0x0c: empty in the WAV vtable; kept harmless. */
static uint32_t demux_zero(struct flac_demux *d)
{
    (void)d;
    return DEMUX_OK;
}

/* +0x20 and the unused slots: Apple's defaults return 3. */
static uint32_t demux_unsupported(struct flac_demux *d)
{
    (void)d;
    return DEMUX_FAIL;
}

/* +0x10: the next read starts at `ms`. */
static uint32_t demux_seek(struct flac_demux *d, uint32_t ms)
{
    if (!d->stream)
        return DEMUX_FAIL;
    demux_stats.seeks++;
    uint32_t sample = (uint32_t)((uint64_t)ms * d->rate / 1000u);
    const struct flacx_info *info = flacx_get_info(d->stream);
    if (info->out_samples && sample > info->out_samples)
        return DEMUX_FAIL; /* past the end, as WAV and raw PCM answer */
    if (flacx_seek(d->stream, sample)) {
        demux_close(d);
        return DEMUX_FAIL;
    }
    d->ended = 0;
    return DEMUX_OK;
}

/* +0x14: fills `buffer` with packets from the front, the packet table
 * downwards from the end, and the trailer; see docs/firmware-notes.md. */
static uint32_t demux_read(struct flac_demux *d, uint8_t *buffer, uint32_t size, uint32_t stream,
                           const volatile uint8_t *abort)
{
    if (!d->stream)
        return DEMUX_FAIL;
    if (stream != 0) {
        demux_close(d);
        return DEMUX_FAIL;
    }
    if (size < 0x1c)
        return DEMUX_FAIL; /* no room for the trailer */
    uint32_t t0 = demux_port_microseconds();
    demux_stats.reads++;
    uint32_t *end = (uint32_t *)(buffer + (size & ~3u));
    uint32_t *entry = end - 7; /* end - 0x1c */
    end[-1] = 0;
    end[-2] = 0;                                            /* packets */
    uint32_t start_ms = frames_to_ms(d, flacx_tell(d->stream));
    end[-3] = start_ms; /* start ms */
    end[-4] = 0;        /* ms handed out: a length, not a time (WAV, raw PCM) */

    /* A buffer too small for a packet gets none, as WAV answers. */
    uint32_t capacity = ((size & ~3u) - 0x10) / (DEMUX_PACKET_BYTES + 12);
    uint32_t result = DEMUX_OK, count = 0;
    while (!d->ended && count < capacity) {
        if (count % (65536u / DEMUX_PACKET_BYTES) == 0 && *abort == 1) {
            demux_stats.aborts++;
            result = DEMUX_ABORTED;
            break;
        }
        uint32_t start = flacx_tell(d->stream);
        int16_t *pcm = (int16_t *)(buffer + count * DEMUX_PACKET_BYTES);
        int32_t got = flacx_read(d->stream, pcm, DEMUX_PACKET_FRAMES);
        if (got < 0) {
            /* Damage past what the stream can resync over: end the track
             * here rather than stop the player with an error. */
            demux_stats.errors++;
            d->ended = 1;
            break;
        }
        if (got == 0) {
            d->ended = 1;
            break;
        }
        entry[0] = (uint32_t)(uintptr_t)pcm;
        entry[1] = (uint32_t)got * 4u;
        entry[2] = frames_to_ms(d, start);
        entry -= 3;
        count++;
        end[-2] = count;
        end[-4] = frames_to_ms(d, flacx_tell(d->stream)) - start_ms;
        if ((uint32_t)got < DEMUX_PACKET_FRAMES)
            d->ended = 1;
    }
    const struct flacx_info *info = flacx_get_info(d->stream);
    if (info->out_samples && flacx_tell(d->stream) >= info->out_samples)
        d->ended = 1;
    if (result == DEMUX_OK && d->ended) {
        result = DEMUX_END;
        demux_stats.ends++;
    }
    demux_stats.packets += count;
    uint32_t us = demux_port_microseconds() - t0;
    if (us > demux_stats.read_us_max)
        demux_stats.read_us_max = us;
    return result;
}

/* +0x18: the stream as the WAV demuxer describes PCM. */
static uint32_t demux_info(struct flac_demux *d, uint32_t *out)
{
    const struct flacx_info *info = d->stream ? flacx_get_info(d->stream) : NULL;
    uint8_t *bytes = (uint8_t *)out;
    out[0] = 1;                                 /* streams */
    out[1] = info ? info->duration_ms : 0;
    bytes[8] = 0;
    bytes[9] = 2;                               /* codec: PCM, as WAV */
    out[3] = d->rate * 2u * 16u;                /* bits per second */
    out[4] = 16;                                /* bits per sample */
    out[0xb] = 2;                               /* channels */
    out[0xc] = d->rate;
    out[0xd] = DEMUX_PACKET_FRAMES;             /* frames per packet */
    bytes[0x38] = 0;
    return DEMUX_OK;
}

/* +0x1c: called after the factory with an options block; Apple's base
 * returns 0. */
static uint32_t demux_options(struct flac_demux *d, void *options)
{
    (void)d;
    (void)options;
    return DEMUX_OK;
}

static const struct demux_vtable vtable = {
    .destruct = demux_destruct,
    .destroy = demux_destroy,
    .open = demux_open,
    .slot_0c = demux_zero,
    .seek = demux_seek,
    .read = demux_read,
    .info = demux_info,
    .options = demux_options,
    .slot_20 = demux_unsupported,
    .close = demux_close,
    .unused = {demux_unsupported, demux_unsupported, demux_unsupported, demux_unsupported,
               demux_unsupported, demux_unsupported},
};

struct flac_demux *flac_demux_create(void)
{
    struct flac_demux *d = demux_port_alloc(sizeof *d);
    if (!d)
        return NULL;
    d->vtable = &vtable;
    demux_stats.created++;
    demux_stats.live++;
    return d;
}
