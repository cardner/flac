#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""The half-band decimation filters of src/halfband.c.

Kaiser-windowed sincs: every even tap but the centre is zero, so a filter
of 4k + 3 taps costs k + 1 multiplies per output and channel. Coefficients
are in Q24.

- `hb_taps`, 127 taps (32 pairs): the last stage, down to 44.1 or 48 kHz. Its
  transition band is narrow: 20 kHz must pass, and what lies above
  fs_out - 20 kHz would fold back into 0-20 kHz. Measured at 88.2 kHz in,
  the narrowest case.
- `hb_taps_early`, 27 taps (7 pairs): earlier stages of a cascade (176.4 kHz
  and up). Only 0-20 kHz of their output matters, so only fs_in / 2 - 20 kHz
  to fs_in / 2 must be rejected. Measured at 176.4 kHz in, the narrowest.

    python3 halfband.py --table      prints the C tables for src/halfband.c
    python3 halfband.py --check      measures the tables in src/halfband.c

The check reads the tables back from the source, so it measures exactly
what the extension uses."""

import math
import re
import sys
from pathlib import Path

FILTERS = {  # name: (taps, beta, input rate it is measured at)
    "hb_taps": (127, 9.0, 88200.0),
    "hb_taps_early": (27, 9.0, 176400.0),
}
Q = 24
SOURCE = Path(__file__).resolve().parent.parent / "src" / "halfband.c"


def i0(x):
    """Modified Bessel function of the first kind, order 0."""
    s, term, k = 1.0, 1.0, 1
    while term > 1e-17 * s:
        term *= (x / (2 * k)) ** 2
        s += term
        k += 1
    return s


def design(taps, beta):
    """The Q24 coefficients at offsets 1, 3, ..., taps // 2, summing with
    the centre (1 << 23) to exactly 1 << 24, so DC passes unchanged."""
    half = taps // 2
    real = []
    for k in range((half + 1) // 2):
        n = 2 * k + 1
        sinc = math.sin(math.pi * n / 2) / (math.pi * n / 2)
        window = i0(beta * math.sqrt(1 - (n / half) ** 2)) / i0(beta)
        real.append(0.5 * sinc * window)
    q = [round(c * (1 << Q)) for c in real]
    # The pairs must sum to 1/2: put the rounding residue on the largest.
    q[0] += (1 << (Q - 1)) // 2 - sum(q)
    return q


def response(q, f):
    """Gain at frequency f (fraction of the input rate)."""
    g = 0.5
    for k, c in enumerate(q):
        g += 2 * c / (1 << Q) * math.cos(2 * math.pi * f * (2 * k + 1))
    return g


def measure(q, fs_in, edge=20000.0):
    """Passband ripple to `edge`, and the rejection from fs_in / 2 - edge to
    fs_in / 2 (what folds into 0-edge; above it is symmetric)."""
    pass_db = max(abs(20 * math.log10(abs(response(q, edge * i / 400 / fs_in)))) for i in range(401))
    stop = [response(q, (fs_in / 2 - edge + edge * i / 400) / fs_in) for i in range(401)]
    stop_db = -20 * math.log10(max(abs(g) for g in stop))
    return pass_db, stop_db


def read_table(name):
    text = SOURCE.read_text()
    body = re.search(name + r"\[\] = \{(.*?)\};", text, re.S).group(1)
    return [int(v) for v in re.findall(r"-?\d+", body)]


def main():
    ok_all = True
    for name, (taps, beta, fs_in) in FILTERS.items():
        if "--table" in sys.argv:
            q = design(taps, beta)
            p, s = measure(q, fs_in)
            print(f"/* {taps} taps: passband ripple {p:.4f} dB to 20 kHz, rejection {s:.1f} dB "
                  f"at {fs_in / 1000:g} kHz in */")
            print(f"static const int32_t {name}[] = {{")
            for i in range(0, len(q), 6):
                print("    " + " ".join(f"{v}," for v in q[i:i + 6]))
            print("};")
            continue
        q = read_table(name)
        ok = len(q) == (taps // 2 + 1) // 2 and sum(q) * 2 + (1 << (Q - 1)) == 1 << Q
        p, s = measure(q, fs_in)
        ok = ok and p < 0.01 and s > 85
        ok_all &= ok
        print(f"{name} {taps} taps dc {'exact' if ok else 'WRONG'} passband {p:.4f} dB "
              f"rejection {s:.1f} dB")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
