#!/usr/bin/env bash
# Reliable USB-Serial/JTAG flasher for ESP32-C5 / ESP32-C6 boards on Linux.
#
# Uses --after watchdog-reset on ESP32-C5 because esptool's Linux hard-reset
# leaves DTR=1 (asserted by cdc_acm open), making (RTS=1, DTR=1) a no-op on
# ESP32-C5's built-in USB-Serial/JTAG controller and leaving the stub running.
# Also retries on SerialTimeoutException ("Write timeout"), which esptool
# does not catch in its connect retry loop.
set -euo pipefail

CHIP="esp32c5"
PORT="/dev/ttyACM0"
BAUD="460800"
OFFSET="0x20000"
BEFORE="usb-reset"
FLASH_SIZE="8MB"
BIN=""

usage() {
    cat <<EOF
Usage: $0 [options] <firmware.bin>
  -c, --chip CHIP       Target chip (default: esp32c5)
  -p, --port PORT       Serial port (default: /dev/ttyACM0)
  -b, --baud BAUD       Baud rate (default: 460800)
  -o, --offset ADDR     Flash offset (default: 0x20000)
  -s, --size SIZE       Flash size (default: 8MB)
  --no-reset            Use --before no-reset (board already in BOOT mode)
EOF
    exit 2
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -c|--chip) CHIP="$2"; shift 2 ;;
        -p|--port) PORT="$2"; shift 2 ;;
        -b|--baud) BAUD="$2"; shift 2 ;;
        -o|--offset) OFFSET="$2"; shift 2 ;;
        -s|--size) FLASH_SIZE="$2"; shift 2 ;;
        --no-reset) BEFORE="no-reset"; shift ;;
        -h|--help) usage ;;
        *) BIN="$1"; shift ;;
    esac
done

[[ -n "$BIN" && -f "$BIN" ]] || usage

if command -v fuser >/dev/null 2>&1 && fuser "$PORT" >/dev/null 2>&1; then
    echo "error: $PORT is currently held open by another process:" >&2
    fuser -v "$PORT" >&2 || true
    exit 1
fi

AFTER="hard-reset"
if [[ "$CHIP" == "esp32c5" ]]; then
    AFTER="watchdog-reset"
fi

for attempt in 1 2 3; do
    echo "[$attempt/3] Flashing $BIN -> $PORT ($CHIP @ $OFFSET, before=$BEFORE, after=$AFTER)..."
    if esptool --chip "$CHIP" -p "$PORT" -b "$BAUD" \
        --connect-attempts 3 --before "$BEFORE" --after "$AFTER" \
        write-flash --flash-mode dio --flash-freq 80m --flash-size "$FLASH_SIZE" \
        "$OFFSET" "$BIN"; then
        exit 0
    fi
    if [[ $attempt -lt 3 ]]; then
        echo "Retrying in 1.5s..." >&2
        sleep 1.5
    fi
done
exit 1
