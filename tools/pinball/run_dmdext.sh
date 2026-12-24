#!/usr/bin/env bash
# Proves the ZeDMD sink against dmd-extensions itself. dmdext is a Windows
# program, so this runs only in WSL 2 on a Windows machine:
#
#   tools/pinball/run_dmdext.sh
#
# It fetches the official dmdext release zip, unpacks dmdext.exe into a new
# folder under the Windows %TEMP%, runs
#
#   dmdext.exe test -d zedmdwifi --zedmd-wifi-address=127.0.0.1
#              --skip-analytics --quit-after 6000
#
# against the harness, compares the frame that arrived with dmdext's test
# image, and deletes the folder. No installer runs and nothing is registered.
#
# "-d zedmdwifi" opens only that output. Do not change it to "-d auto": that
# also looks for USB displays, and would find a PIN2DMD if one is attached.
#
# How dmdext reaches the harness: the host library wants the device's HTTP
# side on TCP port 80. The harness in WSL listens on 8080 and 3333; a small
# relay on the Windows side (windows/relay.ps1, loopback only, gone when this
# script ends) passes 127.0.0.1:80 on to it. Port 3333 needs no relay: WSL
# forwards Windows' localhost to it.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd "$here/../.." && pwd)
work=${NETDMD_PINBALL_WORK:-$repo/.pio/pinball-harness}
up=$work/upstream
out=$work/out-dmdext
harness=$work/build/zedmd_harness

DMDEXT_URL=https://github.com/freezy/dmd-extensions/releases/download/v3.0.0/dmdext-v3.0.0-x64.zip
DMDEXT_SHA=309792cc427edc268630ef9d17764a1fa01d7a68f1029759db2c267736f378f2
# dmdext's test image, from its source at the same tag.
IMAGE_URL=https://raw.githubusercontent.com/freezy/dmd-extensions/v3.0.0/Console/Test/TestImage.png
HTTP_PORT=8080
STREAM_PORT=3333

say() { printf '%s\n' "$*"; }
die() { printf 'run_dmdext.sh: %s\n' "$*" >&2; exit 2; }

for tool in powershell.exe cmd.exe wslpath unzip curl sha256sum python3; do
  command -v "$tool" >/dev/null || die "needs $tool (run it in WSL 2 on Windows)"
done

"$here/run.sh" --build
mkdir -p "$up" "$out"

zip=$up/dmdext-v3.0.0-x64.zip
if [[ ! -f $zip ]] || ! echo "$DMDEXT_SHA  $zip" | sha256sum --check --status; then
  say "fetching $DMDEXT_URL"
  curl -fsSL --retry 3 -o "$zip" "$DMDEXT_URL"
  echo "$DMDEXT_SHA  $zip" | sha256sum --check --status || die "checksum mismatch for $DMDEXT_URL"
fi
[[ -f $up/dmdext-TestImage.png ]] || curl -fsSL --retry 3 -o "$up/dmdext-TestImage.png" "$IMAGE_URL"

# A new folder under the Windows temp directory, removed on the way out.
wintemp=$(cd /mnt/c && cmd.exe /c "echo %TEMP%" 2>/dev/null | tr -d '\r')
[[ -n $wintemp ]] || die "cannot find the Windows temp directory"
windir="$wintemp\\netdmd-dmdext-$$"
dir=$(wslpath -u "$windir")
[[ $dir == /mnt/*/netdmd-dmdext-$$ ]] || die "unexpected temp folder: $dir"
harness_pid=
cleanup() {
  if [[ -n $harness_pid ]]; then
    kill -TERM "$harness_pid" 2>/dev/null || true
    wait "$harness_pid" 2>/dev/null || true
  fi
  rm -rf "${dir:?}"
  [[ -e $dir ]] || say "removed $windir"
}
trap cleanup EXIT
mkdir "$dir"
unzip -q -j "$zip" dmdext.exe dmdext.log.config -d "$dir"
cp "$here/windows/relay.ps1" "$here/windows/drive.ps1" "$dir/"

failures=0
name=
check() {  # check DESCRIPTION COMMAND...
  local what=$1 text
  shift
  if text=$("$@" 2>&1); then
    say "  ok   $what${text:+: ${text#ok   }}"
  else
    say "  FAIL $what: $text"
    failures=$((failures + 1))
  fi
}
expect_stat() {  # expect_stat KEY OP VALUE
  local got
  got=$(sed -n "s/^stat $1=//p" "$out/$name.harness.log" | tail -1)
  if [[ -n $got ]] && (( got $2 $3 )); then
    echo "$1=$got"
  else
    echo "$1=${got:-missing}, want $2 $3"
    return 1
  fi
}

for format in rgb24 gray4; do
  name=dmdext-$format
  say "== dmdext test --format $format"
  "$harness" --bind 0.0.0.0 --http-port $HTTP_PORT --port $STREAM_PORT --transport tcp \
    --record "$out/$name.rec" >"$out/$name.harness.log" 2>&1 &
  harness_pid=$!
  sleep 0.5
  kill -0 "$harness_pid" 2>/dev/null || die "the harness did not start: $(cat "$out/$name.harness.log")"

  (cd /mnt/c && powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$windir\\drive.ps1" \
    -Dir "$windir" -HttpTarget $HTTP_PORT -Millis 6000 -Format $format) 2>&1 | tr -d '\r' || true
  sleep 0.5
  kill -TERM "$harness_pid" 2>/dev/null || true
  wait "$harness_pid" 2>/dev/null || true
  harness_pid=
  # dmdext's log, without the colour codes of its console.
  cat "$dir/dmdext.out.txt" "$dir/dmdext.err.txt" 2>/dev/null |
    sed -e 's/\x1b\[[0-9;]*m//g' | tr -d '\r' >"$out/$name.client.log" || true

  check "dmdext found the device" grep -m1 -o "ZeDMD WiFi [0-9.]* device found.*" "$out/$name.client.log"
  check "handshake served" expect_stat handshakes ">=" 1
  check "one stream connection" expect_stat connections "==" 1
  check "no damaged commands" expect_stat bad_chunks "==" 0
  check "no oversized commands" expect_stat oversize "==" 0
  check "frames arrived" expect_stat frames ">=" 1
  check "display given back when dmdext quit" expect_stat releases ">=" 1
  if [[ $format == rgb24 ]]; then
    check "test image" python3 -I "$here/compare.py" png "$out/$name.rec" "$up/dmdext-TestImage.png"
  fi
done

say
say "upstream: $(basename "$DMDEXT_URL")"
if [[ $failures -gt 0 ]]; then
  say "FAILED: $failures check(s). Logs: $out"
  exit 1
fi
say "PASS. Logs: $out"
