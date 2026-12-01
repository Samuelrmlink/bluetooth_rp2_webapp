#!/usr/bin/env bash
# Build the ESP-IDF image (esp32c5/) for one board.
#
#   tools/esp_build.sh <board> [idf.py args...]     default args: build
#
# A board is esp32c5/boards/<board>/ with:
#   target              one line: esp32c5 or esp32c6 (the chip)
#   sdkconfig.defaults  a fragment layered on esp32c5/sdkconfig.defaults
#   partitions.csv      optional; the fragment selects it with
#                       CONFIG_PARTITION_TABLE_CUSTOM_FILENAME
#
# Each board has its own build directory and sdkconfig, esp32c5/build-<board>/,
# so boards never share a configuration. Delete that directory after changing
# a fragment: ESP-IDF reads the defaults only when it creates the sdkconfig.
# Needs ESP-IDF in the environment (. $IDF_PATH/export.sh), or IDF_EXPORT
# pointing at export.sh.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
proj=$here/esp32c5
board=${1:-}
if [[ -z $board || ! -d $proj/boards/$board ]]; then
    echo "usage: $0 <board> [idf.py args...]" >&2
    echo "boards: $(ls "$proj/boards" | tr '\n' ' ')" >&2
    exit 2
fi
shift
target=$(tr -d ' \n' < "$proj/boards/$board/target")
case $target in esp32c5|esp32c6) ;; *) echo "$board/target: '$target' is not esp32c5 or esp32c6" >&2; exit 2 ;; esac

if ! command -v idf.py >/dev/null 2>&1; then
    exp=${IDF_EXPORT:-${IDF_PATH:+$IDF_PATH/export.sh}}
    [[ -n $exp && -f $exp ]] || { echo "idf.py not found: source ESP-IDF's export.sh or set IDF_EXPORT" >&2; exit 2; }
    # shellcheck disable=SC1090
    . "$exp" >/dev/null
fi

bdir=$proj/build-$board
args=(-C "$proj" -B "$bdir" -D "SDKCONFIG=$bdir/sdkconfig"
      -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/$board/sdkconfig.defaults"
      -D "IDF_TARGET=$target")
[[ $# -gt 0 ]] || set -- build
exec idf.py "${args[@]}" "$@"
