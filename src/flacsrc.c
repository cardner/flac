/* SPDX-License-Identifier: GPL-3.0-only
 *
 * FLAC stream layer. The parsing, frame sync, resync and seek logic follow
 * Rockbox lib/rbcodec/codecs/flac.c (Copyright (C) 2005 Dave Chapman,
 * GPL-2.0-or-later); Rockbox's codec buffer calls (request_buffer,
 * advance_buffer, seek_buffer, curpos) are replaced by the window below. */

#include "flacsrc.h"
#include "platform.h"
#include "decoder.h"
#include "halfband.h"

#define MAX_SEEKPOINTS 5000
#define MAX_RESYNC_BYTES (1024 * 1024)
/* Larger blocks are legal FLAC but cost 4 bytes per sample per channel. */
#define MAX_SUPPORTED_BLOCKSIZE 16384
#define MAX_OUTPUT_CHANNELS 8
/* Decimated output waits in a small queue between the filter and the S16
 * conversion; a push of DECIMATE_CHUNK << stages frames fits it. */
#define DECIMATE_CHUNK 128u
#define DECIMATE_QUEUE (DECIMATE_CHUNK + HB_MAX_STAGES + 1)

struct seekpoint {
    uint32_t sample;
    uint32_t offset;
};

struct flacx {
    struct flacx_io io;
    struct flacx_info info;
    FLACContext fc;

    struct seekpoint *seekpoints;
    int nseekpoints, seek_cap;

    /* The window: win[0] is file byte win_start, win_len bytes are valid.
     * `pos` is Rockbox's curpos. `io_pos` is where the io handle is. */
    uint8_t *win;
    uint32_t win_cap, win_start, win_len;
    uint32_t pos, io_pos;
    uint32_t need;        /* bytes a frame request asks for */
    uint32_t frame_bound; /* largest frame the stream can contain */

    /* The decoded block being handed out. */
    uint32_t off, avail;
    uint32_t next_sample;

    uint32_t dither;
    int dither_on;

    /* Decimation, when the file's rate is above the output's: `hb` is NULL
     * otherwise. `out_next` is the next output sample; `next_sample` stays
     * the next source sample. */
    struct hb *hb;
    int32_t *queue;       /* DECIMATE_QUEUE interleaved frames */
    uint32_t queue_off, queue_len;
    uint32_t out_next;
    int source_done;
};

static void no_yield(void) {}

/* ---- The window: Rockbox's buffer calls ---------------------------------- */

static int window_fill(struct flacx *s, uint32_t need)
{
    while (s->win_len < need && s->win_start + s->win_len < s->io.size) {
        uint32_t at = s->win_start + s->win_len;
        if (s->io_pos != at) {
            if (s->io.seek(s->io.ctx, at))
                return -1;
            s->io_pos = at;
        }
        uint32_t want = s->win_cap - s->win_len;
        if (want > s->io.size - at)
            want = s->io.size - at;
        int32_t got = s->io.read(s->io.ctx, s->win + s->win_len, want);
        if (got < 0) {
            s->info.io_errors++;
            s->io_pos = 0xffffffffu; /* unknown: the next fill seeks */
            return -1;
        }
        if (got == 0) {
            if (!s->info.early_end)
                s->info.early_end = at;
            return 0;
        }
        s->win_len += (uint32_t)got;
        s->io_pos += (uint32_t)got;
    }
    return 0;
}

/* Up to `need` bytes from `pos` on, fewer only at the end of the file.
 * Returns the bytes now available at the returned pointer. */
static uint8_t *request(struct flacx *s, uint32_t need, uint32_t *len)
{
    if (need > s->win_cap)
        need = s->win_cap;
    if (s->pos >= s->win_start && s->pos <= s->win_start + s->win_len) {
        uint32_t skip = s->pos - s->win_start;
        if (s->win_len - skip < need && s->win_start + s->win_len < s->io.size) {
            memmove(s->win, s->win + skip, s->win_len - skip);
            s->win_start = s->pos;
            s->win_len -= skip;
        }
    } else {
        s->win_start = s->pos;
        s->win_len = 0;
    }
    if (window_fill(s, need) < 0) {
        *len = 0;
        return s->win;
    }
    uint32_t skip = s->pos - s->win_start;
    *len = s->win_len - skip;
    /* The bit reader may look past the end: keep that region quiet. */
    memset(s->win + s->win_len, 0, FLAC_MAX_OVERREAD);
    return s->win + skip;
}

