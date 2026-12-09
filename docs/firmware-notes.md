<!-- Notes from reverse engineering Apple's OSOS 2.0.5 firmware (iPod classic 6G/7G) for this extension: addresses, call sites and object layouts, no firmware code. -->

# Phase 1 findings: OSOS 2.0.5 audio path

Addresses are load addresses in `firmware-work/osos.elf` (the image the repo's
Ghidra tooling prepares), which match the repo's Ghidra export and
`rvx-sdk/osos-2.0.5.h`. Raw `osos.bin` offsets do **not** map linearly: the
IRAM block (0xAF98 bytes) sits between them.

**`FUN_xxxxxxxx` names in the export are stale.** Many functions were carried
over from 2.0.4 and keep their 2.0.4 auto-names, so the name's address is not
the function's start. Always go by address: `FUN_081f1c38` starts at
`081f1828`.

Tools: `re/xref.py` (functions, references, callers, comments) and `re/find.py`
(bytes, words, strings, dumps). The repo's export has no direct-call references,
so `xref.py` adds ARM `BL`/`BLX`/`B` edges decoded from the ELF. Thumb calls are
not decoded yet. `re/ghidra.sh decompile|callers|vtables ADDR…` queries the
fresh Ghidra project (`ghidra-project/osos`), which has the repo's names applied
by `re/ghidra/ApplyNames.java`.

## Established

| What | Where | Evidence |
|---|---|---|
| Capability list reported to iTunes: `AudioCodecs` with AIFF, MP3, WAV, AAC (LC, VBR, PNS), AppleLossless (MaximumBitDepth, Untruncated), Audible Type1–4, `MaximumSampleRate` 0xBB80 (48 kHz), `MaximumBitDepth`, Mono/Stereo/Multichannel | strings at `08145d64`… | Tells iTunes what to sync or transcode. Not the decoder dispatch, but relevant to phase 3 (FLAC is not, and need not be, listed) |
| RIFF/WAVE parser over an in-memory buffer | `FUN_0812c7a0` | Big-endian `RIFF` at +0 and `WAVE` at +8 (constants at `0812c884`); finds `fmt ` and `data` chunks via `FUN_0812c68c`; stores the fmt chunk at +0x10, data length at +0xc, data offset at +8 |
| …its callers | `081fd4f4` ← `081fd67c` ← `081fd484` / `081fd5dc` ← `081f1738` ← `081f1828` (exported as `FUN_081f1c38`) ← tail-call at `081f1c78` from an unidentified function that first makes a virtual call through vtable slot +0x14 | ARM `BL`/`B` edges. Role not yet known: playback, or the eApp/GameSound WAV loader (`eapp_sound_load` also reads WAVs). The chain is far from the GameAudio code (`0817e…`–`0817f…`, `082bd4…`). **Next: decompile `081f1828` and the function ending at `081f1c78` in Ghidra** |
| WAV *writer* (not playback) | `FUN_08156ddc` | Byte string `RIFFWAVEfmt data` at `08157078`; called from `Audio_StartDiagnosticWavCapture` and from `FUN_082745ac` (recording path) |
| Voice-memo / diagnostic file names | `.wav` at `0818cdd8`, `08198890`, `08199108`; `MeCCA_PCM_Output.wav` | Timestamped recording names; diagnostic PCM capture. Not playback |
| M4A sample-entry codec checks (`mp4a`, `alac`) | `FUN_0814971c`, `FUN_081b8c8c` | Both read the `mp4a`/`alac` FourCCs. `FUN_0814971c` ← `FUN_081b7b44` and `FUN_081b8c8c`; `FUN_081b7b44` ← `FUN_081bd7f8` |
| Probable media-file opener | `FUN_081bd7f8` | Calls the M4A chain; sits beside `MediaDRM_LoadCdatSamplesInRange` (`081bd218`) and `MediaDRM_LoadSlot3SamplesInRange` (`081bd444`). **Next: confirm, then look for its WAV/MP3/AIFF siblings: that is the format dispatch** |
| AIFF word constant | `080eb8ac` | Not yet traced |

