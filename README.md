# FLAC for RepriseOS

Plays FLAC files in the Music app of an iPod classic running
[RepriseOS](https://github.com/RepriseOS/repriseos). The decoder is Rockbox's.

## For listeners

**What plays:** FLAC, mono or stereo, up to 24-bit, with scrubbing and seeking.
Up to 48 kHz plays as it is. Hi-res is converted:
- 88.2, 176.4 and 352.8 kHz play at 44.1 kHz;
- 96, 192 and 384 kHz play at 48 kHz.

24-bit is reduced to 16-bit with dither.

**What doesn't:**
- rates below 8 kHz, or above 48 kHz that do not halve evenly down to it;
  the player skips such tracks;
- files with more than two channels, which are untested.

**The tracks must be in the iPod library.** RepriseOS plays what Apple's
database lists, so a sync tool has to add the FLAC files as tracks, for
example Walkman Sync. Copying files to the disk is not enough.

**Install:**
1. Copy `flac.rvx` from the
   [latest release](https://github.com/cardner/flac/releases/latest) to
   `/Reprise/Extensions/` in disk mode, or install it from the RepriseOS
   catalog.
2. Restart.
3. Turn FLAC on in **Settings → Extensions**.

It needs RepriseOS 0.5.2 or newer.

**Settings → FLAC** (after Sound Check; in **Settings → Sound** when the
Sound Menu extension is on):

| Row | |
|---|---|
| FLAC Playback | On plays `.flac` tracks; Off makes the player skip them. Safe to change while a FLAC track plays: it applies from the next track |
| Statistics | what the player has asked of the extension since the iPod started |

To turn FLAC off completely, use **Settings → Extensions** with no FLAC
track playing or paused, or use FLAC Playback.

**Reporting a problem:** open an
[issue](https://github.com/cardner/flac/issues) and include:
- the RepriseOS version;
- the file's rate, bit depth and channels;
- the Statistics screen;
- any crash report in `/Reprise/Crashes/`.

## Layout

| Path | What |
|---|---|
| `third_party/libffmpegFLAC/` | Rockbox's decoder (ffmpeg's FLAC, LGPL-2.1+), used **unmodified**. Not in git: `tools/fetch-decoder.sh` downloads it at a pinned commit and checks SHA-256 sums; `make` runs it when needed |
| `src/shim/` | Stand-ins for the Rockbox headers the decoder includes; `freestanding/` is for the iPod build only |
| `src/flacsrc.[ch]` | The stream layer: header, seektable, buffered reads, seek, resync, S16 stereo output with TPDF dither. Adapted from Rockbox's `flac.c` onto I/O and allocator callbacks |
| `src/halfband.[ch]` | Decimation for files above 48 kHz: halves the rate up to three times with half-band FIR filters (designed and measured by `host-test/halfband.py`). Built as ARM |
| `src/demux.[ch]` | The demuxer object Apple's player drives: the WAV demuxer's vtable and read contract (`docs/firmware-notes.md`), on top of `flacsrc`. Built as ARM |
| `src/port_osos.c` | The demuxer's file and memory on the iPod: Apple's file functions and heap, usable on the player's task |
| `src/main.c` | The extension: the hook at both demuxer factory calls, and Settings → FLAC (the FLAC Playback switch and the Statistics counters) |
| `src/selftest.c` | Settings → FLAC → Self-Test, in development builds only (`make SELFTEST=1`): runs a file through the demuxer as the player does |
| `host-test/` | Mac harness built from the same sources (`flac2wav`, and `demuxtest` for the demuxer object), `decimref` (a whole-signal decimation reference), and the test suite |

## Build

You need:
- the `rvx-sdk` directory of a RepriseOS release whose API suits the
  manifest's `api` (2.6: RepriseOS v0.5.2 or v0.5.3);
- Rockbox's ARM compiler (`arm-elf-eabi-`, built with
  `rockboxdev.sh --target=a` at the revision in the release's
  `dependencies.lock`).

```bash
make SDK=/path/to/repriseos/rvx-sdk CROSS_COMPILE=/path/to/arm-elf-eabi- PYTHON=python3
```

Or put the three variables in `config.mk`, which git ignores, and run `make`.
Output: `build/flac.rvx`. The decoder and Rockbox's ARMv5 assembly are built
as ARM; the rest is Thumb.

`make SELFTEST=1` builds a development package into `build-selftest/`, with
Settings → FLAC → Self-Test (below).

## Releasing

1. Raise `version` in `manifest.toml`.
2. Push a tag `v<version>`.

CI (`.github/workflows/build.yml`) builds with the pinned SDK, runs the host
tests and publishes a GitHub Release with `flac.rvx`. The
[RepriseOS catalog](https://github.com/RepriseOS/extensions/tree/main/catalog)
picks up new releases on its own.

## Test on the Mac

```bash
python3 -I host-test/run.py
```

It generates a corpus with `sox` and `flac` and checks `flac2wav` against
`flac -d`:
- up to 16-bit, the output must be bit-exact;
- deeper files must be within 2 LSB after dithering;
- random seeks must land on the exact sample;
- damaged files must resync without crashing;
- the build runs under AddressSanitizer and UBSan.

The suite also checks that memory is freed.

## On the iPod

### The self-test (development builds)

`make SELFTEST=1` builds into `build-selftest/` with an extra row,
**Settings → FLAC → Self-Test**. Copy `.flac` files to
`/Reprise/Data/Extensions/flac/` and choose one. The result screen shows:

| Row | Meaning |
|---|---|
| Format | the rate and bits handed to the player, then the file's rate, bits and channels (above 48 kHz the two rates differ: the file is decimated) |
| Audio | how much of the file has been decoded |
| Speed | audio decoded per second of decoding; 10x means 10 s of audio per 1 s of CPU |
| Reads | how many reads, and the longest |
| Hash | FNV-1a of the decoded output |

Compare the hash with the first field `demuxtest` prints on the Mac:

```bash
host-test/build/demuxtest /path/to/the/same.flac
```

A match means the iPod's ARM build, assembly included, decodes (and
decimates) exactly as the tested C build does. Expected hashes for the test
files are in `host-test/device-test-hashes.txt`.

To remove the extension, delete `flac.rvx`.