static void advance(struct flacx *s, uint32_t bytes) { s->pos += bytes; }

static int seek_buffer(struct flacx *s, uint32_t position)
{
    if (position > s->io.size)
        return 0;
    s->pos = position;
    return 1;
}

static int read_bytes(struct flacx *s, void *out, uint32_t bytes)
{
    uint32_t len;
    uint8_t *p = request(s, bytes, &len);
    if (len < bytes)
        return 0;
    memcpy(out, p, bytes);
    advance(s, bytes);
    return 1;
}

static uint8_t *request_frame(struct flacx *s, uint32_t *len)
{
    return request(s, s->need, len);
}

/* ---- Header -------------------------------------------------------------- */

/* The bytes of an ID3v2 tag at the start of the file, or 0. */
static uint32_t id3v2_size(struct flacx *s)
{
    uint8_t h[10];
    s->pos = 0;
    if (!read_bytes(s, h, sizeof h) || h[0] != 'I' || h[1] != 'D' || h[2] != '3')
        return 0;
    uint32_t size = ((uint32_t)(h[6] & 0x7f) << 21) | ((uint32_t)(h[7] & 0x7f) << 14) |
                    ((uint32_t)(h[8] & 0x7f) << 7) | (h[9] & 0x7f);
    return size + 10 + ((h[5] & 0x10) ? 10 : 0);
}