No `fLaC` string exists anywhere in the firmware, as expected.

## The format dispatch (Gate 1 answer)

The player picks a **demuxer** from the file extension alone, constructs it from
a six-way switch, and drives it through a small vtable. That is a clean C2 seam.

| What | Where | Evidence |
|---|---|---|
| Extension classifier | `FUN_08087148(path, &type)` | Lower-cases the last 5 chars and compares them against the table at `0808735c`: `mp3`→0; `aif` `afc` `aiff` `aifc`→1; `m4a` `m4b` `m4p` `m4v` `mp4` `mov` `aax`→2; `wav`→3; `pcm`→4; `aa`→5. Anything else (`.flac`) returns 1: unsupported |
| Demuxer factory | `FUN_08200064(?, path, &obj)` | `switch(type)`: 0 MP3 `FUN_08279370`, 1 AIFF `FUN_080eb9f8`, 2 MP4 `FUN_081bdb50` (0x2e0 bytes), 3 WAV `FUN_0828c33c` (0x440), 4 raw PCM `FUN_082799a0` (0x40), 5 Audible `FUN_0812da18` (0x38). Returns 0 and stores the object, or 1 |
| Factory call sites (**C2 hook sites**) | `BL` at `081d9074` (word `eb009bfa`) and at `081fc160` (word `eb000fbf`) | Both in ARM code inside the raw-site range. Callers: `FUN_081d9048` (vtable slot `08996be8`) and `FUN_081fc128` (vtable slot `0899958c`): two track-source classes with parallel vtables. Not yet known which is the normal player and which the gapless/look-ahead one; hook both |
| Shared buffered file class | ctor `FUN_081eb37c(obj, path, bufsize, mode)` (0x114 bytes) | Used by every demuxer's open, the WAV writer and others. Vtable: +4 delete, +8 open, +0xc close, +0x10 read(buf, size, count), +0x14 seek(lo, hi, whence), +0x18 size |
| Demuxer vtable layout | MP3 `089ae388`, MP4 `08994a58`, raw PCM `089ae3d4` | +4 delete, **+8 open(path)**, +0xc ?, **+0x10 seek(ms)**, **+0x14 read packets(buf, size, ?, ?, flags)**, **+0x18 get info(out)**, +0x1c… defaults from the base (`082661a0` returns 0, the rest return 3) |
| Raw-PCM demuxer (`.pcm`) | ctor `082799a0`, open `08279928`, setup `0827989c` | Headerless 44100 Hz, 16-bit, 2 channels (`DAT_08279920` = 44100, 1411200 bit/s). Duration = size × 8 / bitrate. This is the model for a FLAC demuxer |
| Raw-PCM get info | `FUN_08279558` | Writes `out[0]=1`, `out[1]=duration ms`, `out[3]=bitrate`, byte `out+9 = 6` (codec id: PCM), `out[0xb]=channels`, `out[0xc]=sample rate`, `out[0xd]=bytes per frame` |
| Raw-PCM seek | `FUN_08279854(self, ms)` | Byte position = header + ms × bitrate / 8000; returns 3 past the end |
| Raw-PCM read | `FUN_082795a4(self, buf, size, stream, abort*)` | Same buffer layout as WAV's read (next section) |

### What this means

- **C2 is the pick.** Hook the two factory `BL`s. For a path ending in `.flac`,
  construct our own object whose vtable mimics the WAV demuxer: open →
  `flacx_open`, info → codec 2 with the STREAMINFO rate and 16 bits, seek →
  `flacx_seek`, read → `flacx_read` into the caller's buffer plus the packet
  table and trailer. Otherwise call `FUN_08200064` unchanged. Two raw sites, no file-layer
  hooks, no virtual WAV header.
