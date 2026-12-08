#!/usr/bin/env python3
"""ab_compare.py: the ESP32-S3 (ESP-SDR) and the ESP32-C5 (c5nb) receiving the same beacon from one antenna, by turns.

    tools/ab_compare.py build/ab/ok0ea --c5-port $C5_PORT                       (OK0EA 2320.804, 3 rounds of 60 s each)
    tools/ab_compare.py build/ab/ok0ea --c5-port $C5_PORT --c5-gains 40 50 60   (each C5 turn: one recording per gain)
    tools/ab_compare.py build/ab/ok0ea --c5-port $C5_PORT --load                (first: both with a 50 ohm load, the receivers' own noise)
    tools/ab_compare.py build/ab/ok0ea --report                                 (only the table of what is recorded)

There is no splitter for 13 cm: the cable is moved by hand. The script asks for it ("cable to C5, Enter") and records S3, C5, S3,
C5 ... so that the beacon's fading averages out over the rounds; both boards stay powered all the time (warm TCXOs). Each recording
(tools/iqs_record.py, 62.5 kS/s, 16 bit, centre --center) goes through tools/cw_analyze.py: SNR of the keyed beacon in 500 Hz and
the decoded text. The noise is also measured here (median of a Welch spectrum over the band, the tone and +-2 kHz around it
left out): the boards scale their samples differently, so their noise levels are only compared against each one's own 50 ohm load
(--load): antenna noise over load noise says whether the receiver hears the antenna's noise at all.
Writes OUT_<round>_<board>[_g<gain>].cf32/.json/.txt and OUT_summary.json; prints the table.
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from nbports import RX_PORT  # noqa: E402


def ask(text):
    input(f"\n>>> {text}, then Enter ")


def noise_db(base, tone_hz=None, fs_band=0.4):
    """Median of a Welch spectrum (dB per bin) over +-fs_band*fs, the tone +-2 kHz left out."""
    with open(base + ".json") as f:
        meta = json.load(f)
    x = np.fromfile(base + ".cf32", np.complex64)
    fs, n = meta["fs"], 4096
    if len(x) < 4 * n:
        return float("nan")
    w = np.hanning(n)
    segs = len(x) // n
    p = np.zeros(n)
    for k in range(segs):
        p += np.abs(np.fft.fft(x[k * n:(k + 1) * n] * w)) ** 2
    p = np.fft.fftshift(p / segs)
    f = np.fft.fftshift(np.fft.fftfreq(n, 1 / fs))
    ok = np.abs(f) < fs_band * fs
    if tone_hz is not None:
        ok &= np.abs(f + meta["lo_hz"] - tone_hz) > 2e3
    return float(10 * np.log10(np.median(p[ok])))


def analyse(base, args):
    r = subprocess.run([sys.executable, os.path.join(HERE, "cw_analyze.py"), base, "--hump", "300", "--min-peak", str(args.min_peak),
                        "--band", str(args.center - 25e3), str(args.center + 25e3)], capture_output=True, text=True)
    out = r.stdout + r.stderr
    with open(base + ".txt", "w") as f:
        f.write(out)
    snr = re.search(r"SNR (-?[\d.]+) dB", out)
    tone = re.search(r"= ([\d.]+) Hz RF", out)
    text = re.search(r"decoded: (.*)", out)
    tone_hz = float(tone.group(1)) if tone else None
    return {"snr_db": float(snr.group(1)) if snr else None, "tone_hz": tone_hz, "text": text.group(1).strip() if text else "",
            "noise_db": noise_db(base, tone_hz)}


def record(base, port, board, args, gain):
    cmd = [sys.executable, os.path.join(HERE, "iqs_record.py"), base, "--port", port, "--board", board, "--center", str(args.center),
           "--seconds", str(args.seconds), "--bits", "16", "--note", f"ab_compare {board}"]
    if gain is not None:
        cmd += ["--gain", str(gain)]
    print(" ".join(cmd[1:]), flush=True)
    r = subprocess.run(cmd)
    if r.returncode not in (0, 1):                             # 1: gaps or CRC errors (reported, the recording is kept)
        raise RuntimeError(f"recording failed: {' '.join(cmd)}")


def turns(args):
    """(tag, board, port, gain) in the order they are recorded"""
    s3 = ("s3", args.s3_port, args.s3_gain)
    c5 = [("c5", args.c5_port, g) for g in args.c5_gains]
    out = []
    for r in range(1, args.rounds + 1):
        for board, port, gain in [s3] + c5:
            tag = f"{r}_{board}" + (f"_g{gain}" if board == "c5" and len(args.c5_gains) > 1 else "")
            out.append((tag, board, port, gain))
    return out


def report(args):
    rows = []
    for js in sorted(glob.glob(args.out + "_*.json")):
        if js.endswith("_summary.json"):
            continue
        base = js[:-5]
        tag = base[len(args.out) + 1:]
        with open(js) as f:
            meta = json.load(f)
        res = analyse(base, args) if not tag.startswith("load") else {"snr_db": None, "tone_hz": None, "text": "",
                                                                         "noise_db": noise_db(base)}
        rows.append({"tag": tag, "board": meta.get("board", "s3"), "gain": meta.get("gain"), "start": meta.get("start_utc"),
                     "gaps": meta.get("gaps"), **res})
    print(f"\n{'recording':<14} {'gain':>5} {'SNR dB':>7} {'noise dB':>9}  decoded")
    for r in rows:
        snr = f"{r['snr_db']:.1f}" if r["snr_db"] is not None else "-"
        print(f"{r['tag']:<14} {str(r['gain']):>5} {snr:>7} {r['noise_db']:>9.1f}  {r['text'][:50]}")
    load = {r["board"]: r["noise_db"] for r in rows if r["tag"].startswith("load")}
    print()
    for board in ("s3", "c5"):
        for g in sorted({r["gain"] for r in rows if r["board"] == board and not r["tag"].startswith("load")}, key=str):
            sel = [r for r in rows if r["board"] == board and r["gain"] == g and not r["tag"].startswith("load")]
            snrs = [r["snr_db"] for r in sel if r["snr_db"] is not None]
            noise = [r["noise_db"] for r in sel]
            line = f"{board.upper()} gain {g}: SNR median {np.median(snrs):.1f} dB ({len(snrs)} of {len(sel)})" if snrs else \
                f"{board.upper()} gain {g}: no tone found"
            if board in load and noise:
                line += f", antenna noise {np.median(noise) - load[board]:+.1f} dB over its 50 ohm load"
            print(line)
    with open(args.out + "_summary.json", "w") as f:
        json.dump(rows, f, indent=1)
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", help="base name of the recordings")
    ap.add_argument("--center", type=float, default=2320.80e6, help="centre in Hz (default 2320.80e6: OK0EA 2320.804 at +4 kHz)")
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--s3-port", default=RX_PORT)
    ap.add_argument("--c5-port", default=os.environ.get("C5_PORT"))
    ap.add_argument("--s3-gain", type=int, default=60, help="S3 manual gain (default 60, the page's)")
    ap.add_argument("--c5-gains", type=int, nargs="+", default=[50], help="C5 gain indices (0-89), one recording each per round")
    ap.add_argument("--min-peak", type=float, default=10.0, help="for cw_analyze: dB of the tone over the median (default 10)")
    ap.add_argument("--load", action="store_true", help="first a recording of each board with a 50 ohm load instead of the antenna")
    ap.add_argument("--report", action="store_true", help="only analyse what is recorded")
    a = ap.parse_args()
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    if not a.report:
        if not a.c5_port:
            ap.error("give --c5-port (or C5_PORT in the environment)")
        if a.load:
            for board, port, gain in (("s3", a.s3_port, a.s3_gain), ("c5", a.c5_port, a.c5_gains[0])):
                ask(f"50 ohm load on the {board.upper()}")
                record(f"{a.out}_load_{board}", port, board, a, gain)
        where = None
        for tag, board, port, gain in turns(a):
            if board != where:
                ask(f"antenna cable to the {board.upper()}")
                where = board
            t0 = time.time()
            record(f"{a.out}_{tag}", port, board, a, gain)
            print(f"{tag}: {time.time() - t0:.0f} s")
    report(a)
    return 0


if __name__ == "__main__":
    sys.exit(main())
