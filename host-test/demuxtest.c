/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Drives the extension's demuxer object (src/demux.c) on the Mac the way
 * Apple's player does: the factory's object, options, open, info, seek, and
 * reads into a buffer with the packet table and trailer at its end. Checks
 * the table, the timestamps and the trailer of every read, and prints the
 * FNV-1a hash of the packets' PCM, which must equal `flac2wav --hash`.
 *
 *   demuxtest [options] FILE.flac
 *     --buffer N        read buffer bytes (default 131072)
 *     --abort-every K   set the abort byte before every K-th read
 *     --seek MS         seek to MS after open, and hash from there
 *     --pre-reads K     before the seek, K reads as playback would make
 *     --fail-at BYTE    the first port read covering BYTE fails
 *     --gaps            allow timestamps to jump forward (frames skipped
 *                       over damage)
 *     --info            print the info slot's fields and stop
 *     --no-dither       truncate to 16 bits (demux_dither = 0), to compare
 *                       decimated output exactly
 *
 * Exit 0 when every check passes; 1 on a failed check or open; 2 on usage. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "demux.h"

/* ---- The port ------------------------------------------------------------ */

static long live_blocks;
static long fail_at = -1;
static int port_reads_failed;

int demux_port_open(const char *path, void **file, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    *size = (uint32_t)ftell(f);
    *file = f;
    return 0;
}

int demux_port_read(void *file, uint32_t offset, void *buffer, uint32_t bytes, uint32_t *got)
{
    if (offset % DEMUX_BLOCK_BYTES || (uintptr_t)buffer % DEMUX_CACHE_LINE) {
        fprintf(stderr, "unaligned port read at %u\n", offset);
        exit(1);
    }
    if (fail_at >= 0 && fail_at >= (long)offset && fail_at < (long)(offset + bytes)) {
        fail_at = -1;
        port_reads_failed++;
        return -1;
    }
    fseek(file, offset, SEEK_SET);
    *got = (uint32_t)fread(buffer, 1, bytes, file);
    return 0;
}

void demux_port_close(void *file)
{
    fclose(file);
}

void *demux_port_alloc(uint32_t bytes)
{
    void *p = calloc(1, bytes);
    if (p)
        live_blocks++;
    return p;
}

void demux_port_free(void *block)
{
    if (block)
        live_blocks--;
    free(block);
}

uint32_t demux_port_microseconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000000u + t.tv_nsec / 1000);
}

/* ---- The player's side --------------------------------------------------- */

static int failures;

static void check(int ok, const char *what, long a, long b)
{
    if (!ok) {
        failures++;
        if (failures < 10)
            fprintf(stderr, "check failed: %s (%ld, %ld)\n", what, a, b);
    }
}

