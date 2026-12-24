#!/usr/bin/env bash
# Smoke test of the host simulator: build it, run it headless with a dump
# directory, send it known frames with the tools in this directory, and
# compare what it showed with what was sent. Exit status 0 only if everything
# matched.
#
#   tools/sim_smoke.sh                      build with pio, then test
#   NETDMD_SIM=/path/program tools/sim_smoke.sh    test that program, no build
#   KEEP=1 tools/sim_smoke.sh               keep the work directory
#   DDP_WIDTH=64 tools/sim_smoke.sh         the DDP sink is wired with a canvas
#                                           64 wide; DDP_ALIGN=left|centre|right
#                                           says where it sits (default centre)
#
# The DDP and DMDStream parts run when the simulator has listeners named
# "ddp" and "dmdstream" (src/sim/wiring.cpp), and are reported as skipped
# until then. docs/simulator.md, "Smoke test".
set -euo pipefail

# A program named relative to where this was called from stays findable.
if [ -n "${NETDMD_SIM:-}" ]; then
  NETDMD_SIM=$(realpath "$NETDMD_SIM")
fi
cd "$(dirname "$0")/.."
TOOLS=tools
WORK=$(mktemp -d "${TMPDIR:-/tmp}/netdmd-smoke.XXXXXX")
DUMP=$WORK/dump
SIM_PID=
STAGE="starting"
SKIPPED=0

finish() {
  local status=$?
  if [ -n "$SIM_PID" ]; then
    kill -TERM "$SIM_PID" 2>/dev/null || true
    wait "$SIM_PID" 2>/dev/null || true
  fi
  if [ "$status" -ne 0 ]; then
    echo "sim_smoke: FAIL in: $STAGE" >&2
    if [ -s "$WORK/sim.log" ]; then
      echo "--- simulator log ($WORK/sim.log), last lines" >&2
      tail -n 15 "$WORK/sim.log" >&2
    fi
    echo "work directory kept: $WORK" >&2
  elif [ -n "${KEEP:-}" ]; then
    echo "work directory kept: $WORK"
  else
    rm -rf "$WORK"
  fi
  exit "$status"
}
trap finish EXIT

stage() {
  STAGE=$*
  echo "-- $*"
}

die() {
  echo "MISMATCH: $*" >&2
  exit 1
}

# start_sim ARGS...: headless on loopback at $OFFSET, log in $WORK/sim.log.
# Returns once the simulator says it is ready; 1 if it stopped instead.
start_sim() {
  : >"$WORK/sim.log"
  "$SIM" --headless --bind 127.0.0.1 --port-offset "$OFFSET" "$@" \
    2>"$WORK/sim.log" &
  SIM_PID=$!
  local i
  for i in $(seq 200); do
    if grep -qx 'ready' "$WORK/sim.log"; then return 0; fi
    if ! kill -0 "$SIM_PID" 2>/dev/null; then
      wait "$SIM_PID" || true
      SIM_PID=
      return 1
    fi
    sleep 0.05
  done
  return 1
}

# stop_sim: SIGTERM, and the exit status in SIM_STATUS.
stop_sim() {
  kill -TERM "$SIM_PID"
  SIM_STATUS=0
  wait "$SIM_PID" || SIM_STATUS=$?
  SIM_PID=
}

# port_of PROTO NAME: the port from the simulator's "listening" line, or
# nothing if it has no such listener.
port_of() {
  awk -v proto="$1" -v name="$2" \
    '$1 == "listening" && $2 == proto && $4 == name { sub(/.*:/, "", $3); print $3 }' \
    "$WORK/sim.log"
}

shown() { python3 $TOOLS/sim_check.py count "$DUMP"; }
check() { python3 $TOOLS/sim_check.py "$@"; }

# expect_status WANT COMMAND...: the command must exit with that status.
expect_status() {
  local want=$1 got=0
  shift
  "$@" >"$WORK/out.txt" 2>&1 || got=$?
  if [ "$got" -ne "$want" ]; then
    cat "$WORK/out.txt" >&2
    die "exit status $got, expected $want: $*"
  fi
}

# ---------------------------------------------------------------- build

if [ -n "${NETDMD_SIM:-}" ]; then
  SIM=$NETDMD_SIM
else
  stage "build: pio run -e sim"
  pio run -e sim -s
  SIM=.pio/build/sim/program
fi
[ -x "$SIM" ] || die "$SIM is not a program"

stage "socket glue against mock sinks: $SIM --selftest"
"$SIM" --selftest

# -------------------------------------------------------- start headless

# now_ms starts 3 s before it wraps, so the wrap falls inside the first part.
CLOCK_START=$((4294967296 - 3000))
STREAM_TIMEOUT=1000

stage "start headless with a dump directory"
started=
for attempt in 1 2 3 4 5; do
  # Ports from 10000 + default up: unprivileged, and below the range the
  # kernel hands out to clients.
  OFFSET=$((10000 + RANDOM % 10000))
  rm -rf "$DUMP"
  if start_sim --dump "$DUMP" --stream-timeout "$STREAM_TIMEOUT" \
    --clock-start "$CLOCK_START"; then
    started=1
    break
  fi
  # A port of this offset was taken: try another. Anything else is a failure.
  grep -q 'cannot listen' "$WORK/sim.log" || break
