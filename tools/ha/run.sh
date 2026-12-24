#!/usr/bin/env bash
# Proves the Home Assistant module against its real counterparts, on this
# machine only. One command; the exit status is non-zero if anything failed.
#
#   tools/ha/run.sh            all stages
#   tools/ha/run.sh --quick    without stage 4 (no Home Assistant install)
#
# Stages:
#   1. the unit tests again, built with AddressSanitizer and UBSan
#   2. aioesphomeapi, the client library Home Assistant uses, against the
#      module on a real TCP socket                      (check_esphome.py)
#   3. python-zeroconf, the mDNS library Home Assistant uses, against the
#      module's responder on a real UDP socket          (check_mdns.py)
#   4. a stock Home Assistant from PyPI discovers the device, adds it and
#      uses it                                          (check_homeassistant.py)
#
# Nothing is vendored: the Python packages are fetched with uv when the script
# runs. Stages 3 and 4 send multicast and start a Home Assistant, so they run
# inside a network namespace that has a loopback interface and nothing else.
# No packet can leave this machine, and your own Home Assistant cannot
# see the test device.
#
# Versions default to what was current when this was written and can be
# overridden to try a newer release before updating the real Home Assistant:
#   HA_VERSION=2027.1.0 tools/ha/run.sh
set -euo pipefail

HA_VERSION="${HA_VERSION:-2026.12.3}"
HA_PYTHON="${HA_PYTHON:-3.14}"
# Used by --quick only; otherwise the pin in Home Assistant's own manifest is used.
AIOESPHOMEAPI_VERSION="${AIOESPHOMEAPI_VERSION:-46.30.0}"
CACHE="${NETDMD_HA_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/netdmd-ha}"

quick=0
for arg in "$@"; do
  case "$arg" in
    --quick) quick=1 ;;
    *) echo "usage: tools/ha/run.sh [--quick]" >&2; exit 2 ;;
  esac
done

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
build="$repo/.pio/build/ha_tools"
mkdir -p "$build" "$CACHE"

for tool in g++ uv unshare ip; do
  command -v "$tool" >/dev/null || { echo "run.sh: $tool is needed" >&2; exit 2; }
done

includes=(-I"$repo/lib/netdmd_core/include" -I"$repo/lib/ha_device/include"
          -I"$repo/lib/ha_esphome/include" -I"$repo/lib/ha_mdns/include"
          -I"$repo/lib/monocypher/src")
flags=(-std=gnu++17 -Wall -Wextra -Werror -Wno-unused-parameter -g -O1 -DNETDMD_HOST
       -fsanitize=address,undefined -fno-sanitize-recover=all)
libs=("$repo/lib/netdmd_core/src/version.cpp" "$repo/lib/ha_esphome/src/pb.cpp"
      "$repo/lib/ha_esphome/src/server.cpp" "$repo/lib/ha_esphome/src/noise.cpp"
      "$repo/lib/ha_esphome/src/key_log.cpp" "$repo/lib/ha_mdns/src/mdns.cpp"
      "$build/monocypher.o")

stage() { printf '\n######## %s\n' "$*"; }

# Runs a command where the only network is a multicast-capable loopback.
isolated() {
  unshare --user --map-root-user --net -- sh -c '
    ip link set lo up && ip link set lo multicast on && ip route add 224.0.0.0/4 dev lo || exit 2
    exec "$@"' sh "$@"
}

# ---- stage 1 -------------------------------------------------------------
stage "1/4 unit tests under AddressSanitizer and UBSan"
unity="$repo/.pio/libdeps/native/Unity/src"
if [ ! -f "$unity/unity.c" ]; then
  (cd "$repo" && pio test -e native -f 'test_ha_*' >/dev/null)   # fetches Unity
fi
gcc -c -g -O1 -I"$unity" "$unity/unity.c" -o "$build/unity.o"
gcc -c -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$repo/lib/monocypher/src/monocypher.c" -o "$build/monocypher.o"
for t in test_ha_pb test_ha_esphome test_ha_noise test_ha_mdns; do
  g++ "${flags[@]}" -I"$unity" "${includes[@]}" "${libs[@]}" "$repo"/test/$t/*.cpp "$build/unity.o" -o "$build/$t"
  "$build/$t" | tail -n 2 | head -n 1
done

# ---- build the test peer ---------------------------------------------------
g++ "${flags[@]}" "${includes[@]}" "${libs[@]}" "$here/host.cpp" -o "$build/ha_host"

# ---- Home Assistant, installed ahead of the stages that have no network -----
if [ "$quick" -eq 0 ]; then
  stage "installing Home Assistant $HA_VERSION into $CACHE (first run: several minutes, about 1 GB)"
  venv="$CACHE/homeassistant-$HA_VERSION"
  if [ ! -x "$venv/bin/hass" ]; then
    uv venv --quiet --python "$HA_PYTHON" "$venv"
    uv pip install --quiet --python "$venv/bin/python" "homeassistant==$HA_VERSION"
  fi
  "$venv/bin/python" "$here/ha_requirements.py"
  # The client library in exactly the version this Home Assistant pins.
  AIOESPHOMEAPI_VERSION="$("$venv/bin/python" -c '
import json, pathlib, homeassistant.components.esphome as e
reqs = json.loads((pathlib.Path(e.__file__).parent / "manifest.json").read_text())["requirements"]
print(next(r.split("==")[1] for r in reqs if r.startswith("aioesphomeapi==")))')"
fi

py=(uv run --no-project --quiet --with "aioesphomeapi==$AIOESPHOMEAPI_VERSION" --with aiohttp python)
"${py[@]}" -c 'import aioesphomeapi, aiohttp, zeroconf'   # fetch now, while there is a network
py=(uv run --no-project --quiet --offline --with "aioesphomeapi==$AIOESPHOMEAPI_VERSION" --with aiohttp python)

# ---- stages 2 to 4 -------------------------------------------------------
# At the same time: each has a network of its own, and none reads what another
# writes. Their output is kept apart and printed in order.
start() {  # name, title, command...
  local name="$1" title="$2"
  shift 2
  { stage "$title"; (cd "$here" && isolated "${py[@]}" "$@"); } >"$build/$name.log" 2>&1 &
}
start stage2 "2/4 the ESPHome client library (aioesphomeapi $AIOESPHOMEAPI_VERSION) against the API server" \
  check_esphome.py --host-binary "$build/ha_host"
pids=($!)
start stage3 "3/4 python-zeroconf against the discovery responder" \
  check_mdns.py --host-binary "$build/ha_host"
pids+=($!)
if [ "$quick" -eq 0 ]; then
  start stage4 "4/4 Home Assistant $HA_VERSION discovers, adds and uses the device" \
    check_homeassistant.py --host-binary "$build/ha_host" --hass "$venv/bin/hass" --expect-version "$HA_VERSION"
  pids+=($!)
fi

failed=0
for i in "${!pids[@]}"; do
  wait "${pids[$i]}" || { failed=1; echo "run.sh: stage $((i + 2)) FAILED" >>"$build/stage$((i + 2)).log"; }
  cat "$build/stage$((i + 2)).log"
done
[ "$failed" -eq 0 ] || exit 1

echo
if [ "$quick" -eq 1 ]; then
  echo "run.sh: stages 1 to 3 passed; stage 4 (Home Assistant) was not run (--quick)"
else
  echo "run.sh: all four stages passed (Home Assistant $HA_VERSION, aioesphomeapi $AIOESPHOMEAPI_VERSION)"
fi