static int parse_header(struct flacx *s)
{
    FLACContext *fc = &s->fc;
    uint8_t buf[255];
    int found_streaminfo = 0, last = 0;
    uint32_t first = id3v2_size(s);

    memset(fc, 0, sizeof *fc);
    s->pos = first;
    fc->metadatalength = first;
    if (!read_bytes(s, buf, 4) || memcmp(buf, "fLaC", 4))
        return FLACX_ERR_NOT_FLAC;
    fc->metadatalength += 4;

    while (!last) {
        if (!read_bytes(s, buf, 4))
            return FLACX_ERR_NOT_FLAC;
        last = buf[0] & 0x80;
        uint32_t length = ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | buf[3];
        fc->metadatalength += length + 4;

        if ((buf[0] & 0x7f) == 0) { /* STREAMINFO */
            if (found_streaminfo || length < 18 || length > sizeof buf ||
                !read_bytes(s, buf, length))
                return FLACX_ERR_NOT_FLAC;
            fc->filesize = s->io.size;
            fc->min_blocksize = (buf[0] << 8) | buf[1];
            fc->max_blocksize = (buf[2] << 8) | buf[3];
            fc->min_framesize = (buf[4] << 16) | (buf[5] << 8) | buf[6];
            fc->max_framesize = (buf[7] << 16) | (buf[8] << 8) | buf[9];
            fc->samplerate = (buf[10] << 12) | (buf[11] << 4) | ((buf[12] & 0xf0) >> 4);
            fc->channels = ((buf[12] & 0x0e) >> 1) + 1;
            fc->bps = (((buf[12] & 0x01) << 4) | ((buf[13] & 0xf0) >> 4)) + 1;
            fc->stream_bps = fc->bps;
            /* A 36-bit field; files past 2^32 samples are not supported. */
            fc->totalsamples = ((uint32_t)buf[14] << 24) | ((uint32_t)buf[15] << 16) |
                               ((uint32_t)buf[16] << 8) | buf[17];
            if (fc->samplerate == 0)
                return FLACX_ERR_NOT_FLAC;
            if (fc->channels > MAX_OUTPUT_CHANNELS || fc->max_blocksize == 0 ||
                fc->max_blocksize > MAX_SUPPORTED_BLOCKSIZE)
                return FLACX_ERR_UNSUPPORTED;
            fc->length = (int)(((int64_t)fc->totalsamples * 1000) / fc->samplerate);
            found_streaminfo = 1;
        } else if ((buf[0] & 0x7f) == 3) { /* SEEKTABLE */
            /* Sized to the points this block holds: the player's heap is small. */
            if (!s->seekpoints && length >= 18) {
                uint32_t points = length / 18;
                if (points > MAX_SEEKPOINTS)
                    points = MAX_SEEKPOINTS;
                s->seekpoints = s->io.alloc(s->io.ctx, points * sizeof *s->seekpoints);
                if (!s->seekpoints)
                    return FLACX_ERR_NO_MEMORY;
                s->seek_cap = points;
            }
            while (length >= 18) {
                if (!read_bytes(s, buf, 18))
                    return FLACX_ERR_NOT_FLAC;
                length -= 18;
                uint32_t sample_hi = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
                                     ((uint32_t)buf[2] << 8) | buf[3];
                uint32_t sample_lo = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
                                     ((uint32_t)buf[6] << 8) | buf[7];
                uint32_t offset_hi = ((uint32_t)buf[8] << 24) | ((uint32_t)buf[9] << 16) |
                                     ((uint32_t)buf[10] << 8) | buf[11];
                uint32_t offset_lo = ((uint32_t)buf[12] << 24) | ((uint32_t)buf[13] << 16) |
                                     ((uint32_t)buf[14] << 8) | buf[15];
                /* Placeholders are all ones; keep 32-bit points only. */
                if (sample_hi == 0 && sample_lo != 0xffffffff && offset_hi == 0 &&
                    s->nseekpoints < s->seek_cap) {
                    s->seekpoints[s->nseekpoints].sample = sample_lo;
                    s->seekpoints[s->nseekpoints].offset = offset_lo;
                    s->nseekpoints++;
                }
            }
            advance(s, length);
        } else {
            advance(s, length);
        }
    }
    if (!found_streaminfo)
        return FLACX_ERR_NOT_FLAC;

    fc->bitrate = fc->length
                      ? (int)(((int64_t)(fc->filesize - fc->metadatalength) * 8) / fc->length)
                      : 0;
    s->info.sample_rate = (uint32_t)fc->samplerate;
    s->info.channels = (uint32_t)fc->channels;
    s->info.bits = (uint32_t)fc->bps;
    s->info.total_samples = (uint32_t)fc->totalsamples;
    s->info.duration_ms = (uint32_t)fc->length;
    s->info.first_frame = (uint32_t)fc->metadatalength;
    return FLACX_OK;
}

static int allocate_buffers(struct flacx *s)
{
    FLACContext *fc = &s->fc;
    int nch = fc->channels > 2 ? fc->channels : 2; /* mono decorrelates two */

    for (int ch = 0; ch < nch; ch++) {
        /* Padded so power-of-two blocks do not land a cache way apart. */
        fc->decoded[ch] = s->io.alloc(s->io.ctx, (uint32_t)fc->max_blocksize * 4 + 64);
        if (!fc->decoded[ch])
            return FLACX_ERR_NO_MEMORY;
        memset(fc->decoded[ch], 0, (uint32_t)fc->max_blocksize * 4);
    }
    if (fc->bps == 32 && fc->channels == 2) {
        fc->side = s->io.alloc(s->io.ctx, (uint32_t)fc->max_blocksize * 8);
        if (!fc->side)
            return FLACX_ERR_NO_MEMORY;
    }

    s->frame_bound = (uint32_t)fc->max_framesize;
    if (s->frame_bound == 0) /* worst case: verbatim subframes, one a side */
        s->frame_bound = ((uint32_t)fc->max_blocksize * (fc->channels * fc->bps + 1) + 7) / 8 + 64;
    s->need = s->frame_bound > MAX_FRAMESIZE + 16 ? s->frame_bound : MAX_FRAMESIZE + 16;

    /* Twice a request, so a refill reads about a request at once. */
    uint32_t cap = s->need * 2;
    uint8_t *win = s->io.alloc(s->io.ctx, cap + FLAC_MAX_OVERREAD);
    if (!win)
        return FLACX_ERR_NO_MEMORY;
    /* The header was parsed through a small temporary window. */
    s->io.free(s->io.ctx, s->win);
    s->win = win;
    s->win_cap = cap;
    s->win_start = s->win_len = 0;
    return FLACX_OK;
}

