/* SPDX-License-Identifier: GPL-3.0-only
 *
 * The FLAC Self-Test screen, for development builds only (make SELFTEST=1).
 * It lists the .flac files in /Reprise/Data/Extensions/flac/. Choosing one
 * runs it through the demuxer object as the player does (open, info, reads
 * into the packet table) and checks the packets, their timestamps and the
 * FNV-1a hash of the PCM, which must match
 * `host-test/build/demuxtest --hash FILE` on the Mac. */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "rv_ui.h"

#include "demux.h"
#include "flacsrc.h"
#include "selftest.h"

#define MAX_FILES 24
#define NAME_BYTES 96
#define DATA_FOLDER "/Reprise/Data/Extensions/flac/"
#define TEST_BUFFER_BYTES (128u * 1024u)
#define TICK_MS 10
#define ROW_BYTES 64

static rv_extension_handle self;

void selftest_init(rv_extension_handle handle)
{
    self = handle;
}

/* ---- The file list ------------------------------------------------------- */

static char names[MAX_FILES][NAME_BYTES];
static uint32_t file_count;

static void collect(const char *entry, int is_folder, void *arg)
{
    (void)arg;
    if (is_folder || file_count >= MAX_FILES || !demux_is_flac_path(entry))
        return;
    uint32_t i = 0;
    for (; entry[i] && i < NAME_BYTES - 1; i++)
        names[file_count][i] = entry[i];
    names[file_count][i] = 0;
    file_count++;
}

/* ---- The test run -------------------------------------------------------- */

enum { RUN_IDLE, RUN_ACTIVE, RUN_DONE, RUN_OPEN_FAILED, RUN_READ_FAILED, RUN_NO_MEMORY };

static struct {
    int state;
    struct flac_demux *demux;
    uint8_t *buffer;
    struct rv_timer *timer;
    uint32_t chosen;
    uint32_t info[16];        /* what the info slot wrote */
    struct flacx_info stream; /* kept after close */
    uint32_t frames, packets, reads, hash;
    uint32_t busy_us, read_us_max;
    uint32_t bad_tables; /* packets out of place, or a broken trailer */
    uint32_t bad_times;  /* timestamps that do not follow on */
    uint32_t next_ms;    /* the timestamp the next packet should carry */
    uint8_t abort;
} run;

static const struct demux_vtable *vt(void)
{
    return *(const struct demux_vtable *const *)run.demux;
}

static void close_run(void)
{
    rv_timer_cancel(self, &run.timer);
    if (run.demux) {
        const struct flacx_info *info = flac_demux_stream_info(run.demux);
        if (info)
            run.stream = *info;
        vt()->destroy(run.demux); /* as Apple deletes a demuxer */
    }
    run.demux = NULL;
    if (run.buffer)
        rv_free(self, run.buffer);
    run.buffer = NULL;
}

static void finish(int state)
{
    close_run();
    run.state = state;
}

/* Checks one read's packets and trailer the way the player reads them. */
static void take_packets(uint8_t *buffer, uint32_t size)
{
    uint32_t *end = (uint32_t *)(buffer + (size & ~3u));
    uint32_t count = end[-2];
    const uint32_t *entry = end - 7;
    uint32_t rate = run.info[0xc] ? run.info[0xc] : 1;
    if (end[-1] != 0 || end[-3] != run.next_ms)
        run.bad_tables++;
    for (uint32_t i = 0; i < count; i++, entry -= 3) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)entry[0];
        uint32_t len = entry[1];
        if (p != buffer + i * DEMUX_PACKET_BYTES || len == 0 || len > DEMUX_PACKET_BYTES ||
            len % 4) {
            run.bad_tables++;
            continue;
        }
        if (entry[2] != run.next_ms)
            run.bad_times++;
        for (uint32_t b = 0; b < len; b++)
            run.hash = (run.hash ^ p[b]) * 16777619u;
        run.frames += len / 4;
        run.packets++;
        run.next_ms = (uint32_t)((uint64_t)run.frames * 1000u / rate);
    }
    if (end[-4] != run.next_ms - end[-3]) /* the length handed out, in ms */
        run.bad_times++;
}

static void slice(void *arg)
{
    (void)arg;
    uint32_t t0 = Clock_GetMicroseconds();
    uint32_t r = vt()->read(run.demux, run.buffer, TEST_BUFFER_BYTES, 0, &run.abort);
    uint32_t us = Clock_GetMicroseconds() - t0;
    run.busy_us += us;
    if (us > run.read_us_max)
        run.read_us_max = us;
    run.reads++;
    if (r == DEMUX_OK || r == DEMUX_END)
        take_packets(run.buffer, TEST_BUFFER_BYTES);
    if (r == DEMUX_END)
        finish(RUN_DONE);
    else if (r != DEMUX_OK)
        finish(RUN_READ_FAILED);
    rv_ui_refresh(self, "result");
}

