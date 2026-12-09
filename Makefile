# SPDX-License-Identifier: GPL-3.0-only
#   make SDK=/path/to/repriseos/rvx-sdk CROSS_COMPILE=arm-elf-eabi- PYTHON=python3.11
#   make ... SELFTEST=1   adds Settings > FLAC > Self-Test, for development
# config.mk, if present and not in git, can set SDK, CROSS_COMPILE and PYTHON.
-include config.mk
SDK ?= $(error set SDK to the rvx-sdk directory of a RepriseOS release)

# Rockbox's decoder is downloaded, not kept in git (third_party/README.md):
# fetched before anything compiles when it is missing.
DECODER := third_party/libffmpegFLAC
ifneq ($(filter-out clean,$(or $(MAKECMDGOALS),all)),)
ifeq ($(wildcard $(DECODER)/decoder.c),)
$(shell sh tools/fetch-decoder.sh >&2)
$(if $(shell test -f $(DECODER)/decoder.c && echo y),,$(error tools/fetch-decoder.sh failed))
endif
endif

# The decoder's hot loops and Rockbox's ARMv5 assembly run as ARM; the rest
# is Thumb to save RAM (rvx-sdk/docs/modules.md#arm).
# demux.c is Apple's vtable target, so it is ARM too.
main_SOURCES := src/main.c src/flacsrc.c src/port_osos.c
main_ARM_SOURCES := src/demux.c src/halfband.c $(DECODER)/decoder.c $(DECODER)/arm.S

# Rockbox's decoder is used unmodified; quiet the warnings it raises
# under the SDK's -Werror.
EXTRA_CFLAGS := -Isrc -Isrc/shim -Isrc/shim/freestanding -I$(DECODER) \
    -Wno-sign-compare -Wno-unused-parameter -Wno-unused-function -Wno-implicit-fallthrough

ifeq ($(SELFTEST),1)
OUT := build-selftest
main_SOURCES += src/selftest.c
EXTRA_CFLAGS += -DFLAC_SELFTEST
endif

include $(SDK)/rv.mk