/* ---- Frame sync, resync and seek (Rockbox flac.c) ------------------------ */

/* From the bit reader's position, finds a sync code, moves `pos` to it and
 * decodes the frame there. 1 when it decodes. */
static int frame_sync(struct flacx *s)
{
    FLACContext *fc = &s->fc;
    unsigned int x = 0;
    int cached = 0;

    align_get_bits(&fc->gb);
    for (;;) {
        if (fc->gb.size_in_bits - get_bits_count(&fc->gb) < 8)
            return 0;
        if (cached)
            cached = 0;
        else
            x = get_bits(&fc->gb, 8);
        if (x == 0xff) {
            x = get_bits(&fc->gb, 8);
            if (x == 0xff)
                cached = 1;
            else if (x >> 2 == 0x3e)
                break;
        }
    }

    advance(s, (uint32_t)(get_bits_count(&fc->gb) - 16) >> 3);
    uint32_t len;
    uint8_t *buf = request_frame(s, &len);
    init_get_bits(&fc->gb, buf, (int)len * 8);
    return flac_decode_frame(fc, buf, (int)len, no_yield) == 0;
}

/* After a frame that did not decode: the next one that does, from a byte on.
 * 1 with `pos` at it and the frame decoded. */
static int resync(struct flacx *s)
{
    FLACContext *fc = &s->fc;
    uint32_t start = s->pos;

    while (s->pos - start < MAX_RESYNC_BYTES) {
        uint32_t at = s->pos, len;
        uint8_t *buf = request_frame(s, &len);
        if (len < MIN_FRAME_SIZE)
            return 0;
        init_get_bits(&fc->gb, buf, (int)len * 8);
        skip_bits(&fc->gb, 8);
        if (frame_sync(s))
            return 1;
        if (s->pos == at)
            advance(s, len - 1);
    }
    return 0;
}

/* Seeks to the frame holding `target` and sets fc->sample_skip within it,
 * leaving `pos` at that frame. Adapted from libFLAC 1.1.3b2+ via Rockbox. */
