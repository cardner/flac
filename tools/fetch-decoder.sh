#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Downloads Rockbox's FLAC decoder (ffmpeg's, LGPL-2.1-or-later) into
# third_party/libffmpegFLAC/ at a pinned commit and checks every file against
# its SHA-256. It is used unmodified and is not kept in this repository; the
# builds run this when the files are missing. Rockbox's own build headers are
# replaced by src/shim/.
set -eu

COMMIT=82361230bd8d5205e0fb9b0140fb3d2cfe86e203
BASE=https://raw.githubusercontent.com/Rockbox/rockbox/$COMMIT/lib/rbcodec/codecs
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEST=$ROOT/third_party/libffmpegFLAC

# path under $BASE, then its SHA-256
FILES="
libffmpegFLAC/decoder.c c4ae5d12afaa760feb0fd3fbfab7a6b745e8102a9fa307fc5e221a11a078fb2a
libffmpegFLAC/decoder.h df39d6aa271e5ae6118a4a1b89da154c3dbac64817116bdfed02d90ffd58562b
libffmpegFLAC/bitstream.h 59c41d78b7eb2e0b556e9449cafcc4a276f63e1c3c6e9d6ae8ed1ef14b7f3e83
libffmpegFLAC/golomb.h aa9ec8bb7c3c0720e1ac80d986d7dbb673d82b9310a433152cd2e327e5f85086
libffmpegFLAC/arm.S 27532dea0ea83bf6f0ff9a4c0818e1ad0dfad483a0fa0488bf497a4d371e7628
libffmpegFLAC/arm.h 3b339dac1ae6a8ad06c2bab075917d5f4b1265905a30a878a45b1e657a0b9716
libffmpegFLAC/COPYING 512d2d21b6b3384ba64781abb0208a1b87740bc31e2df48e2b206ddb7e4d5779
libffmpegFLAC/README c11ffac4f4b0c4855c647997e4d4a9ad4a54eb3c71adf1e1ff4e4233dd1c7c7d
libffmpegFLAC/README.rockbox 043940a1a2f63e49842c64d6843ffaf7bea19beb5f38b8c17174e9a0e8a67332
lib/ffmpeg_get_bits.h e077665c280c1014eb34d8152386cd0bd23a60ef314589cec599a1a0bfa7e277
lib/ffmpeg_intreadwrite.h 031159052cbd3f3438dd67683b84e2a5d3acc0b5c624b1fb33bc973d85ac2ad3
lib/ffmpeg_bswap.h ab34afe190e4257e436ee0acbe2a196e5c1dcbf09109c0d03f257a9162412ec8
"

sha256() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

mkdir -p "$DEST"
echo "$FILES" | while read -r path sum; do
    [ -n "$path" ] || continue
    file=$DEST/$(basename "$path")
    if [ -f "$file" ] && [ "$(sha256 "$file")" = "$sum" ]; then
        continue
    fi
    echo "fetching $path from Rockbox $COMMIT" >&2
    curl -fsSL --retry 3 "$BASE/$path" -o "$file.part"
    got=$(sha256 "$file.part")
    if [ "$got" != "$sum" ]; then
        rm -f "$file.part"
        echo "$path: SHA-256 $got, expected $sum" >&2
        exit 1
    fi
    mv "$file.part" "$file"
done
