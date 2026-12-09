# third_party

`libffmpegFLAC/` is not kept in this repository. `tools/fetch-decoder.sh`
downloads Rockbox's FLAC decoder into it at a pinned commit and checks each
file's SHA-256; `make` and the host tests run it when the files are missing.
The decoder is ffmpeg's FLAC code, LGPL-2.1-or-later (its `COPYING` comes
with it), used unmodified; `src/shim/` stands in for Rockbox's build headers.