static int seek_sample(struct flacx *s, uint32_t target)
{
    FLACContext *fc = &s->fc;
    uint32_t orig = s->pos;
    int64_t pos = -1;
    uint32_t lower, upper, lower_sample, upper_sample;
    uint32_t this_sample, this_block;
    unsigned approx;
    int needs_seek = 1, first_seek = 1;

    if (fc->totalsamples > 0 && target >= fc->totalsamples)
        target = (uint32_t)fc->totalsamples - 1;

    if (fc->max_framesize > 0)
        approx = (unsigned)(fc->max_framesize + fc->min_framesize) / 2 + 1;
    else if (fc->min_blocksize == fc->max_blocksize && fc->min_blocksize > 0)
        approx = (unsigned)(fc->min_blocksize * fc->channels * fc->bps / 8 + 64);
    else
        approx = (unsigned)(4608 * fc->channels * fc->bps / 8 + 64);

    lower = (uint32_t)fc->metadatalength;
    lower_sample = 0;
    upper = s->io.size;
    upper_sample = fc->totalsamples > 0 ? (uint32_t)fc->totalsamples : target;

    if (s->nseekpoints > 0) {
        int i;
        for (i = s->nseekpoints - 1; i >= 0; i--)
            if (s->seekpoints[i].sample <= target)
                break;
        if (i >= 0) {
            lower = (uint32_t)fc->metadatalength + s->seekpoints[i].offset;
            lower_sample = s->seekpoints[i].sample;
        }
        for (i = 0; i < s->nseekpoints; i++)
            if (s->seekpoints[i].sample > target)
                break;
        if (i < s->nseekpoints) {
            upper = (uint32_t)fc->metadatalength + s->seekpoints[i].offset;
            upper_sample = s->seekpoints[i].sample;
        }
    }

    for (;;) {
        if (lower_sample >= upper_sample || lower > upper) {
            seek_buffer(s, orig);
            return 0;
        }
        if (needs_seek) {
            pos = (int64_t)lower +
                  (int64_t)(target - lower_sample) * (int64_t)(upper - lower) /
                      (int64_t)(upper_sample - lower_sample) -
                  approx;
            if (pos >= (int64_t)upper)
                pos = (int64_t)upper - 1;
            if (pos < (int64_t)lower)
                pos = lower;
        }
        if (!seek_buffer(s, (uint32_t)pos)) {
            seek_buffer(s, orig);
            return 0;
        }

        uint32_t len;
        uint8_t *buf = request_frame(s, &len);
        init_get_bits(&fc->gb, buf, (int)len * 8);
        int got = 0;
        for (unsigned unparseable = 0; !got && unparseable < 30; unparseable++)
            got = frame_sync(s);
        if (!got) {
            seek_buffer(s, orig);
            return 0;
        }

        this_sample = (uint32_t)fc->samplenumber;
        this_block = (uint32_t)fc->blocksize;
        if (target >= this_sample && target < this_sample + this_block) {
            fc->sample_skip = (int)(target - this_sample);
            return 1;
        }
        if (this_sample + this_block >= upper_sample && !first_seek) {
            if (pos == (int64_t)lower || !needs_seek) {
                seek_buffer(s, orig);
                return 0;
            }
            approx *= 2;
            continue;
        }
        first_seek = 0;
        if (this_sample < lower_sample) {
            seek_buffer(s, orig);
            return 0;
        }
        approx = this_block * (unsigned)fc->channels * (unsigned)fc->bps / 8 + 64;
        if (target < this_sample) {
            upper_sample = this_sample;
            upper = s->pos;
        } else {
            if (target < this_sample + 4 * this_block) {
                pos = (int64_t)s->pos + fc->framesize;
                needs_seek = 0;
            }
            lower_sample = this_sample + this_block;
            lower = s->pos + (uint32_t)fc->framesize;
        }
    }
}

/* ---- Decoding ------------------------------------------------------------ */

/* CRC-16 (polynomial 0x8005, initial 0) of a whole frame, footer included:
 * 0 when the frame is intact. The decoder checks only the header's CRC-8. */
