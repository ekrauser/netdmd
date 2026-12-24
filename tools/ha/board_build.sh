#!/usr/bin/env bash
# Builds the Home Assistant libraries for the board, without the board:
# compile and link only, with the same platform, board, framework and flags
# as [env:nucleo_f439zi]. Nothing is uploaded and the ST-Link is not touched.
#
# Prints what the libraries add in flash and RAM over an empty sketch.
# Exit status non-zero if either build fails.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
flags="-std=gnu++17 -Wall -Wextra -Wno-unused-parameter -DNETDMD_TARGET_STM32"

build() {  # name, extra flags -> prints "ram flash"
  local out
  out="$(pio ci "$here/board_build/main.cpp" \
      --board nucleo_f439zi \
      --lib "$repo/lib/netdmd_core" --lib "$repo/lib/ha_device" \
      --lib "$repo/lib/ha_esphome" --lib "$repo/lib/ha_mdns" \
      --lib "$repo/lib/monocypher" \
      --project-option "framework=arduino" \
      --project-option "build_unflags=-std=gnu++11 -std=gnu++14" \
      --project-option "build_flags=$flags $2" 2>&1)" || { echo "$out" | tail -n 40 >&2; echo "board_build.sh: $1 build failed" >&2; exit 1; }
  if echo "$out" | grep -q "warning:"; then
    echo "$out" | grep -B2 -A6 "warning:" >&2
    echo "board_build.sh: $1 build has compiler warnings" >&2
    exit 1
  fi
  echo "$out" | awk '/^RAM:/ {ram=$(NF-4)} /^Flash:/ {flash=$(NF-4)} END {print ram, flash}'
}

# Assigned first, so that a failed build stops the script (set -e).
base="$(build "empty sketch" -DNETDMD_HA_BASELINE)"
with="$(build "with the libraries" "")"
read -r base_ram base_flash <<<"$base"
read -r ha_ram ha_flash <<<"$with"

echo "empty sketch:        flash $base_flash bytes, RAM $base_ram bytes"
echo "with ha libraries:   flash $ha_flash bytes, RAM $ha_ram bytes"
echo "the libraries add:   flash $((ha_flash - base_flash)) bytes, RAM $((ha_ram - base_ram)) bytes"