done
[ -n "$started" ] || die "the simulator did not start"
RAW_UDP=$(port_of udp raw)
RAW_TCP=$(port_of tcp raw)
[ -n "$RAW_UDP" ] && [ -n "$RAW_TCP" ] || die "no raw listeners in the log"
echo "   ports: offset $OFFSET, raw udp $RAW_UDP, raw tcp $RAW_TCP"

# ---------------------------------------------------------------- raw UDP

stage "raw UDP: 80 moving frames at 20 a second, across the wrap of now_ms"
mark=$(shown)
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern moving --count 80 \
  --fps 20 --ack --record "$WORK/sent/udp-wrap"
check frames "$DUMP" --after "$mark" --expect "$WORK/sent/udp-wrap" --spans-wrap

stage "stream timeout: the display falls back by itself after $STREAM_TIMEOUT ms"
check fallback "$DUMP" --min-ms "$STREAM_TIMEOUT" --max-ms $((STREAM_TIMEOUT + 2000))

stage "raw UDP: colour bars, 8 noise frames unpaced, 16 moving frames unacknowledged"
mark=$(shown)
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern bars --ack \
  --record "$WORK/sent/udp-mixed"
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern noise --count 8 --fps 0 \
  --ack --record "$WORK/sent/udp-mixed"
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern moving --count 16 \
  --fps 100 --record "$WORK/sent/udp-mixed"
check frames "$DUMP" --after "$mark" --expect "$WORK/sent/udp-mixed"

stage "raw UDP: a datagram of the wrong length is refused and not shown"
mark=$(shown)
python3 - "$RAW_UDP" <<'EOF'
import socket, sys
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(2)
s.connect(("127.0.0.1", int(sys.argv[1])))
s.send(bytes(12287))
answer = s.recv(200)
if not answer.startswith(b"bad length 12287"):
    sys.exit("MISMATCH: a 12287-byte datagram was answered %r" % answer)
EOF
# The next frame shown must be this good one, not the short one.
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern noise --seed 9 --ack \
  --record "$WORK/sent/udp-after-bad"
check frames "$DUMP" --after "$mark" --expect "$WORK/sent/udp-after-bad"

# ---------------------------------------------------------------- raw TCP

stage "raw TCP: 6 frames written in 1000-byte pieces"
mark=$(shown)
python3 $TOOLS/send_raw.py --tcp --port "$RAW_TCP" --pattern noise --seed 2 \
  --count 6 --fps 0 --chunk 1000 --ack --record "$WORK/sent/tcp-pieces"
check frames "$DUMP" --after "$mark" --expect "$WORK/sent/tcp-pieces"

stage "raw TCP: closing the connection releases the display at once"
check fallback "$DUMP" --max-ms $((STREAM_TIMEOUT / 2))

stage "raw TCP: 50 frames in one unpaced burst, every one shown"
mark=$(shown)
python3 $TOOLS/send_raw.py --tcp --port "$RAW_TCP" --pattern noise --seed 3 \
  --count 50 --fps 0 --record "$WORK/sent/tcp-burst"
check frames "$DUMP" --after "$mark" --expect "$WORK/sent/tcp-burst"

stage "raw TCP: a third connection at once is refused"
python3 - "$RAW_TCP" <<'EOF'
import socket, sys
address = ("127.0.0.1", int(sys.argv[1]))
held = [socket.create_connection(address, timeout=2) for _ in range(2)]
third = socket.create_connection(address, timeout=2)
try:
    data = third.recv(16)
except ConnectionResetError:
    data = b""
if data:
    sys.exit("MISMATCH: the third connection was served: %r" % data)
for s in held + [third]:
    s.close()
EOF

stage "raw TCP: a connection without a frame leaves a UDP stream alone"
mark=$(shown)
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern noise --seed 6 --ack \
  --record "$WORK/sent/udp-kept"
python3 - "$RAW_TCP" <<'EOF'
import socket, sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=2)
s.shutdown(socket.SHUT_WR)
s.recv(16)  # to the simulator's close: it has seen the connection end
s.close()
EOF
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern noise --seed 7 --ack \
  --record "$WORK/sent/udp-kept"
# Both frames, with nothing shown between them.
check frames "$DUMP" --after "$mark" --expect "$WORK/sent/udp-kept"

# ------------------------------------------- the real sinks, once wired in

