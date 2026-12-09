/* Runs flacsrc + libffmpegFLAC, built exactly as for the iPod (ARM926,
 * Rockbox's arm.S), inside an emulator on the Mac: emu/run.py loads the
 * FLAC file at FILE_BASE, fills the job block and starts _start. The PCM
 * output goes to OUT_BASE so it can be compared sample by sample with the
 * C build (host-test/flac2wav). */
#include <stddef.h>
#include <stdint.h>
#include "flacsrc.h"

struct job {
    uint32_t file, size;    /* the FLAC file in memory */
    uint32_t out, out_cap;  /* S16 stereo output, capacity in frames */
    uint32_t heap, heap_size;
    uint32_t frames;        /* out: frames written */
    int32_t status;         /* out: last flacx status */
    uint32_t total_samples; /* out */
};

void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--)
        *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    if (a < b)
        while (n--)
            *a++ = *b++;
    else
        while (n--)
            a[n] = b[n];
    return d;
}
void *memset(void *d, int c, size_t n)
{
    uint8_t *a = d;
    while (n--)
        *a++ = (uint8_t)c;
    return d;
}
int memcmp(const void *x, const void *y, size_t n)
{
    const uint8_t *a = x, *b = y;
    for (; n; n--, a++, b++)
        if (*a != *b)
            return *a - *b;
    return 0;
}

static struct job *job;
static uint32_t file_pos, heap_used;

static int32_t io_read(void *ctx, void *buffer, uint32_t bytes)
{
    (void)ctx;
    if (file_pos >= job->size)
        return 0;
    if (bytes > job->size - file_pos)
        bytes = job->size - file_pos;
    memcpy(buffer, (const uint8_t *)job->file + file_pos, bytes);
    file_pos += bytes;
    return (int32_t)bytes;
}
static int io_seek(void *ctx, uint32_t position)
{
    (void)ctx;
    file_pos = position;
    return 0;
}
static void *io_alloc(void *ctx, uint32_t bytes)
{
    (void)ctx;
    bytes = (bytes + 7) & ~7u;
    if (heap_used + bytes > job->heap_size)
        return NULL;
    void *p = (uint8_t *)job->heap + heap_used;
    heap_used += bytes;
    return p;
}
static void io_free(void *ctx, void *block)
{
    (void)ctx;
    (void)block;
}

void harness_main(struct job *j)
{
    job = j;
    struct flacx_io io = {0, io_read, io_seek, io_alloc, io_free, j->size};
    struct flacx *s;
    j->status = flacx_open(&s, &io);
    if (j->status)
        return;
    j->total_samples = flacx_get_info(s)->total_samples;
    int16_t *out = (int16_t *)j->out;
    int32_t got;
    while (j->frames < j->out_cap &&
           (got = flacx_read(s, out + j->frames * 2,
                             j->out_cap - j->frames < 1024 ? j->out_cap - j->frames : 1024)) > 0)
        j->frames += (uint32_t)got;
    j->status = j->frames < j->out_cap ? got : 0;
}