static const uint16_t crc16_table[256] = {
    0x0000, 0x8005, 0x800f, 0x000a, 0x801b, 0x001e, 0x0014, 0x8011,
    0x8033, 0x0036, 0x003c, 0x8039, 0x0028, 0x802d, 0x8027, 0x0022,
    0x8063, 0x0066, 0x006c, 0x8069, 0x0078, 0x807d, 0x8077, 0x0072,
    0x0050, 0x8055, 0x805f, 0x005a, 0x804b, 0x004e, 0x0044, 0x8041,
    0x80c3, 0x00c6, 0x00cc, 0x80c9, 0x00d8, 0x80dd, 0x80d7, 0x00d2,
    0x00f0, 0x80f5, 0x80ff, 0x00fa, 0x80eb, 0x00ee, 0x00e4, 0x80e1,
    0x00a0, 0x80a5, 0x80af, 0x00aa, 0x80bb, 0x00be, 0x00b4, 0x80b1,
    0x8093, 0x0096, 0x009c, 0x8099, 0x0088, 0x808d, 0x8087, 0x0082,
    0x8183, 0x0186, 0x018c, 0x8189, 0x0198, 0x819d, 0x8197, 0x0192,
    0x01b0, 0x81b5, 0x81bf, 0x01ba, 0x81ab, 0x01ae, 0x01a4, 0x81a1,
    0x01e0, 0x81e5, 0x81ef, 0x01ea, 0x81fb, 0x01fe, 0x01f4, 0x81f1,
    0x81d3, 0x01d6, 0x01dc, 0x81d9, 0x01c8, 0x81cd, 0x81c7, 0x01c2,
    0x0140, 0x8145, 0x814f, 0x014a, 0x815b, 0x015e, 0x0154, 0x8151,
    0x8173, 0x0176, 0x017c, 0x8179, 0x0168, 0x816d, 0x8167, 0x0162,
    0x8123, 0x0126, 0x012c, 0x8129, 0x0138, 0x813d, 0x8137, 0x0132,
    0x0110, 0x8115, 0x811f, 0x011a, 0x810b, 0x010e, 0x0104, 0x8101,
    0x8303, 0x0306, 0x030c, 0x8309, 0x0318, 0x831d, 0x8317, 0x0312,
    0x0330, 0x8335, 0x833f, 0x033a, 0x832b, 0x032e, 0x0324, 0x8321,
    0x0360, 0x8365, 0x836f, 0x036a, 0x837b, 0x037e, 0x0374, 0x8371,
    0x8353, 0x0356, 0x035c, 0x8359, 0x0348, 0x834d, 0x8347, 0x0342,
    0x03c0, 0x83c5, 0x83cf, 0x03ca, 0x83db, 0x03de, 0x03d4, 0x83d1,
    0x83f3, 0x03f6, 0x03fc, 0x83f9, 0x03e8, 0x83ed, 0x83e7, 0x03e2,
    0x83a3, 0x03a6, 0x03ac, 0x83a9, 0x03b8, 0x83bd, 0x83b7, 0x03b2,
    0x0390, 0x8395, 0x839f, 0x039a, 0x838b, 0x038e, 0x0384, 0x8381,
    0x0280, 0x8285, 0x828f, 0x028a, 0x829b, 0x029e, 0x0294, 0x8291,
    0x82b3, 0x02b6, 0x02bc, 0x82b9, 0x02a8, 0x82ad, 0x82a7, 0x02a2,
    0x82e3, 0x02e6, 0x02ec, 0x82e9, 0x02f8, 0x82fd, 0x82f7, 0x02f2,
    0x02d0, 0x82d5, 0x82df, 0x02da, 0x82cb, 0x02ce, 0x02c4, 0x82c1,
    0x8243, 0x0246, 0x024c, 0x8249, 0x0258, 0x825d, 0x8257, 0x0252,
    0x0270, 0x8275, 0x827f, 0x027a, 0x826b, 0x026e, 0x0264, 0x8261,
    0x0220, 0x8225, 0x822f, 0x022a, 0x823b, 0x023e, 0x0234, 0x8231,
    0x8213, 0x0216, 0x021c, 0x8219, 0x0208, 0x820d, 0x8207, 0x0202
};

static uint32_t frame_crc16(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0;
    while (n--)
        crc = ((crc << 8) ^ crc16_table[(crc >> 8) ^ *p++]) & 0xffff;
    return crc;
}

/* Decodes the frame at `pos` into fc->decoded and moves past it. */
static int decode_next(struct flacx *s)
{
    FLACContext *fc = &s->fc;
    uint32_t len;
    uint32_t errors = s->info.io_errors;
    uint8_t *buf = request_frame(s, &len);

    /* A failed read is an error, not the end of the stream: never decode
     * from a window that a failed read left short. */
    if (s->info.io_errors != errors)
        return FLACX_ERR_IO;
    if (len < MIN_FRAME_SIZE)
        return FLACX_END;
    int res = flac_decode_frame(fc, buf, (int)len, no_yield);
    if (res < 0) {
        if (!resync(s))
            return s->pos + MIN_FRAME_SIZE > s->io.size ? FLACX_END : FLACX_ERR_STREAM;
        len = s->win_start + s->win_len - s->pos;
        fc->sample_skip = 0; /* a seek's skip pointed into the bad frame */
    } else if (res > 0) {
        return FLACX_END;
    }
    uint32_t consumed = (uint32_t)fc->gb.index / 8;
    if (consumed > len)
        return FLACX_ERR_STREAM;
    if (frame_crc16(s->win + (s->pos - s->win_start), consumed)) {
        if (!s->info.crc_errors++)
            s->info.crc_first = s->pos;
    }

    s->off = (uint32_t)fc->sample_skip;
    s->avail = (uint32_t)(fc->blocksize - fc->sample_skip);
    s->next_sample = (uint32_t)fc->samplenumber + s->off;
    fc->sample_skip = 0;
    advance(s, consumed);
    return FLACX_OK;
}

