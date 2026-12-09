# SPDX-License-Identifier: GPL-3.0-only
# Builds the host harness from the extension's own decoder sources.
SRC := ../src
DEC := ../third_party/libffmpegFLAC
# Rockbox's decoder is downloaded, not kept in git (../third_party/README.md).
ifeq ($(wildcard $(DEC)/decoder.c),)
$(shell sh ../tools/fetch-decoder.sh >&2)
$(if $(shell test -f $(DEC)/decoder.c && echo y),,$(error ../tools/fetch-decoder.sh failed))
endif
DEC_HEADERS := $(addprefix $(DEC)/,decoder.h bitstream.h golomb.h ffmpeg_get_bits.h ffmpeg_intreadwrite.h ffmpeg_bswap.h)
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -fsanitize=address,undefined \
    -fno-sanitize=shift  # the vendored ffmpeg bit reader shifts signed ints, as ffmpeg does
CPPFLAGS += -DFLACX_HOST -I$(SRC) -I$(SRC)/shim -I$(DEC)

build/flac2wav: flac2wav.c $(SRC)/flacsrc.c $(SRC)/halfband.c $(DEC)/decoder.c $(wildcard $(SRC)/*.h $(SRC)/shim/*.h) $(DEC_HEADERS)
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ flac2wav.c $(SRC)/flacsrc.c $(SRC)/halfband.c $(DEC)/decoder.c

build/demuxtest: demuxtest.c $(SRC)/demux.c $(SRC)/flacsrc.c $(SRC)/halfband.c $(DEC)/decoder.c $(wildcard $(SRC)/*.h $(SRC)/shim/*.h) $(DEC_HEADERS)
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ demuxtest.c $(SRC)/demux.c $(SRC)/flacsrc.c $(SRC)/halfband.c $(DEC)/decoder.c

build/decimref: decimref.c $(SRC)/halfband.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ decimref.c

all: build/flac2wav build/demuxtest build/decimref

clean:
	rm -rf build
.PHONY: all clean
