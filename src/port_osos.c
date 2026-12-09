/* SPDX-License-Identifier: GPL-3.0-only
 *
 * The demuxer's port on the iPod: Apple's own file functions and heap, which
 * work on the player's task (the rv_ services are for the UI task). */

#include "osos-2.0.5.h"
#include "rv_libc.h"

#include "demux.h"

/* File_OpenLegacyPath's path: a volume, then the path bytes. */
struct osos_path {
    uint16_t volume;
    char text[258];
};

/* FUN_0809d594: true for paths on the volume Apple's buffered file class
 * opens as 4 (it opens every other path as volume 0). */
#define OSOS_PATH_ON_VOLUME_4 0x0809d594u
#define FOURCC_DATA 0x64617461u /* 'data' */
#define READ_MODE 1
#define END_OF_FILE (-39)

int demux_port_open(const char *path, void **file, uint32_t *size)
{
    struct osos_path p;
    uint32_t n = 0;
    *file = NULL;
    *size = 0;
    if (!path)
        return -1;
    for (; path[n]; n++) {
        if (n >= sizeof p.text - 1)
            return -1;
        p.text[n] = path[n];
    }
    p.text[n] = 0;
    p.volume = ((int (*)(const char *))OSOS_PATH_ON_VOLUME_4)(path) ? 4 : 0;
    void *handle = NULL;
    if (File_OpenLegacyPath(&p, FOURCC_DATA, READ_MODE, &handle) || !handle)
        return -1;
    uint32_t bytes = 0;
    if (File_GetLegacyHandleSize(handle, &bytes) || !bytes) {
        File_CloseLegacyHandle(handle);
        return -1;
    }
    *file = handle;
    *size = bytes;
    return 0;
}

int demux_port_read(void *file, uint32_t offset, void *buffer, uint32_t bytes, uint32_t *got)
{
    *got = 0;
    if (File_SeekLegacyHandle64(file, (int64_t)offset, 0))
        return -1;
    int result = File_ReadLegacyHandle(file, buffer, bytes, 0, got);
    return result && result != END_OF_FILE ? -1 : 0;
}

void demux_port_close(void *file)
{
    File_CloseLegacyHandle(file);
}

void *demux_port_alloc(uint32_t bytes)
{
    void *block = Runtime_OperatorNew(bytes);
    if (block)
        memset(block, 0, bytes);
    return block;
}

void demux_port_free(void *block)
{
    if (block)
        Runtime_OperatorDelete(block);
}

uint32_t demux_port_microseconds(void)
{
    return Clock_GetMicroseconds();
}