static inline int16_t to_s16(int32_t sample, int dither, uint32_t *state)
{
    /* Samples are left-justified to FLAC_OUTPUT_DEPTH bits with sign. */
    const int shift = FLAC_OUTPUT_DEPTH - 16;
    if (dither) {
        /* TPDF: the sum of two uniform values, +-1 LSB at 16 bits. */
        uint32_t r = *state = *state * 1664525u + 1013904223u;
        int32_t a = (int32_t)((r >> 8) & ((1u << shift) - 1));
        int32_t b = (int32_t)((r >> 20) & ((1u << shift) - 1));
        sample += a - b + (1 << (shift - 1));
    }
    sample >>= shift;
    return sample > 32767 ? 32767 : sample < -32768 ? -32768 : (int16_t)sample;
}

/* flacx_read when decimating: source blocks through the filter cascade. */
static int32_t read_decimated(struct flacx *s, int16_t *out, uint32_t frames)
{
    uint32_t written = 0;
    int mono = s->fc.channels == 1;

    while (written < frames) {
        if (s->queue_off < s->queue_len) {
            uint32_t n = s->queue_len - s->queue_off;
            if (n > frames - written)
                n = frames - written;
            const int32_t *q = s->queue + s->queue_off * 2;
            int16_t *o = out + written * 2;
            for (uint32_t i = 0; i < 2 * n; i++)
                o[i] = to_s16(q[i], s->dither_on, &s->dither);
            s->queue_off += n;
            s->out_next += n;
            written += n;
            continue;
        }
        s->queue_off = s->queue_len = 0;
        if (s->source_done) {
            int done;
            s->queue_len = hb_flush(s->hb, s->queue, DECIMATE_QUEUE, &done);
            if (!s->queue_len && done)
                break;
            continue;
        }
        if (!s->avail) {
            int r = decode_next(s);
            if (r == FLACX_END) {
                s->source_done = 1;
                continue;
            }
            if (r < 0)
                return written ? (int32_t)written : r;
            continue;
        }
        uint32_t n = DECIMATE_CHUNK << s->hb->stages;
        if (n > s->avail)
            n = s->avail;
        const int32_t *l = s->fc.decoded[0] + s->off;
        const int32_t *r = mono ? l : s->fc.decoded[1] + s->off;
        s->queue_len = hb_push(s->hb, l, r, n, s->queue);
        s->off += n;
        s->avail -= n;
        s->next_sample += n;
    }
    return (int32_t)written;
}

int32_t flacx_read(struct flacx *s, int16_t *out, uint32_t frames)
{
    if (s->hb)
        return read_decimated(s, out, frames);
    uint32_t written = 0;
    int dither = s->dither_on;
    int mono = s->fc.channels == 1;

    while (written < frames) {
        if (!s->avail) {
            int r = decode_next(s);
            if (r == FLACX_END)
                break;
            if (r < 0)
                return written ? (int32_t)written : r;
            if (!s->avail)
                continue;
        }
        uint32_t n = frames - written < s->avail ? frames - written : s->avail;
        const int32_t *l = s->fc.decoded[0] + s->off;
        const int32_t *r = mono ? l : s->fc.decoded[1] + s->off;
        int16_t *o = out + written * 2;
        for (uint32_t i = 0; i < n; i++) {
            o[2 * i] = to_s16(l[i], dither, &s->dither);
            o[2 * i + 1] = to_s16(r[i], dither, &s->dither);
        }
        s->off += n;
        s->avail -= n;
        s->next_sample += n;
        written += n;
    }
    return (int32_t)written;
}