- C1 stays the fallback: steer `.flac` to type 4 and serve decoded PCM through
  the file class. It needs more sites (the file class's read/seek/size).
- The WAV path is type 3 (`FUN_0828c33c`), not the RIFF chunk walker below.

## Ruled out

- The RIFF walker chain (`FUN_0812c7a0` ← `081fd4f4` ← … ← `FUN_081f1c38`) is
  **not** the player. `FUN_081f1c38` is an event handler (event type 0x16,
  codes 0x202–0x207) for a clip engine: `FUN_081fd26c` builds mixer voices with
  gain 0x7fff, fades of 1000/500 ms and a linked voice list, and resources come
  by index from a table (`FUN_08141c04`). Probably spoken menus or UI sounds.

## The demuxer interface (spec for the C2 object)

Model the FLAC object on the **WAV demuxer** (type 3), not the raw-PCM one: it
reports codec id 2, carries bits per sample, and accepts any rate from 8000 to
48000 Hz (`0828be90`: format tag 1, bits ≤ 16, `rate - 8000 < 0x9c41`). Raw PCM
(codec 6) has no bit-depth field and is fixed at 44.1 kHz.

Vtables: WAV `089af230`, AIFF `08987cb8`, raw PCM `089ae3d4`, MP3 `089ae388`,
MP4 `08994a58`. Unused slots point at shared defaults (`082661a0` returns 0; the
others return 3).

| Slot | WAV method | Contract |
|---|---|---|
| +0 | `0828c3c0` | destructor |
| +4 | `0828c3a8` | deleting destructor. Callers destroy the object through it, so ours must free with our own allocator |
| +8 | `0828c214` open(self, path) | 0 = ok, 3 = fail. WAV opens the path with the file class `081eb37c(obj, path, 0x400, 1)` and parses the header |
| +0xc | 0 | |
| +0x10 | `0828bdb8` seek(self, ms) | 0 / 3. Called with the resume position on open, and on user seeks |
| +0x14 | `0828bc00` read(self, buf, size, stream, abort_flag*) | See below |
| +0x18 | `0828bbac` info(self, out) | `out[0]=1` (stream count), `out[1]`=duration ms; stream 0: byte `out+8`=0, byte `out+9`=**2** (codec), `out[3]`=bit rate, `out[4]`=bits per sample, `out[0xb]`=channels, `out[0xc]`=sample rate, `out[0xd]`=frames per packet (`self+0xc`, 0x400; packet bytes are a separate field at `+0x434`), byte `out+0x38`=0 |
| +0x1c | `082661a0` | returns 0; called after open with an options block |
| +0x20 | `082661c8` | returns 3 |
| +0x24 | `0828c2a4` close | Closes and deletes the file object; WAV calls it on its own errors |
| +0x28…+0x3c | defaults | +0x28/+0x30/+0x34 belong to a gapless or alternate path the track source takes only in a special mode (`+0x6a9` set); the defaults return 3 there |

**read(buf, size, stream, abort, 0)**, as called from `FUN_081fc550`
(WAV: `0828bc00`, pieces in `0828ba94`, ms from bytes in `0828c2e8`):
- A nonzero `stream` closes the demuxer and returns 3. The abort byte is also
  checked before the first piece: set, the read returns 2 with 0 packets.
- The trailer's start ms is the position before the read; its length and the
  count are updated after every piece, so an aborted read still describes the
  packets it did write. Each entry's ms is its packet's start.
- Packets fill `buf` from the front. A packet is 1024 frames × block align
  (WAV's ctor sets frames per packet to 0x400), and the last one may be short.
  The read is done in 64 KB pieces, and the abort byte is checked between them.
- A packet table grows downward from `end - 0x1c`, where `end = buf + (size & ~3)`.
  It holds 12-byte entries `{pointer, length, timestamp ms}`, as many as fit:
  `(size - 0x10) / (packet + 12)`.
- Trailer: `end-4` = 0, `end-8` = packet count, `end-12` = start ms,
  `end-16` = the **length** handed out, in ms (0 before the first piece): WAV
  converts the bytes read in this call (`0828c2e8(self, done)`), raw PCM
  writes end ms − start ms. Not an absolute time: 0.2.1 wrote one, which made
  the player think every later time was buffered, so user seeks did nothing.
- A buffer too small for one packet gets 0 packets and result 0 (WAV); it does
  not close the demuxer.
- Returns 0 when more data follows; **1** at end of track (a count of 0 with 1
  means nothing left); **2** if aborted (the caller maps it to 5); 3 on error
  (4 is also treated as 3).
- Time conversions go through doubles (`083e…` soft-float); ours can use 64-bit
  integers.

**Calling context.** The track source wraps the read (and open/seek) in
`FUN_0821e8f4` / `FUN_0821e9a0` with the tag `'chav'`. These post a
begin/end message to a resource manager, held for 50 or 250 ms afterwards: a
"storage/CPU busy" hold, **not a deadline**. Reads fill large buffers ahead of
playback, so FLAC decoding inside read is plausible. Measure it with the
self-test on the device (decoding speed must be comfortably above 1× realtime).

**Hooks.** The factory ignores `r0`: `08200064(_, path, &obj)` returns 0 and
stores the object, or 1. Two `call` raw sites, at `081d9074` (stock
`eb009bfa`) and `081fc160` (stock `eb000fbf`), each go to a wrapper: if the
path ends in `.flac`, store our object and return 0; otherwise branch to
`08200064`. The track sources use the demuxer only through its vtable; no
direct field access was found in either class.

## Open questions, in order

1. Device: run the `flac.rvx` self-test to measure the decode speed on the
   ARM926 at the player's clock.
2. Mono: does codec 2 take 1 channel? WAV doesn't restrict channels. `flacsrc`
   already outputs stereo, so report 2 and skip the question.
3. `FUN_081d9048`'s class also calls `FUN_081d9120`, which opens the path itself
   and sizes its buffer count from the **file** size (`size >> 19`). For FLAC
   that undercounts relative to PCM; check it doesn't starve playback.
4. Metadata: the library/database side (title, duration, and whether a `.flac`
   synced by a third-party tool appears in Music at all) is phase 3 and still
   untouched.

## Upstream issues found

- `ghidra/scripts/ImportAnalysis.java` fails on struct fields exported with
  `noFieldName: true` and no `field_name`. Patched locally to pass a null name.
- After that, the restore stops with "Function annotations differ:
  FairPlay_EnsureStorageRegistryInitialized" (an 8-byte parameter in `r3`), so
  the saved annotations don't import into Ghidra 12.1.4 as exported. Worked
  around with `--fresh`; the annotations stay available through `re/xref.py`.
- With that patched, the restore stops on "Function comment differs" for
  functions whose comment comes back merged with a plate comment; relaxed to a
  warning locally.
- Then "Disassembled ranges differ from saved analysis". Worked around with a
  fresh analysis plus `re/ghidra/ApplyNames.java` (838 names, 155 comments).
- Ghidra's official release ships no `mac_arm_64` decompiler; on Apple silicon
  it needs `gradle buildNatives` first.

## File reads corrupt data at arbitrary offsets (found on the device, 2026-12-08)

`rv_file_read` → `File_ReadLegacyHandle` (`0804f838`, flags 0) → `FUN_0826eecc`.
That read works in three parts: the unaligned head of the request is copied by
the CPU (`FUN_0802ced8`) from a block buffer; whole blocks in the middle go
**straight into the caller's buffer** through the device's vtable +0x1c (disk
DMA); the tail is copied again. With reads at arbitrary offsets into an
arbitrary buffer, the decoder's input is intermittently corrupted: Space Lion
(43 MB) decoded wrong in 2 of 3 runs, while the same code decodes it correctly in
an ARM926 emulator (`flac-ext/emu/run.py`). A self-test pass with a 32-byte-aligned
buffer but still arbitrary file offsets was worse (229 frames failed CRC-16).
Most likely the CPU-written head shares a cache line with the DMA target and is
lost when the DMA path invalidates that line.

Rules for anything that reads audio from disk (the self-test and the C2 demuxer):

- Read whole aligned blocks (64 KB at multiples of 64 KB) into a
  cache-line-aligned buffer the CPU only reads, then copy out.
- Verify each FLAC frame's CRC-16 (the decoder only checks the header CRC-8);
  `flacsrc` now counts mismatches.
- Apple's own demuxers read through the buffered file class `081eb37c`, which
  presumably follows the same rule; the C2 demuxer can use that class too.
