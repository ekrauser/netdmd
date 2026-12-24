#!/usr/bin/env bash
# Proves the ZeDMD sink against the real host library. One command:
#
#   tools/pinball/run.sh            every scenario
#   tools/pinball/run.sh tcp-rgb    only the scenarios named
#   tools/pinball/run.sh --build    only build the harness
#
# It builds the harness (the sink behind real sockets), fetches the official
# Linux releases of libdmdutil and libzedmd, and lets their unmodified
# programs drive the harness at 127.0.0.1. Pass means the client accepted the
# device and the frames that arrived are the frames that were sent.
#
# Nothing is installed and nothing outside the work directory is written.
# The run happens in a private network namespace (unshare -Urn), because the
# host library asks for its handshake on TCP port 80 and nowhere else: inside
# the namespace port 80 can be bound without root, and no port of this
# machine is used. Linux on x86_64 only.
#
# Work directory: .pio/pinball-harness (ignored by git), or $NETDMD_PINBALL_WORK.
# Results: docs/pinball.md, "Proof against the real client".
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd "$here/../.." && pwd)
work=${NETDMD_PINBALL_WORK:-$repo/.pio/pinball-harness}
up=$work/upstream
out=$work/out
dumps=$work/dumps
harness=$work/build/zedmd_harness

# Upstream releases the run is pinned to.
DMDUTIL_URL=https://github.com/vpinball/libdmdutil/releases/download/v0.15.0/libdmdutil-0.15.0-linux-x64.tar.gz
DMDUTIL_SHA=a90c3894085b1a8ebf1a7fed24889f13f233d9a81dc953846f0c326fb7ab6f7b
ZEDMD_URL=https://github.com/PPUC/libzedmd/releases/download/v0.12.0/libzedmd-0.12.0-linux-x64.tar.gz
ZEDMD_SHA=42b607cd05df50bf1749eaa4b96365093be1334059cb9d5a8c0600729262cf27
# The releases are built on Ubuntu 24.04. On an older system they are started
# through that release's C and C++ runtime, fetched into the work directory.
UBUNTU=http://archive.ubuntu.com/ubuntu/pool/main/g
RUNTIME_DEBS=(
  "$UBUNTU/glibc/libc6_2.39-0ubuntu8_amd64.deb af36c7ac770770fe3d3c10e85d6bc538e76e57570ba7db7d397fb9f654783ef3"
  "$UBUNTU/gcc-14/libgcc-s1_14-20240412-0ubuntu1_amd64.deb a39efdcaa2245f026dc3254ce14fcff255fc430a17064632b6ba7c5da974a912"
  "$UBUNTU/gcc-14/libstdc++6_14-20240412-0ubuntu1_amd64.deb 4863e880d6ee538e4734c430c5579c1ac933b88a42c25bc9980d0f148c54b21e"
)
runtime=$up/ubuntu-24.04-runtime
dmdutil=$up/libdmdutil-0.15.0
zedmd=$up/libzedmd-0.12.0

say() { printf '%s\n' "$*"; }
die() { printf 'run.sh: %s\n' "$*" >&2; exit 2; }

fetch() {  # fetch URL SHA256 FILE
  local url=$1 sha=$2 file=$3
  if [[ ! -f $file ]] || ! echo "$sha  $file" | sha256sum --check --status; then
    say "fetching $url"
    curl -fsSL --retry 3 -o "$file" "$url"
    echo "$sha  $file" | sha256sum --check --status || die "checksum mismatch for $url"
  fi
}

# The command line that starts an upstream program unmodified: in upstream_cmd.
upstream_command() {  # upstream_command DIR PROGRAM
  if [[ -f $up/use-runtime ]]; then
    upstream_cmd=("$runtime/usr/lib64/ld-linux-x86-64.so.2" --library-path
      "$1:$runtime/usr/lib/x86_64-linux-gnu:/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu"
      "$1/$2")
  else
    upstream_cmd=(env "LD_LIBRARY_PATH=$1" "$1/$2")
  fi
}