int flacx_seek(struct flacx *s, uint32_t sample)
{
    s->avail = 0; /* the search decodes over the block being handed out */
    if (!s->hb) {
        if (!seek_sample(s, sample))
            return FLACX_ERR_SEEK;
        s->next_sample = sample;
        return FLACX_OK;
    }
    if (s->info.out_samples && sample >= s->info.out_samples)
        sample = s->info.out_samples - 1;
    /* The filters start far enough back to fill their windows. */
    uint32_t source = hb_reset(s->hb, sample);
    s->queue_off = s->queue_len = 0;
    s->source_done = 0;
    if (!seek_sample(s, source))
        return FLACX_ERR_SEEK;
    s->next_sample = source;
    s->out_next = sample;
    return FLACX_OK;
}

uint32_t flacx_tell(const struct flacx *s) { return s->hb ? s->out_next : s->next_sample; }

int flacx_set_output(struct flacx *s, uint32_t max_rate, enum flacx_dither dither)
{
    uint32_t rate = s->info.sample_rate, stages = 0;
    while (rate > max_rate && stages < HB_MAX_STAGES && !(rate & 1)) {
        rate >>= 1;
        stages++;
    }
    if (rate > max_rate)
        return FLACX_ERR_UNSUPPORTED;
    if (stages && !s->hb) {
        if (s->next_sample || s->avail || s->info.first_frame != s->pos)
            return FLACX_ERR_SEEK; /* only before the first read */
        s->hb = s->io.alloc(s->io.ctx, sizeof *s->hb);
        s->queue = s->io.alloc(s->io.ctx, DECIMATE_QUEUE * 2 * sizeof *s->queue);
        if (!s->hb || !s->queue) {
            if (s->hb)
                s->io.free(s->io.ctx, s->hb);
            if (s->queue)
                s->io.free(s->io.ctx, s->queue);
            s->hb = NULL;
            s->queue = NULL;
            return FLACX_ERR_NO_MEMORY;
        }
        hb_init(s->hb, stages);
    } else if (stages != (s->hb ? s->hb->stages : 0)) {
        return FLACX_ERR_SEEK;
    }
    s->info.out_rate = rate;
    s->info.out_samples = hb_output_count(s->info.total_samples, stages);
    s->dither_on = dither == FLACX_DITHER_OFF ? 0
                 : dither == FLACX_DITHER_ON ? 1
                 : s->fc.bps > 16 || stages;
    return FLACX_OK;
}

const struct flacx_info *flacx_get_info(const struct flacx *s) { return &s->info; }

/* ---- Open and close ------------------------------------------------------ */

int flacx_open(struct flacx **out, const struct flacx_io *io)
{
    *out = NULL;
    struct flacx *s = io->alloc(io->ctx, sizeof *s);
    if (!s)
        return FLACX_ERR_NO_MEMORY;
    memset(s, 0, sizeof *s);
    s->io = *io;
    s->dither = 0x2545f491u;
    s->io_pos = 0xffffffffu; /* unknown: the first fill seeks */

    /* A small window for the metadata; replaced once the frame size is known. */
    s->win_cap = 4096;
    s->win = io->alloc(io->ctx, s->win_cap + FLAC_MAX_OVERREAD);
    int status = s->win ? parse_header(s) : FLACX_ERR_NO_MEMORY;
    if (status == FLACX_OK)
        status = allocate_buffers(s);
    if (status != FLACX_OK) {
        flacx_close(s);
        return status;
    }
    s->pos = (uint32_t)s->fc.metadatalength;
    s->info.out_rate = s->info.sample_rate;
    s->info.out_samples = s->info.total_samples;
    s->dither_on = s->fc.bps > 16;
    *out = s;
    return FLACX_OK;
}

void flacx_close(struct flacx *s)
{
    if (!s)
        return;
    for (int ch = 0; ch < MAX_CHANNELS; ch++)
        if (s->fc.decoded[ch])
            s->io.free(s->io.ctx, s->fc.decoded[ch]);
    if (s->fc.side)
        s->io.free(s->io.ctx, s->fc.side);
    if (s->seekpoints)
        s->io.free(s->io.ctx, s->seekpoints);
    if (s->win)
        s->io.free(s->io.ctx, s->win);
    if (s->hb)
        s->io.free(s->io.ctx, s->hb);
    if (s->queue)
        s->io.free(s->io.ctx, s->queue);
    s->io.free(s->io.ctx, s);
}
