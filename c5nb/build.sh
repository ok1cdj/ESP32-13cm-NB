#!/bin/sh
# Builds the ESP32-C5 NB transceiver (c5nb) and, with a port, flashes it.
#   . ~/esp/esp-idf-v6.1/export.sh
#   c5nb/build.sh [PORT]        (build/c5nb; without PORT only builds)
#   C5NB_ANT_GPIO=-1 c5nb/build.sh PORT   (a board without an RF switch, e.g. the NiceMCU ESP32-C5 Mini; default 26: C5-Zero)
#   c5nb/build.sh --web web/fw/c5   (the page's flasher: bootloader.bin at 0x2000 on the C5, partition-table.bin 0x8000, c5nb.bin
#                                    0x10000, manifest.json, README.md)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
command -v idf.py >/dev/null || { echo "idf.py not found: . ~/esp/esp-idf-v6.1/export.sh"; exit 1; }
ANT=${C5NB_ANT_GPIO:-26}
B="$ROOT/build/c5nb-ant$ANT"
VER=$(git -C "$ROOT" describe --tags --always --dirty)
IDF="idf.py -C $ROOT/c5nb -B $B -DSDKCONFIG=$B/sdkconfig -DPROJECT_VER=$VER -DC5NB_ANT_GPIO=$ANT"
if [ "$1" = "--web" ]; then
    OUT=${2:?usage: c5nb/build.sh --web OUTDIR}
    $IDF build >/dev/null
    mkdir -p "$OUT"
    cp "$B/bootloader/bootloader.bin" "$B/partition_table/partition-table.bin" "$B/c5nb.bin" "$OUT/"
    echo "$VER" > "$OUT/version.txt"
    case "$VER" in *dirty*) echo "warning: $VER is not a commit (rebuild after committing for the published page)";; esac
    cat > "$OUT/manifest.json" <<EOJ
{
  "name": "NB 13 + 6 cm TRX: ESP32-C5 (c5nb)",
  "version": "$VER",
  "new_install_prompt_erase": true,
  "builds": [
    {
      "chipFamily": "ESP32-C5",
      "parts": [
        { "path": "bootloader.bin", "offset": 8192 },
        { "path": "partition-table.bin", "offset": 32768 },
        { "path": "c5nb.bin", "offset": 65536 }
      ]
    }
  ]
}
EOJ
    cat > "$OUT/README.md" <<EOR
ESP32-C5 NB transceiver firmware (13 cm and 6 cm on one board, receive and transmit): \`c5nb/\` of this repository
(https://github.com/ok1cdj/ESP32-13cm-NB), version \`$VER\`, RF switch GPIO $ANT (26: Waveshare ESP32-C5-Zero; harmless on boards
without one). Licence: GPL-3.0-or-later; derived from ESP32-ATV (tx/c5cw, rx/c5rx).
EOR
    ls -la "$OUT"
    exit 0
fi
$IDF build
[ -z "$1" ] || $IDF -p "$1" flash