static void begin(uint32_t index)
{
    close_run();
    memset(&run, 0, sizeof run);
    run.chosen = index;
    run.hash = 2166136261u;
    char path[sizeof DATA_FOLDER + NAME_BYTES];
    rv_format(path, sizeof path, "%s%s", DATA_FOLDER, names[index]);

    /* As the player does: the factory, the options call, open, info, seek. */
    run.demux = flac_demux_create();
    run.buffer = rv_alloc(self, TEST_BUFFER_BYTES);
    if (!run.demux || !run.buffer) {
        finish(RUN_NO_MEMORY);
        return;
    }
    uint32_t options[8] = {0};
    vt()->options(run.demux, options);
    if (vt()->open(run.demux, path) != DEMUX_OK) {
        finish(RUN_OPEN_FAILED);
        return;
    }
    vt()->info(run.demux, run.info);
    run.stream = *flac_demux_stream_info(run.demux);
    if (vt()->seek(run.demux, 0) != DEMUX_OK) {
        finish(RUN_READ_FAILED);
        return;
    }
    run.state = RUN_ACTIVE;
    run.timer = rv_timer_start(self, TICK_MS, 1, slice, NULL);
    if (!run.timer)
        finish(RUN_NO_MEMORY);
}

/* ---- Screens ------------------------------------------------------------- */

uint32_t selftest_files_count(const struct rv_context *ctx)
{
    (void)ctx;
    file_count = 0;
    rv_folder_list(self, "", collect, NULL);
    return file_count;
}

const char *selftest_files_row(const struct rv_context *ctx, uint32_t index, const char **detail)
{
    (void)ctx;
    *detail = NULL;
    return index < file_count ? names[index] : "";
}

int selftest_files_select(const struct rv_context *ctx, uint32_t index)
{
    (void)ctx;
    if (index < file_count) {
        begin(index);
        rv_ui_push(self, "result", NULL);
    }
    return 0;
}


enum { ROW_FILE, ROW_STATE, ROW_FORMAT, ROW_AUDIO, ROW_SPEED, ROW_READ, ROW_HASH, ROW_CHECKS,
       ROW_CRC, ROW_SAMPLES, ROW_COUNT };

static char row_text[ROW_COUNT][ROW_BYTES];

static const char *state_text(void)
{
    switch (run.state) {
    case RUN_ACTIVE: return "Reading...";
    case RUN_DONE: return "Finished";
    case RUN_OPEN_FAILED: return "Open failed";
    case RUN_READ_FAILED: return "Read failed";
    case RUN_NO_MEMORY: return "Out of memory";
    default: return "Not started";
    }
}

uint32_t selftest_result_count(const struct rv_context *ctx)
{
    (void)ctx;
    return ROW_COUNT;
}

const char *selftest_result_row(const struct rv_context *ctx, uint32_t index, const char **detail)
{
    (void)ctx;
    char *t = row_text[index];
    *detail = NULL;
    uint32_t rate = run.info[0xc] ? run.info[0xc] : 1;
    uint32_t audio_ms = (uint32_t)((uint64_t)run.frames * 1000 / rate);
    switch (index) {
    case ROW_FILE:
        rv_format(t, ROW_BYTES, "%s", names[run.chosen]);
        break;
    case ROW_STATE:
        if (run.state == RUN_OPEN_FAILED)
            rv_format(t, ROW_BYTES, "Open failed: %s",
                      flac_open_error_text(demux_stats.last_open_error));
        else
            rv_format(t, ROW_BYTES, "%s", state_text());
        break;
    case ROW_FORMAT:
        rv_format(t, ROW_BYTES, "%u Hz %u-bit, file %u Hz %u-bit %uch",
                  (unsigned)run.info[0xc], (unsigned)run.info[4],
                  (unsigned)run.stream.sample_rate, (unsigned)run.stream.bits,
                  (unsigned)run.stream.channels);
        break;
    case ROW_AUDIO:
        rv_format(t, ROW_BYTES, "%u.%u s of %u.%u s", (unsigned)(audio_ms / 1000),
                  (unsigned)(audio_ms / 100 % 10), (unsigned)(run.info[1] / 1000),
                  (unsigned)(run.info[1] / 100 % 10));
        break;
    case ROW_SPEED: {
        uint32_t ms = run.busy_us / 1000 ? run.busy_us / 1000 : 1;
        uint32_t tenths = (uint32_t)((uint64_t)audio_ms * 10 / ms);
        rv_format(t, ROW_BYTES, "%u.%ux real time", (unsigned)(tenths / 10),
                  (unsigned)(tenths % 10));
        break;
    }
    case ROW_READ:
        rv_format(t, ROW_BYTES, "Reads %u, longest %u ms", (unsigned)run.reads,
                  (unsigned)(run.read_us_max / 1000));
        break;
    case ROW_HASH:
        rv_format(t, ROW_BYTES, "Hash %08x", (unsigned)run.hash);
        break;
    case ROW_CHECKS:
        if (run.bad_tables || run.bad_times)
            rv_format(t, ROW_BYTES, "Packets bad %u, times bad %u", (unsigned)run.bad_tables,
                      (unsigned)run.bad_times);
        else
            rv_format(t, ROW_BYTES, "Packets ok (%u)", (unsigned)run.packets);
        break;
    case ROW_CRC:
        if (run.stream.crc_errors)
            rv_format(t, ROW_BYTES, "CRC errors %u, 1st at %u", (unsigned)run.stream.crc_errors,
                      (unsigned)run.stream.crc_first);
        else
            rv_format(t, ROW_BYTES, "CRC ok");
        break;
    case ROW_SAMPLES:
        rv_format(t, ROW_BYTES, "Samples %u of %u", (unsigned)run.frames,
                  (unsigned)run.stream.out_samples);
        break;
    }
    return t;
}

void selftest_unload(void)
{
    close_run();
}
