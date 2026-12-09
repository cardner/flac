/* SPDX-License-Identifier: GPL-3.0-only
 * Stand-in for Rockbox's platform.h, codecs.h and codeclib.h: just what the
 * libffmpegFLAC in third_party/ needs, for the RVX build and the host test build. */
#ifndef FLACX_PLATFORM_H
#define FLACX_PLATFORM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>

#ifdef FLACX_HOST
#include <string.h>
#else
#include "rv_libc.h"
#endif

/* No IRAM: Apple owns 0x22000000. Everything lives in the extension's heap. */
#define ICODE_ATTR
#define ICONST_ATTR
#define IBSS_ATTR
#define NO_PROF_ATTR
#define NO_INLINE __attribute__((noinline))
#define UNUSED_ATTR __attribute__((unused))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define MEM_ALIGN_ATTR __attribute__((aligned(16)))

/* bitstream.h compares these; left undefined they would all read as 0 and
 * match, picking the PortalPlayer settings. Give them distinct values. */
#define MCF5250 1
#define PP5022 2
#define PP5024 3
#define ATJ213X 4
#define CONFIG_CPU 0x8702
#define ARCH_M68K 1
#define ARCH 2
#define MEMORYSIZE 64

#if !defined(FLACX_HOST)
/* S5L8702: ARM926EJ-S, ARMv5TE. */
#define CPU_ARM 1
#define CPU_ARM_CLASSIC 1
#define ARM_ARCH 5
#endif

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

static inline uint16_t swap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint32_t swap32(uint32_t v) { return __builtin_bswap32(v); }
#define letoh32(x) (x)
#define betoh32(x) swap32(x)

/* floor(log2(v)), 0 for 0: what golomb.h asks of av_log2. */
static inline int av_log2(unsigned int v) { return v ? 31 - __builtin_clz(v) : 0; }

#endif