int main(int argc, char **argv)
{
    uint32_t size = 131072, abort_every = 0, seek_ms = 0, pre_reads = 0;
    int info_only = 0, seek = 0, gaps_ok = 0;
    uint32_t gaps = 0;
    int i = 1;
    for (; i < argc - 1; i++) {
        if (!strcmp(argv[i], "--buffer"))
            size = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--abort-every"))
            abort_every = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--seek"))
            seek = 1, seek_ms = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--pre-reads"))
            pre_reads = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--fail-at"))
            fail_at = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--gaps"))
            gaps_ok = 1;
        else if (!strcmp(argv[i], "--no-dither"))
            demux_dither = 0;
        else if (!strcmp(argv[i], "--info"))
            info_only = 1;
        else
            break;
    }
    if (i != argc - 1) {
        fprintf(stderr, "usage: demuxtest [options] FILE.flac\n");
        return 2;
    }

    struct flac_demux *d = flac_demux_create();
    const struct demux_vtable *vt = *(const struct demux_vtable *const *)d;
    uint32_t options[8] = {0}, info[16] = {0};
    vt->options(d, options);
    if (vt->open(d, argv[i]) != DEMUX_OK) {
        printf("open failed: error %u\n", demux_stats.last_open_error);
        vt->destroy(d);
        return live_blocks ? 3 : 1;
    }
    vt->info(d, info);
    uint32_t rate = info[0xc];
    if (info_only) {
        printf("streams %u duration %u codec %u bitrate %u bits %u channels %u rate %u "
               "frames/packet %u\n",
               info[0], info[1], ((uint8_t *)info)[9], info[3], info[4], info[0xb], rate,
               info[0xd]);
        vt->destroy(d);
        return live_blocks ? 3 : 0;
    }
    uint32_t frames = 0, next_ms = 0, start_ms;
    if (seek && pre_reads) {
        uint8_t *scratch = malloc(size), no = 0;
        for (uint32_t k = 0; k < pre_reads; k++)
            if (vt->read(d, scratch, size, 0, &no) != DEMUX_OK)
                break;
        free(scratch);
    }
    if (seek) {
        if (vt->seek(d, seek_ms) != DEMUX_OK) {
            printf("seek failed\n");
            vt->destroy(d);
            return 1;
        }
        frames = (uint32_t)((uint64_t)seek_ms * rate / 1000);
        next_ms = (uint32_t)((uint64_t)frames * 1000 / rate);
    }

    uint8_t *buffer = malloc(size);
    uint32_t hash = 2166136261u, reads = 0, packets = 0, aborted = 0;
    uint8_t abort_flag = 0;
    uint32_t r;
    do {
        memset(buffer, 0xa5, size); /* stale data must not leak into a packet */
        abort_flag = abort_every && reads % abort_every == abort_every - 1;
        r = vt->read(d, buffer, size, 0, &abort_flag);
        reads++;
        if (r == DEMUX_FAIL)
            break;
        uint32_t *end = (uint32_t *)(buffer + (size & ~3u));
        uint32_t count = end[-2];
        start_ms = end[-3];
        check(end[-1] == 0, "trailer word 0", end[-1], 0);
        if (gaps_ok && end[-3] > next_ms) {
            /* Frames skipped over damage: carry on from where the stream is. */
            gaps++;
            next_ms = end[-3];
            frames = (uint32_t)(((uint64_t)next_ms * rate + 999) / 1000);
            while ((uint64_t)frames * 1000 / rate > next_ms)
                frames--;
        }
        if (gaps_ok && gaps)
            check(end[-3] + 1 >= next_ms, "trailer start ms", end[-3], next_ms), next_ms = end[-3];
        else
            check(end[-3] == next_ms, "trailer start ms", end[-3], next_ms);
        check(count <= ((size & ~3u) - 0x10) / (DEMUX_PACKET_BYTES + 12), "count fits", count, size);
        if (r == DEMUX_ABORTED)
            aborted++;
        const uint32_t *entry = end - 7;
        for (uint32_t k = 0; k < count; k++, entry -= 3) {
            check(entry[0] == (uint32_t)(uintptr_t)(buffer + k * DEMUX_PACKET_BYTES),
                  "packet pointer", k, count);
            check(entry[1] > 0 && entry[1] <= DEMUX_PACKET_BYTES && entry[1] % 4 == 0,
                  "packet length", entry[1], k);
            check(k + 1 == count || entry[1] == DEMUX_PACKET_BYTES, "short packet not last",
                  entry[1], k);
            if (gaps_ok && entry[2] > next_ms) {
                gaps++;
                next_ms = entry[2];
                frames = (uint32_t)(((uint64_t)next_ms * rate + 999) / 1000);
                while ((uint64_t)frames * 1000 / rate > next_ms)
                    frames--;
            }
            if (gaps_ok && gaps)
                check(entry[2] + 1 >= next_ms, "packet ms", entry[2], next_ms), next_ms = entry[2];
            else
                check(entry[2] == next_ms, "packet ms", entry[2], next_ms);
            const uint8_t *p = buffer + k * DEMUX_PACKET_BYTES;
            for (uint32_t b = 0; b < entry[1]; b++)
                hash = (hash ^ p[b]) * 16777619u;
            frames += entry[1] / 4;
            packets++;
            next_ms = (uint32_t)((uint64_t)frames * 1000 / rate);
        }
        /* end-16 is the length handed out, in ms, not a time. */
        if (gaps_ok && gaps) /* frames rebuilt from ms are approximate */
            check(start_ms + end[-4] + 1 >= next_ms && start_ms + end[-4] <= next_ms + 1,
                  "trailer length ms", end[-4], next_ms - start_ms),
                next_ms = start_ms + end[-4];
        else
            check(end[-4] == next_ms - start_ms, "trailer length ms", end[-4], next_ms - start_ms);
        check(r != DEMUX_ABORTED || abort_flag, "aborted without the flag", reads, 0);
    } while (r == DEMUX_OK || r == DEMUX_ABORTED);

    /* After the end, a read hands out nothing and says end again. */
    if (r == DEMUX_END) {
        uint8_t no = 0;
        uint32_t again = vt->read(d, buffer, size, 0, &no);
        uint32_t *end = (uint32_t *)(buffer + (size & ~3u));
        check(again == DEMUX_END && end[-2] == 0, "read after the end", again, end[-2]);
    }
    const struct flacx_info *si = flac_demux_stream_info(d);
    uint32_t total = si ? si->out_samples : 0;
    vt->destroy(d);
    free(buffer);
    check(live_blocks == 0, "memory freed", live_blocks, 0);
    printf("%08x frames %u of %u packets %u reads %u aborted %u result %u errors %u port-fails %d "
           "gaps %u\n",
           hash, frames, total, packets, reads, aborted, r, demux_stats.errors,
           port_reads_failed, gaps);
    if (failures)
        fprintf(stderr, "%d failed check(s)\n", failures);
    return failures || r != DEMUX_END ? 1 : 0;
}
