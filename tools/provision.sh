#!/usr/bin/env bash
# One-time flash layout for OTA (see partitions.json). Over SWD, on the bench
# probe (tools/debug.sh). Afterwards updates go over MCUmgr/SMP and this is
# never needed again -- unless the partition table itself changes.
#
#   1. partition table       -> start of flash. The bytes before Main A are
#                               erased first.
#   2. firmware (slot A)     -> start of Main A. build/btgw.bin, built with
#                               -DBTGW_TBYB=OFF so a NORMAL boot runs it.
#   3. CYW43 firmware blob   -> start of the cyw43-firmware partition.
#                               build/btgw_wifi_firmware.bin
#
# Those addresses come from partitions.json (tools/provision_layout.py).
# The radio looks the blob up by that partition. A fixed offset from an
# older map lands inside Main B and leaves the Wi-Fi partition empty.
# LittleFS and BTstack's NVM are not touched: cfg/, lua/ and the web assets
# survive. Usage: tools/provision.sh [build-dir]
set -eu
cd "$(dirname "$0")/.."
B=${1:-build}
PT=$B/_deps/picotool/picotool
[ -x "$PT" ] || PT=picotool
eval "$(python3 tools/provision_layout.py)"
for v in PROV_PT PROV_PT_BYTES PROV_APP PROV_BLOB; do
  [ -n "${!v:-}" ] || { echo "provision_layout.py did not set $v"; exit 1; }
done
"$PT" partition create partitions.json "$B/pt.bin" >/dev/null
for f in "$B/pt.bin" "$B/btgw.bin" "$B/btgw_wifi_firmware.bin"; do
  [ -s "$f" ] || { echo "missing $f (build with CONFIG_OTA=y first)"; exit 1; }
done
grep -q "PICO_CRT0_IMAGE_TYPE_TBYB" "$B/compile_commands.json" 2>/dev/null && \
  echo "WARNING: this build is TBYB; a normal boot will not run it. Reconfigure with -DBTGW_TBYB=OFF for provisioning."
echo "provision: app $PROV_APP, cyw43 blob $PROV_BLOB"
tools/debug.sh \
  -c "reset halt" \
  -c "flash erase_address $PROV_PT $PROV_PT_BYTES" \
  -c "program $B/pt.bin $PROV_PT verify" \
  -c "program $B/btgw.bin $PROV_APP verify" \
  -c "program $B/btgw_wifi_firmware.bin $PROV_BLOB verify reset" \
  -c "exit"
