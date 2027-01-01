#!/usr/bin/env python3
"""c5_pll.py: the step the C5's PLL rounds its LO down to, measured with the C5's own spur (5760.000 or 2320.000 MHz, exact in
its own frame, so no generator and no good reference is needed; 50R or nothing on the input, canceller off: NOTCH 0).

    tools/c5_pll.py rec build/pll/a                       (6 cm: 16 LOs, 3 s each; the recordings stay as build/pll/a_<LO kHz>.*)
    tools/c5_pll.py rec build/pll/b --spur 2320e6         (13 cm)
    tools/c5_pll.py ana build/pll/a_*.json                (again from recordings, also the page's Record)

The spur's place in a recording gives the true LO = spur - (its offset from the centre) - 125 kHz, whatever the sidecar's lo_hz
says. For every step n / 32768 MHz the LO asked for (whole kHz) is rounded down and compared: the right step fits all LOs to well
below 1 Hz. Recordings with the spur under --min-db (the canceller was on) are left out.
"""
import argparse
import glob
import json
import math
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from iqs_record import Esp, log, record  # noqa: E402
from nbports import C5_PORT, tty_release  # noqa: E402

UNIT = 1e6 / 32768
IF = 125e3                              # the centre above the LO (mode 2)
SPURS = (2320e6, 5760e6)


def measure(base, min_db):
    """(LO asked for in kHz, the true LO in Hz, spur over the median in dB) or None."""
    meta = json.load(open(base + ".json"))
    fs, centre = meta["fs"], meta["lo_hz"]
    spur = min(SPURS, key=lambda s: abs(s - centre))
    if meta.get("board") != "c5" or abs(spur - centre) > 0.47 * fs:
        return None
    x = np.fromfile(base + ".cf32", np.complex64, count=1 << 20)
    if len(x) < fs:
        return None
    n = 1 << 20
    p = np.abs(np.fft.fft(x * np.hanning(len(x)), n)) ** 2
    f = np.fft.fftfreq(n, 1 / fs)
    near = np.flatnonzero(np.abs(f - (spur - centre)) < 700)
    i = near[p[near].argmax()]
    db = 10 * math.log10(p[i] / np.median(p))
    asked = meta.get("lo_requested_khz") or math.ceil((centre - IF) / 1e3 - 1e-6)
    return (asked, spur - f[i] - IF, db) if db >= min_db else None


def analyse(bases, min_db):
    rows = []
    for b in bases:
        r = measure(b, min_db)
        if r is None:
            log(f"{b}: left out (not a C5 recording with its spur in the band, or the canceller on)")
        else:
            rows.append(r)
    for band in SPURS:
        rs = sorted(r for r in rows if abs(r[1] - band) < 1e6)
        if not rs:
            continue
        asked = np.array([r[0] for r in rs]) * 1e3
        true = np.array([r[1] for r in rs])
        err = []
        for n in range(1, 65):
            s = n * UNIT
            err.append((np.abs(true - np.floor(asked / s + 1e-9) * s).max(), n))
        err.sort()
        n = err[0][1]
        print(f"\nspur {band / 1e6:.0f} MHz, {len(rs)} recordings, {len(set(asked))} LOs")
        print("LO asked kHz   true - asked Hz   true - rounded Hz   spur dB")
        for (a, t, db), a_hz in zip(rs, asked):
            print(f"{a:12d}   {t - a_hz:+15.2f}   {t - np.floor(a_hz / (n * UNIT) + 1e-9) * n * UNIT:+17.2f}   {db:7.0f}")
        print("best steps: " + ", ".join(f"{m} x 30.518 = {m * UNIT:.2f} Hz (worst {e:.2f} Hz)" for e, m in err[:3]))
        if len(set(asked)) < 4:
            print("fewer than 4 LOs: a step can fit by chance")
    return 0 if rows else 1


def cmd_rec(a):
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    esp, bases = Esp(a.port), []
    try:
        if "C5NB" not in esp.cmd("CAPS"):
            raise SystemExit("not a c5nb board")
        esp.cmd("NOTCH 0")
        for k in range(a.n):
            centre = a.spur + (-22e3 + k * 2.749e3 if a.n <= 17 else -22e3 + k * 44e3 / a.n)    # uneven kHz steps within the band
            x, meta = record(esp, centre, a.seconds, 8, 16, a.gain, "c5")
            base = f"{a.out}_{meta['lo_requested_khz']}"
            x.tofile(base + ".cf32")
            meta.update({"signal_hz": a.spur, "seconds": a.seconds, "samples": len(x), "format": "cf32", "note": "c5_pll, NOTCH 0"})
            with open(base + ".json", "w") as f:
                json.dump(meta, f, indent=1)
            bases.append(base)
    finally:
        try:
            esp.cmd("NOTCH 1")
        finally:
            tty_release(esp.s)
    return analyse(bases, a.min_db)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("rec", help="record the spur at several LOs, then analyse")
    r.add_argument("out", help="output prefix")
    r.add_argument("--spur", type=float, default=5760e6, choices=SPURS)
    r.add_argument("-n", type=int, default=16, help="LOs (default 16)")
    r.add_argument("--seconds", type=float, default=3)
    r.add_argument("--gain", type=int, default=60)
    r.add_argument("--port", default=C5_PORT)
    n = sub.add_parser("ana", help="analyse recordings")
    n.add_argument("files", nargs="+", help="BASE.json or a glob")
    for s in (r, n):
        s.add_argument("--min-db", type=float, default=45.0, help="the spur at least this far over the median (default 45)")
    a = ap.parse_args()
    if a.cmd == "rec":
        return cmd_rec(a)
    return analyse([p[:-5] for g in a.files for p in sorted(glob.glob(g)) if p.endswith(".json")], a.min_db)


if __name__ == "__main__":
    sys.exit(main())
