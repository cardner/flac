#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Builds a FLAC test corpus with sox and flac, decodes it with flac2wav, and
checks the result against the reference decoder.

Up to 16 bits the output must match `flac -d` exactly (scaled to 16 bits,
mono copied to both channels). Deeper files must be within 2 LSB at 16 bits
(the TPDF dither is +-1 LSB plus rounding). Seeks must land on the right
sample. Damaged files must not crash or leak and must play up to the damage.

    python3 run.py [--keep]     corpus and outputs go to build/corpus
"""

import os
import random
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
BUILD = HERE / "build"
CORPUS = BUILD / "corpus"
FLAC2WAV = BUILD / "flac2wav"
SECONDS = 20


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, capture_output=True, **kw)


def read_wav(path):
    """(channels, bits, rate, samples as a flat list of ints)."""
    data = Path(path).read_bytes()
    assert data[:4] == b"RIFF" and data[8:12] == b"WAVE", path
    pos, fmt, pcm = 12, None, None
    while pos + 8 <= len(data):
        cid, size = data[pos:pos + 4], struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt = struct.unpack_from("<HHIIHH", body)
            if fmt[0] == 0xFFFE:  # WAVE_FORMAT_EXTENSIBLE: valid bits follow
                fmt = fmt[:5] + (fmt[5],)
        elif cid == b"data":
            pcm = body
        pos += 8 + size + (size & 1)
    channels, rate, bits = fmt[1], fmt[2], fmt[5]
    width = (bits + 7) // 8
    if width == 1:
        samples = [b - 128 for b in pcm]
    elif width == 2:
        samples = list(struct.unpack(f"<{len(pcm) // 2}h", pcm))
    elif width == 3:
        samples = [int.from_bytes(pcm[i:i + 3], "little", signed=True) for i in range(0, len(pcm), 3)]
    else:
        samples = list(struct.unpack(f"<{len(pcm) // 4}i", pcm))
    return channels, bits, rate, samples


def expected_stereo16(ref, downmix_ok=False):
    """The reference decode as 16-bit stereo, and whether it must be exact."""
    channels, bits, _, s = ref
    container = ((bits + 7) // 8) * 8
    if channels == 1:
        frames = [(v, v) for v in s]
    elif channels == 2:
        frames = list(zip(s[0::2], s[1::2]))
    else:
        return None, False
    if container <= 16:
        k = 16 - container
        return [(l << k, r << k) for l, r in frames], True
    k = container - 16
    return [(l >> k, r >> k) for l, r in frames], False


def ours(flac, wav, *extra):
    r = subprocess.run([str(FLAC2WAV), str(flac), str(wav), *map(str, extra)], capture_output=True, text=True)
    return r.returncode, r.stderr.strip()


def stereo_frames(wav):
    _, _, _, s = read_wav(wav)
    return list(zip(s[0::2], s[1::2]))


def compare(got, want, exact):
    if len(got) != len(want):
        return f"{len(got)} frames, expected {len(want)}"
    worst = 0
    for i, (g, w) in enumerate(zip(got, want)):
        d = max(abs(g[0] - w[0]), abs(g[1] - w[1]))
        if exact and d:
            return f"frame {i}: {g} != {w}"
        worst = max(worst, d)
    if worst > 2:
        return f"max error {worst} LSB"
    return None


def make_source(name, rate, channels, bits):
    """A mix of tones, a sweep and noise, so the encoder uses LPC, fixed and
    verbatim subframes and every stereo mode. (sox synthesises at the rate
    given before -n, 48 kHz if none, and resamples after: give it both.)"""
    path = CORPUS / f"{name}.wav"
    # WAV holds 8-bit samples unsigned; sox writes 32 bits if asked for signed.
    encoding = "unsigned-integer" if bits == 8 else "signed-integer"
    run("sox", "-r", rate, "-n", "-r", rate, "-c", channels, "-b", bits, "-e", encoding, path,
        "synth", SECONDS, "sine", "220", "sine", "330:3000", "pinknoise", "brownnoise",
        "remix", "-", *(["remix", "1", "1"] if channels == 2 else []),
        "gain", "-n", "-1", "fade", "0.5", SECONDS, "0.5", "pad", "0", "0.25")
    if channels > 2:
        run("sox", "-r", rate, "-n", "-r", rate, "-c", channels, "-b", bits, "-e", "signed-integer", path,
            "synth", SECONDS, "sine", "220", "sine", "330", "pinknoise", "sine", "440",
            "brownnoise", "sine", "550", "gain", "-n", "-3")
    return path


def encode(src, out, *opts):
    run("flac", "-s", "-f", *opts, "-o", out, src)
    return out


def corpus():
    c = {}
    s16 = make_source("s16_44k_st", 44100, 2, 16)
    c["16-bit 44.1k stereo -5"] = (encode(s16, CORPUS / "a.flac"), {})
    c["16-bit 44.1k stereo -8"] = (encode(s16, CORPUS / "b.flac", "-8"), {})
    c["16-bit 44.1k stereo -0 (fixed)"] = (encode(s16, CORPUS / "c.flac", "-0"), {})
    c["16-bit block 1152"] = (encode(s16, CORPUS / "d.flac", "-b", "1152"), {})
    c["16-bit block 8192"] = (encode(s16, CORPUS / "e.flac", "-b", "8192", "--lax"), {})
    c["16-bit block 16384"] = (encode(s16, CORPUS / "e2.flac", "-b", "16384", "--lax"), {})
    c["16-bit no seektable"] = (encode(s16, CORPUS / "f.flac", "--no-seektable"), {})
    c["16-bit padding 256k"] = (encode(s16, CORPUS / "g.flac", "--padding=262144"), {})
    id3 = CORPUS / "h.flac"
    tag = b"ID3\x04\x00\x00" + bytes([0, 0, 0x40, 0]) + bytes(8192)  # 8192-byte tag
    id3.write_bytes(tag + (CORPUS / "a.flac").read_bytes())
    c["16-bit with ID3v2 tag"] = (id3, {})
    c["16-bit 48k stereo"] = (encode(make_source("s16_48k_st", 48000, 2, 16), CORPUS / "i.flac"), {})
    c["16-bit 44.1k mono"] = (encode(make_source("s16_44k_mo", 44100, 1, 16), CORPUS / "j.flac"), {})
    c["8-bit 22.05k stereo"] = (encode(make_source("s8_22k_st", 22050, 2, 8), CORPUS / "k.flac"), {})
    c["24-bit 44.1k stereo"] = (encode(make_source("s24_44k_st", 44100, 2, 24), CORPUS / "l.flac"), {})
    c["24-bit 96k stereo"] = (encode(make_source("s24_96k_st", 96000, 2, 24), CORPUS / "m.flac"), {})
    c["32-bit 48k stereo"] = (encode(make_source("s32_48k_st", 48000, 2, 32), CORPUS / "n.flac"), {"optional": True})
    c["5.1 16-bit 48k"] = (encode(make_source("s16_48k_51", 48000, 6, 16), CORPUS / "o.flac"), {"downmix": True})
    whole = (CORPUS / "a.flac").read_bytes()
    trunc = CORPUS / "t.flac"
    trunc.write_bytes(whole[:len(whole) // 2])
    c["truncated at half"] = (trunc, {"damaged": True})
    bad = bytearray(whole)
    for off in range(len(bad) // 3, len(bad) // 3 + 4000, 97):
        bad[off] ^= 0x5A
    corrupt = CORPUS / "u.flac"
    corrupt.write_bytes(bytes(bad))
    c["corrupt frames at a third"] = (corrupt, {"damaged": True})
    return c


DEMUXTEST = BUILD / "demuxtest"
DECIMREF = BUILD / "decimref"


def fnv(data, h=2166136261):
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def demuxer_tests(rng):
    """The player-facing object: the same PCM as flac2wav through every
    buffer size, with aborts, after seeks, and graceful ends on damage."""
    failures = 0

    def demux(flac, *args):
        r = subprocess.run([str(DEMUXTEST), *map(str, args), str(flac)], capture_output=True,
                           text=True)
        return r.returncode, r.stdout.strip(), r.stderr.strip()

    def report(ok, what, detail):
        print(("ok    " if ok else "FAIL  ") + what + ("" if ok else f": {detail}"))
        return not ok

    for stem in "abcdefghijkl":
        flac = CORPUS / f"{stem}.flac"
        want = subprocess.run([str(FLAC2WAV), "--hash", str(flac)], capture_output=True,
                              text=True).stdout.strip()
        problems = []
        for args in (["--buffer", 131072], ["--buffer", 4096 * 2 + 64], ["--buffer", 100003],
                     ["--buffer", 1 << 20], ["--abort-every", 3]):
            rc, out, err = demux(flac, *args)
            if rc or out.split()[0] != want:
                problems.append(f"{args}: exit {rc} {out} {err[-200:]}")
        failures += report(not problems, f"demuxer {stem}.flac: hash, packets, times", problems)

    # Seeks: the packets from the seek point on match the full decode.
    # 16 bits and less: deeper files are dithered, which a seek reseeds.
    for stem in "adfk":
        flac = CORPUS / f"{stem}.flac"
        wav = CORPUS / f"{stem}.demux.wav"
        run(FLAC2WAV, flac, wav)
        pcm = wav.read_bytes()[44:]
        rate = int(demux(flac, "--info")[1].split()[13])
        problems = []
        for ms in [0, 1, 999, rng.randrange(1, SECONDS * 1000)]:
            start = ms * rate // 1000
            # Right after open, and mid-play as the player seeks: after some
            # reads (forward or back), and after reading to the end.
            for pre in [0, 1, 4, 1000]:
                rc, out, err = demux(flac, "--pre-reads", pre, "--seek", ms)
                if rc or out.split()[0] != f"{fnv(pcm[start * 4:]):08x}":
                    problems.append(f"seek {ms} ms after {pre} reads: exit {rc} {out} {err[-200:]}")
        failures += report(not problems, f"demuxer {stem}.flac: seeks", problems)

    # The info slot, as the WAV demuxer fills it.
    rc, out, _ = demux(CORPUS / "j.flac", "--info")
    f = out.split()
    ok = rc == 0 and f[5] == "2" and f[9] == "16" and f[11] == "2" and f[13] == "44100" and f[15] == "1024"
    failures += report(ok, "demuxer info: codec 2, 16-bit stereo for a mono file", out)

    # A rate that halving cannot bring to 48 kHz is refused at open (odd
    # rates cannot be halved exactly); not FLAC is refused.
    odd = CORPUS / "v.flac"
    run("sox", "-r", 50001, "-n", "-r", 50001, "-c", 2, "-b", 16, CORPUS / "v.wav", "synth", 1, "sine", 440)
    encode(CORPUS / "v.wav", odd, "--lax")
    rc, out, _ = demux(odd)
    failures += report(rc == 1 and "error 3" in out, "demuxer refuses 50001 Hz", out)
    rc, out, _ = demux(CORPUS / "junk.flac")
    failures += report(rc == 1 and "error 2" in out, "demuxer refuses not-FLAC", out)

    # Damage and failed reads end the track early, cleanly.
    size = (CORPUS / "a.flac").stat().st_size
    for label, args, flac in (("a failed read mid-file", ["--fail-at", size // 2], "a"),
                              ("a truncated file", [], "t"), ("corrupt frames", ["--gaps"], "u")):
        rc, out, err = demux(CORPUS / f"{flac}.flac", *args)
        fields = out.split()
        ok = (len(fields) > 10 and fields[12] == "1" and "failed check" not in err
              and int(fields[2]) > 0)
        failures += report(ok, f"demuxer ends {label} cleanly", f"exit {rc} {out} {err[-300:]}")
    return failures


def hires_tests(rng):
    """Above 48 kHz: the decimated output must equal decimref's (a whole-
    signal reference) through flac2wav and the demuxer, at every buffer size
    and after seeks, and the filter must pass the audio band and reject what
    would fold into it."""
    failures = 0

    def report(ok, what, detail):
        print(("ok    " if ok else "FAIL  ") + what + ("" if ok else f": {detail}"))
        return not ok

    def tool(*args):
        r = subprocess.run([str(a) for a in args], capture_output=True, text=True)
        return r.returncode, r.stdout.strip(), r.stderr.strip()

    def source(name, rate, channels, bits, seconds):
        path = CORPUS / f"{name}.wav"
        run("sox", "-r", rate, "-n", "-r", rate, "-c", channels, "-b", bits, "-e", "signed-integer", path,
            "synth", seconds, "sine", "220", "sine", "330:30000", "pinknoise", "whitenoise",
            "remix", "-", *(["remix", "1", "1"] if channels == 2 else []),
            "gain", "-n", "-1", "fade", "0.2", seconds, "0.2")
        return path

    cases = [("m", None, 1, 2), ("p", (88200, 2, 16, 6), 1, 2), ("q", (176400, 2, 24, 4), 2, 2),
             ("r", (192000, 1, 16, 4), 2, 1), ("s", (384000, 2, 24, 2), 3, 2)]
    for stem, make, stages, channels in cases:
        flac = CORPUS / f"{stem}.flac"
        if make:
            rate, ch, bits, seconds = make
            try:
                encode(source(f"{stem}_src", rate, ch, bits, seconds), flac, "--lax")
            except subprocess.CalledProcessError:
                print(f"SKIP  decimation {stem}.flac: flac refused {rate} Hz")
                continue
        wav, raw = CORPUS / f"{stem}.hires.wav", CORPUS / f"{stem}.hires.raw"
        run("flac", "-s", "-f", "-d", "-o", wav, flac)
        run("sox", wav, "-t", "raw", "-e", "signed", "-b", 32, raw)
        _, ref, _ = tool(DECIMREF, stages, channels, 0, raw)
        want, frames = ref.split()
        _, info, _ = tool(FLAC2WAV, "--max-rate", 48000, "--info", flac)
        f = info.split()
        in_rate = int(f[0])
        out_rate = int(f[5])
        label = f"decimation {in_rate // 100 / 10:g} kHz {f[2]}-bit {f[1]}ch to {out_rate}"
        problems = []
        if out_rate != in_rate >> stages or f[6] != frames:
            problems.append(f"info {info}, reference has {frames} frames")
        rc, h, err = tool(FLAC2WAV, "--max-rate", 48000, "--no-dither", "--hash", flac)
        if rc or h != want:
            problems.append(f"flac2wav {h} != {want} {err[-200:]}")
        for size in (131072, 8256, 100003):
            rc, out, err = tool(DEMUXTEST, "--no-dither", "--buffer", size, flac)
            if rc or out.split()[0] != want or out.split()[2] != frames:
                problems.append(f"demuxtest --buffer {size}: {out} {err[-200:]}")
        for ms in [0, 1, 999, rng.randrange(1, 1500)]:
            start = ms * out_rate // 1000
            _, ref_from, _ = tool(DECIMREF, stages, channels, start, raw)
            for pre in (0, 4, 1000):
                rc, out, err = tool(DEMUXTEST, "--no-dither", "--pre-reads", pre, "--seek", ms, flac)
                if rc or out.split()[0] != ref_from.split()[0]:
                    problems.append(f"seek {ms} ms after {pre} reads: {out} {err[-200:]}")
        rc, out, err = tool(DEMUXTEST, flac)  # dithered, as on the device
        if rc or out.split()[2] != frames:
            problems.append(f"dithered: exit {rc} {out} {err[-200:]}")
        failures += report(not problems, label, "; ".join(problems[:4]))

    # The filter itself: the table in the source, measured.
    rc, out, _ = tool(sys.executable, "-I", HERE / "halfband.py", "--check")
    failures += report(rc == 0, "half-band filters: " + out.replace("\n", "; "), out)

    # And through the whole path: a tone in the audio band passes at its
    # level; one above it, which would fold to 18 or 19.1 kHz, is gone.
    for rate, freq, passes in ((96000, 1000, True), (96000, 30000, False),
                               (88200, 19000, True), (88200, 25000, False)):
        src, flac = CORPUS / "tone.wav", CORPUS / "tone.flac"
        run("sox", "-r", rate, "-n", "-r", rate, "-c", 2, "-b", 24, src, "synth", 2, "sine", freq, "gain", -6)
        encode(src, flac, "--lax")
        out = CORPUS / "tone.out.wav"
        run(FLAC2WAV, "--max-rate", 48000, "--no-dither", flac, out)
        frames = stereo_frames(out)[2000:-2000]
        rms = (sum(l * l for l, _ in frames) / len(frames)) ** 0.5
        level = 32768 * 10 ** (-6 / 20) / 2 ** 0.5
        if passes:
            db = 20 * __import__("math").log10(rms / level)
            failures += report(abs(db) < 0.02, f"{freq} Hz at {rate} Hz passes ({db:+.3f} dB)", rms)
        else:
            failures += report(rms < 2, f"{freq} Hz at {rate} Hz is rejected ({rms:.2f} LSB rms)", rms)
    return failures


def main():
    keep = "--keep" in sys.argv
    for tool in ("sox", "flac"):
        if not shutil.which(tool):
            sys.exit(f"{tool} is not installed")
    run("make", "-C", HERE, "all")
    shutil.rmtree(CORPUS, ignore_errors=True)
    CORPUS.mkdir(parents=True)
    rng = random.Random(8702)
    failures = 0

    for name, (flac, opt) in corpus().items():
        out = CORPUS / (flac.stem + ".ours.wav")
        # The corpus file must have the depth the case is named for.
        depth = name.split("-bit")[0].split()[-1]
        if depth.isdigit():
            info = subprocess.run([str(FLAC2WAV), "--info", str(flac)], capture_output=True, text=True).stdout.split()
            if not info or info[2] != depth:
                print(f"FAIL  {name}: corpus file is {info[2] if info else '?'}-bit")
                failures += 1
                continue
        rc, err = ours(flac, out)
        problem = None
        if opt.get("damaged"):
            if rc not in (0, 1) or "leaked" in err or "ERROR" in err.upper() and "AddressSanitizer" in err:
                problem = f"exit {rc}: {err[-300:]}"
            elif rc == 0:
                got = len(stereo_frames(out))
                problem = None if got > 0 else "no audio before the damage"
                name += f" ({got} frames played)"
            else:
                name += f" (stopped: {err})"
        else:
            ref_path = CORPUS / (flac.stem + ".ref.wav")
            try:
                run("flac", "-s", "-d", "-f", "-o", ref_path, flac)
            except subprocess.CalledProcessError as e:
                if opt.get("optional"):
                    print(f"SKIP  {name}: reference decoder refused it")
                    continue
                raise
            if rc:
                problem = f"exit {rc}: {err[-300:]}"
            elif opt.get("downmix"):
                got = stereo_frames(out)
                n = len(read_wav(ref_path)[3]) // read_wav(ref_path)[0]
                problem = None if len(got) == n else f"{len(got)} frames, expected {n}"
            else:
                ref = read_wav(ref_path)
                want, exact = expected_stereo16(ref)
                got = stereo_frames(out)
                problem = compare(got, want, exact)
                if not problem:
                    name += " (bit-exact)" if exact else " (within dither)"
                # Seeks: land on the sample and match the reference from there.
                for _ in range(12 if not problem else 0):
                    start = rng.randrange(0, len(want))
                    count = rng.choice([1, 100, 4096, 20000])
                    seg = CORPUS / (flac.stem + ".seek.wav")
                    src, serr = ours(flac, seg, start, count)
                    if src:
                        problem = f"seek to {start}: exit {src}: {serr}"
                        break
                    p = compare(stereo_frames(seg), want[start:start + count], exact)
                    if p:
                        problem = f"seek to {start}+{count}: {p}"
                        break
                # A seek to the end lands on the last sample.
                if not problem:
                    seg = CORPUS / (flac.stem + ".seek.wav")
                    src, serr = ours(flac, seg, len(want) + 1000, 10)
                    if src or len(stereo_frames(seg)) != 1:
                        problem = f"seek past the end: exit {src} {serr}"
        print(("FAIL  " if problem else "ok    ") + name + (f": {problem}" if problem else ""))
        failures += bool(problem)

    # Device I/O: short reads must not change the output; a failed read must
    # surface as an error (-1), never as a silent early end.
    base = CORPUS / "a.flac"
    if base.exists():
        def hashed(env):
            r = subprocess.run([str(FLAC2WAV), "--hash", str(base)], capture_output=True,
                               text=True, env={**os.environ, **env})
            return r.returncode, r.stdout.strip(), r.stderr.strip()
        _, want_hash, _ = hashed({})
        for n in (1, 7, 512, 4093):
            rc, h, err = hashed({"FLACX_MAX_READ": str(n)})
            ok = rc == 0 and h == want_hash
            print(("ok    " if ok else "FAIL  ") + f"reads capped at {n} bytes" + ("" if ok else f": exit {rc} {h} {err}"))
            failures += not ok
        rc, h, err = hashed({"FLACX_BLOCK": "1"})
        ok = rc == 0 and h == want_hash
        print(("ok    " if ok else "FAIL  ") + "the device's block reader" + ("" if ok else f": exit {rc} {h} {err}"))
        failures += not ok
        size = base.stat().st_size
        for at in (size // 2, size - 4000, size - 10):
            rc, h, err = hashed({"FLACX_FAIL_AT": str(at)})
            ok = rc == 1 and "flacx_read: -1" in err
            print(("ok    " if ok else "FAIL  ") + f"a failed read at byte {at} of {size} is reported" + ("" if ok else f": exit {rc} {h} {err}"))
            failures += not ok

    junk = CORPUS / "junk.flac"
    junk.write_bytes(b"RIFF" + bytes(5000))
    failures += demuxer_tests(rng)
    failures += hires_tests(rng)

    # Not FLAC at all.
    rc, err = ours(junk, CORPUS / "junk.wav")
    ok = rc == 1 and "flacx_open: -2" in err
    print(("ok    " if ok else "FAIL  ") + f"not FLAC is refused ({err})")
    failures += not ok

    if not keep:
        for p in [*CORPUS.glob("*.wav"), *CORPUS.glob("*.raw")]:
            p.unlink()
    print(f"\n{failures} failure(s)")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
