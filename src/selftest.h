/* SPDX-License-Identifier: GPL-3.0-only
 *
 * The FLAC Self-Test screens (selftest.c), built only with make SELFTEST=1. */
#ifndef FLAC_SELFTEST_H
#define FLAC_SELFTEST_H

#include "rv_api.h"

const char *flac_open_error_text(uint32_t error);

#ifdef FLAC_SELFTEST
void selftest_init(rv_extension_handle handle);
void selftest_unload(void);
uint32_t selftest_files_count(const struct rv_context *ctx);
const char *selftest_files_row(const struct rv_context *ctx, uint32_t index, const char **detail);
int selftest_files_select(const struct rv_context *ctx, uint32_t index);
uint32_t selftest_result_count(const struct rv_context *ctx);
const char *selftest_result_row(const struct rv_context *ctx, uint32_t index, const char **detail);

#define SELFTEST_SCREENS                                                                        \
    RV_SCREEN_DYNAMIC_LIST("files", "FLAC Self-Test", selftest_files_count, selftest_files_row, \
                           .dynamic.select = selftest_files_select,                             \
                           .dynamic.empty = "Copy .flac files to /Reprise/Data/Extensions/flac/"), \
        RV_SCREEN_DYNAMIC_LIST("result", "Player Path", selftest_result_count,                  \
                               selftest_result_row),
#define SELFTEST_ROWS RV_ROW_PUSH("Self-Test", "files"),
#else
#define SELFTEST_SCREENS
#define SELFTEST_ROWS
#endif

#endif