#!/usr/bin/env bash
# Build a single drag-and-drop UF2 that provisions a bare board: partition
# table + firmware (slot A) + Wi-Fi blob, the same three regions
# tools/provision.sh writes over SWD -- but delivered over USB mass storage,
# so a board can be brought up with no debug probe.
#
#   make_provision_uf2.sh [build-dir]   ->   <build-dir>/btgw-provision.uf2
#
# To apply: hold BOOTSEL while plugging the board in, then copy the file onto
# the RP2350 drive (or `picotool load btgw-provision.uf2`). The board writes
# all three regions and reboots into the new firmware.
#
# Every block is absolute-addressed, so nothing depends on a partition table
# being resident mid-transfer. The addresses are the same ones provision.sh
# uses: the start of flash, the start of Main A, and the start of the
# cyw43-firmware partition, all read from partitions.json. The bytes written
# match the SWD path. LittleFS is not touched, so a reprovision keeps cfg/,
# lua/ and web assets.
#
# The firmware MUST be a non-TBYB build (cmake -DBTGW_TBYB=OFF): a
# try-before-you-buy image only boots via a flash-update, not the normal boot
# that follows provisioning. OTA releases are TBYB; this is not one.
set -eu
cd "$(dirname "$0")/.."
B=${1:-build}
PT_JSON=${2:-}
if [ -z "$PT_JSON" ]; then
  if [ -f "$B/.config" ] && grep -q '^CONFIG_BOARD_FRUIT_JAM=y$' "$B/.config"; then
    PT_JSON=partitions_fruit_jam.json
  else
    PT_JSON=partitions.json
  fi
fi
PT=$B/_deps/picotool/picotool
[ -x "$PT" ] || PT=picotool

for f in "$PT_JSON" "$B/btgw.bin"; do
  [ -s "$f" ] || { echo "missing $f (build with CONFIG_OTA=y first)"; exit 1; }
done

# Refuse a TBYB image: it would not boot after provisioning.
if "$PT" info "$B/btgw.bin" 2>/dev/null | grep -qi "tbyb"; then
  echo "ERROR: $B/btgw.bin is a try-before-you-buy image; it will not boot on a"
  echo "       normal boot. Rebuild for provisioning:  cmake -B $B -DBTGW_TBYB=OFF"
  exit 1
fi

PROV_BLOB=""
eval "$(python3 tools/provision_layout.py "$PT_JSON")"
for v in PROV_PT PROV_PT_BYTES PROV_APP; do
  [ -n "${!v:-}" ] || { echo "provision_layout.py did not set $v"; exit 1; }
done
if [ -n "$PROV_BLOB" ] && [ ! -s "$B/btgw_wifi_firmware.bin" ]; then
  echo "missing $B/btgw_wifi_firmware.bin (required by $PT_JSON)"
  exit 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$PT" partition create "$PT_JSON" "$tmp/pt.uf2" --family absolute -o "$PROV_PT" >/dev/null
"$PT" uf2 convert "$B/btgw.bin" -t bin "$tmp/app.uf2" -o "$PROV_APP" --family absolute >/dev/null
if [ -n "$PROV_BLOB" ]; then
  "$PT" uf2 convert "$B/btgw_wifi_firmware.bin" -t bin "$tmp/blob.uf2" -o "$PROV_BLOB" --family absolute >/dev/null
  "$PT" uf2 combine "$tmp/pt.uf2"  "$tmp/app.uf2"  "$tmp/mid.uf2"          >/dev/null
  "$PT" uf2 combine "$tmp/mid.uf2" "$tmp/blob.uf2" "$B/btgw-provision.uf2" >/dev/null
  echo "wrote $B/btgw-provision.uf2 ($(stat -c%s "$B/btgw-provision.uf2") bytes)"
  echo "  layout $PT_JSON: app $PROV_APP, cyw43 blob $PROV_BLOB"
else
  "$PT" uf2 combine "$tmp/pt.uf2" "$tmp/app.uf2" "$B/btgw-provision.uf2" >/dev/null
  echo "wrote $B/btgw-provision.uf2 ($(stat -c%s "$B/btgw-provision.uf2") bytes)"
  echo "  layout $PT_JSON: app $PROV_APP (no cyw43 blob)"
fi
echo "  hold BOOTSEL, plug in, and copy it onto the RP2350 drive (or: picotool load ...)"
