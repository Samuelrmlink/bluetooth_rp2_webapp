#!/usr/bin/env bash
# Lists every RAM-resident function in a PIO-USB build that still references
# flash (a literal-pool word or a branch into 0x10xxxxxx). The USB host's 1 ms
# SOF frame interrupt runs while flash is being written (usbh_pio_flashsafe.c),
# so nothing reachable from sof_alarm_isr or park_isr may appear here.
# Init-only code (initialize_host_programs, flash_*, dcd_*, mutex/sem waits) is
# expected and harmless: it never runs inside a flash write.
#
#   tools/ram_closure_check.sh [build/btgw.elf]
#
# Works on both RP2040 and RP2350 builds: scan windows come from the ELF's
# linker symbols (__data_start__..__data_end__, __scratch_x/y__).
set -euo pipefail
ELF=${1:-build/btgw.elf}

if [ -z "${OBJDUMP:-}" ]; then
  if readelf -h "$ELF" 2>/dev/null | grep -qi "RISC-V"; then
    OBJDUMP=$(command -v riscv32-pico-elf-objdump || true)
    if [ -z "$OBJDUMP" ]; then
      OBJDUMP=$(ls -d "$HOME"/.pico-sdk/toolchain/RISCV_PICO_*/bin/riscv32-pico-elf-objdump 2>/dev/null | tail -1 || true)
    fi
  else
    OBJDUMP=$(command -v arm-none-eabi-objdump || true)
    if [ -z "$OBJDUMP" ]; then
      OBJDUMP=$(ls -d "$HOME"/.pico-sdk/toolchain/*/bin/arm-none-eabi-objdump 2>/dev/null | tail -1 || true)
    fi
  fi
fi
if [ -z "$OBJDUMP" ] || [ ! -x "$OBJDUMP" ]; then
  echo "ram_closure_check: no objdump for $ELF; set OBJDUMP=" >&2
  exit 2
fi
OD=$OBJDUMP
NM=${OD%objdump}nm

SYMS=$("$NM" "$ELF")
sym() { printf '%s\n' "$SYMS" | awk -v s="$1" '$3 == s && !found {print "0x" $1; found = 1}'; }
scan() {
  local lo hi
  lo=$(sym "$1"); hi=$(sym "$2")
  if [ -z "$lo" ] || [ -z "$hi" ] || [ "$lo" = "$hi" ]; then
    return 0
  fi
  "$OD" -d --start-address="$lo" --stop-address="$hi" "$ELF"
}

if [ -z "$(sym __data_start__)" ]; then
  echo "ram_closure_check: $ELF has no __data_start__ symbol" >&2
  exit 2
fi

# Cover up to 8 MiB XIP flash (0x10000000..0x107fffff).
HITS=$({ scan __data_start__ __data_end__; scan __scratch_x_start__ __scratch_x_end__; scan __scratch_y_start__ __scratch_y_end__; } |
  awk '/^200[0-9a-f]+ <.*>:$/{fn=$2}
       /\.word\t0x10[0-7][0-9a-f]{5}/{print fn, $0}
       /\tbl\t0x10[0-7]|\tb\.w\t0x10[0-7]|\tb\t0x10[0-7]/{print fn, $0}
       /10[0-7][0-9a-f]{5} </{print fn, $0}
       /\tbl\t.*_veneer>/{match($0,/<[^>]*_veneer>/); print fn, "->", substr($0,RSTART,RLENGTH)}' |
  sort | uniq -c | sort -k2 || true)

if [ -n "$HITS" ]; then
  printf '%s\n' "$HITS"
fi

# Fail if any hot-path PIO-USB SOF / park ISR symbol references flash.
BAD=$(printf '%s\n' "$HITS" | grep -E '<(sof_alarm_isr|park_isr|pio_usb_host_frame|pio_usb_bus_|pio_usb_ll_|__wrap_calc_usb_crc16|__wrap_tu_fifo_write|tuh_event_hook_cb|hcd_event_handler|pio_usb_host_irq_handler|handle_endpoint_irq|usb_transfer|send_pre|park_receiver)>' || true)
if [ -n "$BAD" ]; then
  echo "FAIL: RAM-resident SOF/park closure references flash:" >&2
  printf '%s\n' "$BAD" >&2
  exit 1
fi

echo "PASS: SOF/park RAM closure clean ($ELF)"