DDP=$(port_of udp ddp)
DDP_WIDTH=${DDP_WIDTH:-128}
DDP_ALIGN=${DDP_ALIGN:-centre}
if [ -n "$DDP" ]; then
  # Frames as wide as the canvas the sink was given. A mismatch here with
  # everything before it passing most likely means that width is another.
  stage "DDP: 8 full ${DDP_WIDTH}x32 frames (DDP_WIDTH, DDP_ALIGN=$DDP_ALIGN)"
  mark=$(shown)
  python3 $TOOLS/ddp_send.py --port "$DDP" --width "$DDP_WIDTH" \
    --pattern noise --seed 4 --count 8 --fps 50 --record "$WORK/sent/ddp-full"
  check frames "$DUMP" --after "$mark" --expect "$WORK/sent/ddp-full" \
    --align "$DDP_ALIGN"

  stage "DDP: a band of rows changes, the rest of the frame is kept"
  mark=$(shown)
  python3 $TOOLS/ddp_send.py --port "$DDP" --width "$DDP_WIDTH" \
    --pattern moving --count 6 --fps 50 --rows 8:24 \
    --record "$WORK/sent/ddp-rows"
  check frames "$DUMP" --after "$mark" --expect "$WORK/sent/ddp-rows" \
    --align "$DDP_ALIGN"
else
  echo "-- SKIPPED: DDP, the simulator has no listener named ddp yet"
  SKIPPED=$((SKIPPED + 1))
fi

DMDSTREAM=$(port_of tcp dmdstream)
if [ -n "$DMDSTREAM" ]; then
  stage "DMDStream: 8 RGB24 frames written in 777-byte pieces"
  mark=$(shown)
  python3 $TOOLS/dmdstream_send.py --port "$DMDSTREAM" --pattern noise --seed 5 \
    --count 8 --fps 0 --chunk 777 --record "$WORK/sent/dmdstream"
  check frames "$DUMP" --after "$mark" --expect "$WORK/sent/dmdstream"
else
  echo "-- SKIPPED: DMDStream, the simulator has no listener named dmdstream yet"
  SKIPPED=$((SKIPPED + 1))
fi

# ------------------------------------------------------------------- stop

stage "stop: exit status 0, as many stream frames shown as were sent"
stop_sim
[ "$SIM_STATUS" -eq 0 ] || die "the simulator exited with status $SIM_STATUS"
if grep -q '^error' "$WORK/sim.log"; then
  die "the simulator logged an error"
fi
sent=$(find "$WORK/sent" -name 'sent-*.ppm' | wc -l)
shown_stream=$(find "$DUMP" -name 'frame-*-stream.ppm' | wc -l)
[ "$sent" -eq "$shown_stream" ] ||
  die "$sent frames were sent, $shown_stream stream frames were shown"
echo "   $sent frames sent, $shown_stream shown"

# ------------------------------------------------------------ exit status

stage "exit status: 2 bad command line, 1 runtime error, 0 after --duration"
expect_status 2 "$SIM" --no-such-option
expect_status 2 "$SIM" --headless --duration 0 --bind 127.0.0.1 \
  --port-offset "$OFFSET" --port nosuchlistener=1
expect_status 2 "$SIM" --headless --duration 0 --bind localhost
expect_status 2 "$SIM" --headless --duration 0 --bind 127.0.0.1 \
  --port-offset 60000
expect_status 2 "$SIM" --headless --duration 0x10 --bind 127.0.0.1 \
  --port-offset "$OFFSET"
# The dump directory of the run above is in use.
expect_status 1 "$SIM" --headless --duration 0 --bind 127.0.0.1 \
  --port-offset "$OFFSET" --dump "$DUMP"
# A second simulator on the same ports.
start_sim || die "the simulator did not start again"
expect_status 1 "$SIM" --headless --duration 0 --bind 127.0.0.1 \
  --port-offset "$OFFSET"
grep -q 'cannot listen' "$WORK/out.txt" || die "no 'cannot listen' in the error"
if grep -qx 'ready' "$WORK/out.txt"; then
  die "the simulator said ready without its ports"
fi
stop_sim
expect_status 0 "$SIM" --headless --duration 0.2 --bind 127.0.0.1 \
  --port-offset "$OFFSET" --quiet

stage "runtime error: a dump that cannot be written stops the simulator, status 1"
start_sim --dump "$WORK/dump-lost" || die "the simulator did not start again"
rm -rf "$WORK/dump-lost"
python3 $TOOLS/send_raw.py --port "$RAW_UDP" --pattern bars >/dev/null
for i in $(seq 100); do
  kill -0 "$SIM_PID" 2>/dev/null || break
  sleep 0.05
done
if kill -0 "$SIM_PID" 2>/dev/null; then
  die "the simulator kept running after its dump failed"
fi
SIM_STATUS=0
wait "$SIM_PID" || SIM_STATUS=$?
SIM_PID=
[ "$SIM_STATUS" -eq 1 ] || die "exit status $SIM_STATUS after a failed dump, expected 1"
grep -q '^error: dump' "$WORK/sim.log" || die "no dump error in the log"

# ---------------------------------------------------------------- terminal

stage "terminal: picture drawn right and redrawn in place (pseudo-terminal)"
check terminal "$SIM" --port-offset "$OFFSET"

STAGE="done"
if [ "$SKIPPED" -gt 0 ]; then
  echo "sim_smoke: PASS ($SKIPPED parts skipped: sinks not wired in yet)"
else
  echo "sim_smoke: PASS"
fi
