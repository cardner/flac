#!/usr/bin/env python3
"""Decode a FLAC file with the iPod build of the decoder (ARM926 code,
Rockbox's arm.S included) inside Unicorn, and compare the output with the C
build (host-test/flac2wav) sample by sample.

    SDK=... python3 emu/run.py FILE.flac [--variant NAME]...

Variants: asm (as on the iPod), c (no assembly), and no-rice, no-lpc32,
no-decorrelate (one routine swapped for C each)."""
import os, struct, subprocess, sys, time
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import UC_ARM_REG_PC, UC_CPU_ARM_926

HERE = Path(__file__).resolve().parent
EXT = HERE.parent
BUILD = HERE / "build"
# CROSS_COMPILE as for make, with its directory if not on PATH; SDK the
# rvx-sdk directory.
PREFIX = os.environ.get("CROSS_COMPILE", "arm-elf-eabi-")
SDK = os.environ.get("SDK") or sys.exit("set SDK to the RepriseOS rvx-sdk directory")
CC = PREFIX + "gcc"
VARIANTS = {
    "asm": [],
    "c": ["-DFLAC_NO_RICE_ASM", "-DFLAC_NO_LPC32_ASM", "-DFLAC_NO_DECORRELATE_ASM", "-DFLAC_NO_LPC_ASM"],
    "no-rice": ["-DFLAC_NO_RICE_ASM"],
    "no-lpc32": ["-DFLAC_NO_LPC32_ASM"],
    "no-decorrelate": ["-DFLAC_NO_DECORRELATE_ASM"],
}
BASE = ["-mcpu=arm926ej-s", "-mthumb-interwork", "-Os", "-std=c11", "-ffreestanding",
        "-fno-builtin", "-fno-common", "-fno-jump-tables", "-w",
        f"-I{EXT}/src", f"-I{EXT}/src/shim", f"-I{EXT}/src/shim/freestanding",
        f"-I{EXT}/third_party/libffmpegFLAC", f"-I{SDK}"]
JOB, HEAP, HEAP_SIZE = 0x00900000, 0x00A00000, 0x00600000
FILE_AT, OUT_AT = 0x10000000, 0x20000000


def build(variant):
    subprocess.run(["sh", str(EXT / "tools/fetch-decoder.sh")], check=True)
    out = BUILD / variant
    out.mkdir(parents=True, exist_ok=True)
    defs = VARIANTS[variant]
    objs = []
    for src, mode in ((EXT / "third_party/libffmpegFLAC/decoder.c", "-marm"),
                      (EXT / "third_party/libffmpegFLAC/arm.S", "-marm"),
                      (EXT / "src/flacsrc.c", "-mthumb"),
                      (HERE / "harness.c", "-mthumb"),
                      (HERE / "start.S", "-marm")):
        o = out / (src.name + ".o")
        subprocess.run([CC, *BASE, *defs, mode, "-c", str(src), "-o", str(o)], check=True)
        objs.append(str(o))
    elf = out / "flac.elf"
    subprocess.run([CC, "-nostdlib", "-T", str(HERE / "link.ld"), *objs, "-lgcc", "-o", str(elf)],
                   check=True)
    binary = out / "flac.bin"
    subprocess.run([PREFIX + "objcopy", "-O", "binary", str(elf), str(binary)],
                   check=True)
    nm = subprocess.run([PREFIX + "nm", str(elf)], capture_output=True,
                        text=True, check=True).stdout
    syms = {l.split()[2]: int(l.split()[0], 16) for l in nm.splitlines() if len(l.split()) == 3}
    return binary.read_bytes(), syms


def emulate(variant, flac):
    image, syms = build(variant)
    data = flac.read_bytes()
    cap = 64 << 20  # frames of output room
    mu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    mu.ctl_set_cpu_model(UC_CPU_ARM_926)  # ARMv5TE, as on the iPod
    mu.mem_map(0, 0x01000000)
    mu.mem_map(FILE_AT, (len(data) + 0xFFFF) & ~0xFFFF)
    mu.mem_map(OUT_AT, cap * 4)
    mu.mem_write(0x10000, image)
    mu.mem_write(FILE_AT, data)
    mu.mem_write(JOB, struct.pack("<9I", FILE_AT, len(data), OUT_AT, cap, HEAP, HEAP_SIZE, 0, 0, 0))
    t = time.time()
    mu.emu_start(syms["_start"], syms["emu_done"])
    frames, status, total = struct.unpack("<IiI", mu.mem_read(JOB + 24, 12))
    pcm = bytes(mu.mem_read(OUT_AT, frames * 4))
    return frames, status, total, pcm, time.time() - t


def fnv(b):
    h = 2166136261
    for x in b:
        h = ((h ^ x) * 16777619) & 0xFFFFFFFF
    return h


def reference(flac):
    wav = BUILD / (flac.stem + ".ref.wav")
    BUILD.mkdir(exist_ok=True)
    subprocess.run([str(EXT / "host-test/build/flac2wav"), str(flac), str(wav)], check=True)
    raw = wav.read_bytes()
    at = raw.index(b"data") + 8
    return raw[at:at + struct.unpack_from("<I", raw, at - 4)[0]]


def main():
    args = sys.argv[1:]
    variants = []
    while "--variant" in args:
        i = args.index("--variant")
        variants.append(args[i + 1])
        del args[i:i + 2]
    variants = variants or ["asm"]
    flac = Path(args[0])
    ref = reference(flac)
    print(f"{flac.name}: C build {len(ref)//4} frames, hash {fnv(ref):08x}")
    for v in variants:
        frames, status, total, pcm, secs = emulate(v, flac)
        line = f"  {v:15} {frames} frames, status {status}, {secs:.1f} s"
        if pcm == ref:
            print(line + ", identical")
            continue
        n = min(len(pcm), len(ref)) // 4
        first = next((i for i in range(n) if pcm[i*4:i*4+4] != ref[i*4:i*4+4]), n)
        diffs = sum(pcm[i*4:i*4+4] != ref[i*4:i*4+4] for i in range(n))
        print(line + f", hash {fnv(pcm):08x}, DIFFERS: first at frame {first}"
              f" ({first/44100:.3f} s), {diffs} frames differ")
        if first < n:
            a = struct.unpack("<2h", pcm[first*4:first*4+4])
            b = struct.unpack("<2h", ref[first*4:first*4+4])
            print(f"    emulated {a}  C {b}")


if __name__ == "__main__":
    main()
