#!/usr/bin/env python3
"""beacons_update.py: compare web/beacons.json (the 13 cm and 6 cm beacon list of the page) with the reception reports of DL0TUD.

DL0TUD's interactive VHF-microwave beacon list (DJ5CW, https://dl0tud.tu-dresden.de/beacons/) is crowdsourced: one CSV line
per reception report. Its 13 cm and 6 cm beacons (2320.8-2321.0, 5760.0-5761.0 MHz: OK beacons sit near 5760.0; 6 cm for the C5) are grouped by
callsign and band here (a station may have a beacon on both); the latest report gives the
frequency, locator and date, a remark with "QRT" or "off air" marks the beacon off. The list in web/beacons.json is ours and
edited by hand (entries from other sources, e.g. the CRK list for OK, keep their values); this prints what DL0TUD says
differently or in addition, --add appends the beacons it does not have yet.
    tools/beacons_update.py [--add] [--band 13|6]
"""
import argparse
import csv
import io
import json
import os
import re
import urllib.request

URL = "https://dl0tud.tu-dresden.de/beacons/csv.php"
LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "web", "beacons.json")
SEGMENTS = {"13": (2320.8, 2321.0), "6": (5760.0, 5761.0)}   # MHz: IARU Region 1 segments; 6 cm from 5760.0 (OK beacons, CRK list)
OFF_RE = re.compile(r"\bQRT\b|off air", re.I)


def band_of(mhz):
    return next((b for b, (lo, hi) in SEGMENTS.items() if lo - 1 <= mhz <= hi + 1), None)


def dl0tud(bands):
    """{(call, band): entry} from the reports in the beacon segments, the latest report of each winning."""
    text = urllib.request.urlopen(URL, timeout=30).read().decode("utf-8", "replace")
    out = {}
    for r in csv.DictReader(io.StringIO(text), delimiter=";"):
        try:
            mhz = float(r["QRG"])
        except ValueError:
            continue
        band = next((b for b in bands if SEGMENTS[b][0] <= mhz <= SEGMENTS[b][1]), None)
        if not band:
            continue
        call = r["CALL"].strip().upper()
        e = {"call": call, "mhz": mhz, "loc": r["LOC"].strip().upper(), "last": r["DATE"].strip(),
             "status": "qrt" if OFF_RE.search(r["REM"]) else "qrv", "src": "DL0TUD"}
        if (call, band) not in out or e["last"] >= out[(call, band)]["last"]:
            out[(call, band)] = e
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--add", action="store_true", help="append the beacons web/beacons.json does not have")
    ap.add_argument("--band", choices=sorted(SEGMENTS), action="append", help="13 and / or 6 (default both)")
    a = ap.parse_args()
    with open(LIST, encoding="utf-8") as f:
        doc = json.load(f)
    ours = {(b["call"], band_of(b["mhz"])): b for b in doc["beacons"]}
    theirs = dl0tud(a.band or sorted(SEGMENTS))
    new = []
    for (call, _band), t in sorted(theirs.items(), key=lambda kv: kv[1]["mhz"]):
        o = ours.get((call, _band))
        if not o:
            new.append(t)
            print(f"new   {call:10} {t['mhz']:.3f} {t['loc']:8} {t['status']} {t['last']}")
            continue
        diff = [f"{k} {o.get(k)} -> {t[k]}" for k in ("mhz", "loc", "status") if o.get(k) != t[k]]
        if diff and t["last"] > max(o.get("last", ""), o.get("verified", "")):
            print(f"diff  {call:10} " + ", ".join(diff) + f" (DL0TUD {t['last']}, ours {o.get('src')} {o.get('last', '-')})")
    if a.add and new:
        doc["beacons"] += new
        doc["beacons"].sort(key=lambda b: b["mhz"])
        with open(LIST, "w", encoding="utf-8") as f:
            json.dump(doc, f, ensure_ascii=False, indent=1)
            f.write("\n")
        print(f"{len(new)} added to {os.path.normpath(LIST)}")


if __name__ == "__main__":
    main()