# Runs an upstream program from its own directory and waits for it.
upstream() {  # upstream DIR PROGRAM ARGS...
  local dir=$1 prog=$2
  shift 2
  upstream_command "$dir" "$prog"
  (cd "$dir" && exec "${upstream_cmd[@]}" "$@")
}

# Starts one in the background. Its process ID is in upstream_pid.
upstream_pid=
start_upstream() {  # start_upstream LOGFILE DIR PROGRAM ARGS...
  local log=$1 dir=$2 prog=$3
  shift 3
  upstream_command "$dir" "$prog"
  (cd "$dir" && exec "${upstream_cmd[@]}" "$@") >"$log" 2>&1 &
  upstream_pid=$!
}

stop_upstream() {
  [[ -n $upstream_pid ]] || return 0
  kill -TERM "$upstream_pid" 2>/dev/null || true
  wait "$upstream_pid" 2>/dev/null || true
  upstream_pid=
}

build_harness() {
  [[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die "needs Linux on x86_64"
  local tool
  for tool in g++ gcc python3 curl sha256sum; do
    command -v "$tool" >/dev/null || die "needs $tool"
  done
  mkdir -p "$work/build" "$up" "$dumps"

  say "== building the harness"
  local flags=(-std=gnu++17 -O2 -Wall -Wextra -Wno-unused-parameter
               -I"$repo/lib/netdmd_core/include" -I"$repo/lib/sink_zedmd/include")
  gcc -O2 -c "$repo/lib/sink_zedmd/src/miniz_tinfl.c" -o "$work/build/miniz_tinfl.o"
  g++ "${flags[@]}" -o "$harness" \
    "$here/zedmd_harness.cpp" \
    "$repo/lib/sink_zedmd/src/device.cpp" "$repo/lib/sink_zedmd/src/http.cpp" \
    "$repo/lib/sink_zedmd/src/inflate.cpp" "$repo/lib/netdmd_core/src/version.cpp" \
    "$work/build/miniz_tinfl.o"
}

prepare() {
  build_harness
  local tool
  for tool in tar unshare ip; do
    command -v "$tool" >/dev/null || die "needs $tool"
  done

  say "== fetching the upstream clients"
  fetch "$DMDUTIL_URL" "$DMDUTIL_SHA" "$up/libdmdutil.tar.gz"
  fetch "$ZEDMD_URL" "$ZEDMD_SHA" "$up/libzedmd.tar.gz"
  if [[ ! -x $dmdutil/dmdutil-play-dump ]]; then
    mkdir -p "$dmdutil" && tar -xzf "$up/libdmdutil.tar.gz" -C "$dmdutil"
  fi
  if [[ ! -x $zedmd/zedmd-client ]]; then
    mkdir -p "$zedmd" && tar -xzf "$up/libzedmd.tar.gz" -C "$zedmd"
  fi

  rm -f "${up:?}/use-runtime"
  if ! (cd "$dmdutil" && LD_LIBRARY_PATH=$dmdutil ./dmdutil-play-dump --help) >/dev/null 2>&1; then
    say "   this system's C library is older than the releases need: using the Ubuntu 24.04 runtime"
    command -v dpkg-deb >/dev/null || die "needs dpkg-deb to unpack the Ubuntu 24.04 runtime"
    mkdir -p "$runtime"
    local entry url sha deb
    for entry in "${RUNTIME_DEBS[@]}"; do
      url=${entry% *} sha=${entry#* } deb=$up/$(basename "${entry% *}")
      fetch "$url" "$sha" "$deb"
      dpkg-deb -x "$deb" "$runtime"
    done
    touch "$up/use-runtime"
    upstream "$dmdutil" dmdutil-play-dump --help >/dev/null 2>&1 ||
      die "the upstream programs do not start, even with the Ubuntu 24.04 runtime"
  fi

  say "== writing the test frames"
  python3 -I "$here/make_dumps.py" "$dumps"
}

# ---- inside the namespace ----------------------------------------------------

harness_pid=
failures=0
results=()

start_harness() {  # start_harness NAME [harness options]
  local name=$1
  shift
  "$harness" --record "$out/$name.rec" "$@" >"$out/$name.harness.log" 2>&1 &
  harness_pid=$!
  local n
  for n in $(seq 50); do
    grep -q listening "$out/$name.harness.log" 2>/dev/null && return 0
    sleep 0.1
  done
  die "the harness did not start: $(cat "$out/$name.harness.log")"
}

# Waits until the harness has read everything the client sent and seen it
# close. Matters when the harness reads slowly.
wait_for_close() {  # wait_for_close NAME
  local n
  for n in $(seq 300); do
    grep -q "stream connection closed" "$out/$1.harness.log" 2>/dev/null && return 0
    sleep 0.1
  done
  return 0
}

stop_harness() {
  [[ -n $harness_pid ]] || return 0
  kill -TERM "$harness_pid" 2>/dev/null || true
  wait "$harness_pid" 2>/dev/null || true
  harness_pid=
}

stat_of() {  # stat_of NAME KEY
  sed -n "s/^stat $2=//p" "$out/$1.harness.log" | tail -1
}

# check NAME DESCRIPTION COMMAND...: records ok or FAIL.
check() {
  local name=$1 what=$2
  shift 2
  local text
  if text=$("$@" 2>&1); then
    say "  ok   $what${text:+: ${text#ok   }}"
  else
    say "  FAIL $what: $text"
    failures=$((failures + 1))
    results+=("FAIL $name: $what")
  fi
}

expect_stat() {  # expect_stat NAME KEY OP VALUE
  local got
  got=$(stat_of "$1" "$2")
  if [[ -n $got ]] && (( got $3 $4 )); then
    echo "$2=$got"
  else
    echo "$2=${got:-missing}, want $3 $4"
    return 1
  fi
}

write_ini() {
  cat >"$out/zedmd-wifi.ini" <<'EOF'
; libdmdutil: send to a ZeDMD by address, and look for no other display.
[ZeDMD]
Enabled = 0

[ZeDMD-WiFi]
Enabled = 1
WiFiAddr = 127.0.0.1

[Pixelcade]
Enabled = 0

[PIN2DMD]
Enabled = 0

[PinDMD3]
Enabled = 0
EOF
}

play() {  # play NAME DUMP [play-dump options]
  local name=$1 dump=$2
  shift 2
  upstream "$dmdutil" dmdutil-play-dump -c "$out/zedmd-wifi.ini" -i "$dump" -w 50 -l "$@" \
    >"$out/$name.client.log" 2>&1
}

common_checks() {  # common_checks NAME
  check "$1" "client found the device" grep -m1 -o "ZeDMD 6.1.4 found: WiFi [A-Z]*, width=128, height=32" "$out/$1.client.log"
  check "$1" "handshake served" expect_stat "$1" handshakes ">=" 1
  check "$1" "no damaged commands" expect_stat "$1" bad_chunks "==" 0
  check "$1" "no oversized commands" expect_stat "$1" oversize "==" 0
  check "$1" "display given back when the client left" expect_stat "$1" releases ">=" 1
}

scenario_tcp_rgb() {
  start_harness tcp-rgb --transport tcp
  play tcp-rgb "$dumps/frames.888.txt"
  sleep 0.3
  stop_harness
  common_checks tcp-rgb
  check tcp-rgb "one stream connection" expect_stat tcp-rgb connections "==" 1
  check tcp-rgb "compressed chunks were decoded" expect_stat tcp-rgb compressed_chunks ">" 0
  check tcp-rgb "frames" python3 -I "$here/compare.py" exact "$out/tcp-rgb.rec" "$dumps/frames.expected"
}

scenario_tcp_rom() {
  # 4-bit frames, as a ROM produces them. libdmdutil colours them itself, so
  # the check is that every dot of a level has one colour, brighter levels are
  # brighter, and the frames arrive in order.
  start_harness tcp-rom --transport tcp
  play tcp-rom "$dumps/rom.txt" -d 4
  sleep 0.3
  stop_harness
  common_checks tcp-rom
  check tcp-rom "frames" python3 -I "$here/compare.py" indexed "$out/tcp-rom.rec" "$dumps/rom.txt"
}

scenario_udp_rgb() {
  start_harness udp-rgb --transport udp
  play udp-rgb "$dumps/frames.888.txt"
  # No connection to close: the display is given back after 5 s of silence.
  sleep 5.5
  stop_harness
  common_checks udp-rgb
  check udp-rgb "no datagram lost" expect_stat udp-rgb resyncs "==" 0
  check udp-rgb "frames" python3 -I "$here/compare.py" exact "$out/udp-rgb.rec" "$dumps/frames.expected"
}

scenario_dmdserver() {
  # A program sends to libdmdutil's dmdserver, dmdserver sends to the device.
  # dmdserver_test is upstream's own test sender: 2-bit, 4-bit, RGB24 and
  # RGB565 frames with changing sizes and timing.
  start_harness dmdserver --transport tcp
  start_upstream "$out/dmdserver.client.log" "$dmdutil" dmdserver -c "$out/zedmd-wifi.ini" -a 127.0.0.1 -l
  sleep 1.5
  upstream "$dmdutil" dmdserver_test >"$out/dmdserver.sender.log" 2>&1 || true
  sleep 0.5
  stop_upstream
  sleep 0.3
  stop_harness
  common_checks dmdserver
  check dmdserver "frames arrived" expect_stat dmdserver frames ">=" 20
  check dmdserver "upstream's RGB24 test image arrived intact" \
    python3 -I "$here/compare.py" contains "$out/dmdserver.rec" "$dumps/gradient.expected"
}

scenario_client_info() {
  # libzedmd's own command line client reads the device's settings.
  start_harness client-info --transport tcp
  upstream "$zedmd" zedmd-client --ip-address 127.0.0.1 --info >"$out/client-info.client.log" 2>&1 || true
  sleep 0.3
  stop_harness
  check client-info "zedmd-client read the device" grep -m1 -i "6\.1\.4" "$out/client-info.client.log"
  check client-info "handshake served" expect_stat client-info handshakes ">=" 1
}

scenario_two_hosts() {
  # Host A (a front-end) is showing. Host B (a game) connects, shows, leaves.
  start_harness two-hosts --transport tcp
  play two-hosts-a "$dumps/host_a.888.txt" &
  local a=$!
  sleep 2
  play two-hosts-b "$dumps/host_b.888.txt"
  wait "$a"
  sleep 0.3
  stop_harness
  check two-hosts "two stream connections" expect_stat two-hosts connections "==" 2
  check two-hosts "nobody was disconnected" expect_stat two-hosts replaced "==" 0
  check two-hosts "host A kept drawing in the background" expect_stat two-hosts hidden ">" 0
  check two-hosts "no damaged commands" expect_stat two-hosts bad_chunks "==" 0
  check two-hosts "owners" python3 -I "$here/compare.py" owners "$out/two-hosts.rec" \
    "$dumps/host_a.expected" "$dumps/host_b.expected"
}

scenario_slow_display() {
  # The host sends more than the display takes: 120 frames of noise at 60 per
  # second are about 500 KB/s, and the harness reads 285 KB/s through a small
  # receive buffer. TCP does not make the host drop anything: what the display
  # has not read yet waits in the host's send buffer, and the picture runs
  # late. The check is that every frame still arrives whole and in order. The
  # note says how late the display was when the host had finished.
  start_harness slow-display --transport tcp --slow 5
  local rc=0 done_ms closed_ms
  play slow-display "$dumps/noise.888.txt" -w 16 || rc=$?
  done_ms=$(date +%s%3N)
  wait_for_close slow-display
  closed_ms=$(date +%s%3N)
  stop_harness
  check slow-display "client ran to its end" test "$rc" -eq 0
  check slow-display "no damaged commands" expect_stat slow-display bad_chunks "==" 0
  check slow-display "frames" python3 -I "$here/compare.py" dropped "$out/slow-display.rec" "$dumps/noise.expected"
  say "  note the display was $((closed_ms - done_ms)) ms behind the host at the end"
}

scenario_split_response() {
  # The rule the platform must keep, shown by breaking it: the harness sends
  # the handshake's headers and body as two segments. The host reads the
  # headers alone, reports a "ZeDMD 0.0.0" on UDP without any error, and the
  # display, which is waiting on TCP, gets nothing.
  start_harness split-response --transport tcp --split-http
  play split-response "$dumps/frames.888.txt"
  sleep 0.3
  stop_harness
  check split-response "host assumes UDP and reports no error (why the response must be one segment)" \
    grep -m1 -o "ZeDMD 0.0.0 found: WiFi UDP, width=128, height=32" "$out/split-response.client.log"
  check split-response "so the display gets no connection" expect_stat split-response connections "==" 0
  check split-response "and no frames" expect_stat split-response frames "==" 0
}

# What a host does when the display restarts under it. These record the
# host's behaviour, which docs/pinball.md states as a limit. The harness is
# killed, which ends its connections the way a reboot does once the display
# is back; a display that is simply off is not reproduced here.
restart_under() {  # restart_under NAME TRANSPORT
  local name=$1 transport=$2
  start_harness "$name-before" --transport "$transport"
  play "$name" "$dumps/host_a.888.txt" &
  local client=$!
  sleep 2
  kill -KILL "$harness_pid" 2>/dev/null || true
  wait "$harness_pid" 2>/dev/null || true
  harness_pid=
  sleep 0.5
  start_harness "$name-after" --transport "$transport"
  wait "$client" || true
  sleep 0.3
  stop_harness
}

scenario_restart_tcp() {
  restart_under restart-tcp tcp
  check restart-tcp "TCP: the host does not connect again (documented limit)" \
    expect_stat restart-tcp-after connections "==" 0
  check restart-tcp "TCP: so nothing is shown until the game restarts" \
    expect_stat restart-tcp-after frames "==" 0
}

scenario_restart_udp() {
  restart_under restart-udp udp
  check restart-udp "UDP: frames arrive again by themselves" \
    expect_stat restart-udp-after frames ">" 0
  say "  $(python3 -I "$here/compare.py" final "$out/restart-udp-after.rec" "$dumps/host_a.expected")"
}

all_scenarios=(tcp-rgb tcp-rom udp-rgb dmdserver client-info two-hosts slow-display
               split-response restart-tcp restart-udp)

run_scenarios() {
  ip link set lo up
  rm -rf "${out:?}" && mkdir -p "$out"
  write_ini
  trap 'stop_upstream; stop_harness' EXIT
  local wanted=("$@") name
  [[ ${#wanted[@]} -gt 0 ]] || wanted=("${all_scenarios[@]}")
  for name in "${wanted[@]}"; do
    say "== $name"
    local before=$failures
    "scenario_${name//-/_}"
    [[ $failures -eq $before ]] && results+=("pass $name")
  done
  say
  say "== result"
  say "upstream: $(basename "$DMDUTIL_URL"), $(basename "$ZEDMD_URL")"
  printf '%s\n' "${results[@]}"
  if [[ $failures -gt 0 ]]; then
    say "FAILED: $failures check(s). Logs: $out"
    exit 1
  fi
  say "PASS. Logs: $out"
}

if [[ ${1:-} == --inside ]]; then
  shift
  run_scenarios "$@"
elif [[ ${1:-} == --build ]]; then
  build_harness
else
  for name in "$@"; do
    [[ " ${all_scenarios[*]} " == *" $name "* ]] || die "unknown scenario $name (have: ${all_scenarios[*]})"
  done
  prepare
  exec unshare -Urn "$0" --inside "$@"
fi
