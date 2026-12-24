#!/usr/bin/env python3
"""Compare what the simulator showed with what was sent. Used by
tools/sim_smoke.sh; each check is also usable by hand.

  sim_check.py count DUMP
      How many frames the dump holds so far.

  sim_check.py frames DUMP --expect DIR [--after N] [--align WHERE]
      The frames a sender recorded with --record DIR must have been shown,
      in order, unchanged and with nothing between them. Looks past entry N
      of the dump and past what the display showed before the first of them.
      Recorded frames narrower than the display are expected on black, in
      the centre unless --align says left or right.

  sim_check.py fallback DUMP [--min-ms A] [--max-ms B]
      After the last stream frame the display must have gone back to idle
      (or black), within that time.

  sim_check.py terminal SIM --port-offset N
      Runs the simulator SIM on a pseudo-terminal with that port offset,
      sends it frames on the raw port and checks that the picture is drawn
      right and redrawn in place.

DUMP is a directory written by the simulator's --dump. Exit status 0 when the
check holds, 1 when it does not. Python 3 standard library only.
"""

import argparse
import fcntl
import glob
import os
import pty
import re
import signal
import socket
import struct
import subprocess
import sys
import termios
import threading
import time

sys.dont_write_bytecode = True  # no __pycache__ in the repo

import netdmd_frames as nf  # noqa: E402

WRAP = 1 << 32


class Mismatch(Exception):
    """The check does not hold."""


# ----------------------------------------------------------------- the dump

class Entry:
    def __init__(self, line):
        seq, now_ms, self.source, self.file = line.split("\t")
        self.seq = int(seq)
        self.now_ms = int(now_ms)


def read_index(dump):
    """The complete lines of index.tsv. A line the simulator is still writing
    (no newline yet) is left for the next read."""
    path = os.path.join(dump, "index.tsv")
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as e:
        raise Mismatch("%s: %s" % (path, e.strerror))
    lines = data.decode("ascii", "replace").split("\n")[1:-1]
    return [Entry(line) for line in lines]


def wait_for(dump, enough, timeout):
    """Reads the index until enough(entries) or the time is up."""
    until = time.monotonic() + timeout
    while True:
        entries = read_index(dump)
        if enough(entries) or time.monotonic() > until:
            return entries
        time.sleep(0.02)


def first_difference(want, have, width):
    """Describes where two frames of the same size first differ."""
    pixels = [p for p in range(len(want) // 3)
              if want[p * 3:p * 3 + 3] != have[p * 3:p * 3 + 3]]
    p = pixels[0]
    return ("%d of %d pixels differ, the first at x=%d y=%d: sent %s, shown %s"
            % (len(pixels), len(want) // 3, p % width, p // width,
               tuple(want[p * 3:p * 3 + 3]), tuple(have[p * 3:p * 3 + 3])))


def placed(rgb, width, height, onto_width, align):
    """A frame narrower than the display, as the display shows it: on black,
    at the left, in the centre or at the right."""
    x0 = {"left": 0, "centre": (onto_width - width) // 2,
          "right": onto_width - width}[align]
    out = bytearray(onto_width * height * 3)
    for y in range(height):
        at = (y * onto_width + x0) * 3
        out[at:at + width * 3] = rgb[y * width * 3:(y + 1) * width * 3]
    return bytes(out)


def cmd_count(args):
    print(len(read_index(args.dump)))


def cmd_frames(args):
    expected = sorted(glob.glob(os.path.join(args.expect, "sent-*.ppm")))
    if not expected:
        raise Mismatch("no sent-*.ppm in %s: nothing was recorded"
                       % args.expect)

    def start_of(entries):
        """Index of the first entry of the wanted source after --after."""
        for i in range(args.after, len(entries)):
            if entries[i].source == args.source:
                return i
        return None

    def enough(entries):
        start = start_of(entries)
        return start is not None and len(entries) >= start + len(expected)

    entries = wait_for(args.dump, enough, args.timeout)
    start = start_of(entries)
    shown = entries[start:start + len(expected)] if start is not None else []
    if len(shown) < len(expected):
        raise Mismatch("%d frames were sent, %d were shown within %g s"
                       % (len(expected), len(shown), args.timeout))
    for number, (path, entry) in enumerate(zip(expected, shown), 1):
        where = ("frame %d of %d (dump entry %d, %s)"
                 % (number, len(expected), entry.seq, entry.file))
        if entry.source != args.source:
            raise Mismatch("%s: the display showed '%s' in the middle of the "
                           "%s frames" % (where, entry.source, args.source))
        want_w, want_h, want = nf.read_ppm(path)
        have_w, have_h, have = nf.read_ppm(os.path.join(args.dump, entry.file))
        if want_w < have_w and want_h == have_h:
            want = placed(want, want_w, want_h, have_w, args.align)
            want_w = have_w
        if (want_w, want_h) != (have_w, have_h):
            raise Mismatch("%s: sent %dx%d, shown %dx%d"
                           % (where, want_w, want_h, have_w, have_h))
        if want != have:
            raise Mismatch("%s: %s" % (where,
                                       first_difference(want, have, want_w)))
    if args.spans_wrap:
        first, last = shown[0].now_ms, shown[-1].now_ms
        if not (first >= WRAP // 2 > last):
            raise Mismatch(
                "now_ms did not wrap between the first and the last of these "
                "frames (%d to %d): the frames started too late or ended too "
                "early for the --clock-start in use" % (first, last))
    print("ok: %d frame%s shown as sent%s"
          % (len(expected), "" if len(expected) == 1 else "s",
             ", across the wrap of now_ms" if args.spans_wrap else ""))


def cmd_fallback(args):
    def last_stream(entries):
        for i in range(len(entries) - 1, -1, -1):
            if entries[i].source == "stream":
                return i
        return None

    def enough(entries):
        last = last_stream(entries)
        return last is not None and last + 1 < len(entries)

    entries = wait_for(args.dump, enough, args.timeout)
    last = last_stream(entries)
    if last is None:
        raise Mismatch("the dump holds no stream frame")
    if last + 1 >= len(entries):
        raise Mismatch("the display still shows the stream %g s after its "
                       "last frame" % args.timeout)
    after = entries[last + 1]
    if after.source not in ("idle", "black"):
        raise Mismatch("after the stream the display showed '%s'"
                       % after.source)
    waited = (after.now_ms - entries[last].now_ms) % WRAP
    if waited < args.min_ms or waited > args.max_ms:
        raise Mismatch("the display fell back to %s after %d ms; expected "
                       "%d to %d ms" % (after.source, waited, args.min_ms,
                                        args.max_ms))
    print("ok: the display fell back to %s %d ms after the last stream frame"
          % (after.source, waited))


# ------------------------------------------------------------ the terminal

class Screen:
    """Just enough of a terminal to see what the simulator's picture looks
    like after everything it wrote: cursor up, carriage return, line feed,
    erase to end of line, 24-bit colours, and the right edge of the window
    with auto-wrap on or off. The rows are not limited, so scrolling shows as
    rows that were left behind."""

    def __init__(self, cols):
        self.cols = cols
        self.row = self.col = 0
        self.fg = self.bg = None
        self.wrap = True
        self.wrap_next = False  # a character was put on the last column
        self.cells = {}  # (row, col) -> (char, fg, bg)

    def feed(self, text):
        token = re.compile(r"\x1b\[([0-9;?]*)([A-Za-z])|\r|\n|.", re.S)
        for m in token.finditer(text):
            piece = m.group(0)
            if piece == "\r":
                self.col = 0
                self.wrap_next = False
            elif piece == "\n":
                self.row += 1
                self.wrap_next = False
            elif m.group(2):
                self.control(m.group(1), m.group(2))
            else:
                self.put(piece)

    def put(self, char):
        if self.wrap_next and self.wrap:
            self.row += 1
            self.col = 0
        self.wrap_next = False
        self.cells[(self.row, self.col)] = (char, self.fg, self.bg)
        if self.col < self.cols - 1:
            self.col += 1
        else:
            # The cursor stays on the last column. With auto-wrap the next
            # character starts a new line; without, it overwrites this one.
            self.wrap_next = True

    def control(self, params, final):
        if params.startswith("?"):
            if params == "?7":
                self.wrap = final == "h"
            return  # other private modes: synchronised update
        numbers = [int(v) if v else 0 for v in params.split(";")]
        if final == "A":
            self.row -= numbers[0] or 1
            self.wrap_next = False
            if self.row < 0:
                raise Mismatch("the cursor was moved above the first line "
                               "that was written")
        elif final == "K":
            # From the cursor on, the cell under the cursor included.
            for key in [k for k in self.cells
                        if k[0] == self.row and k[1] >= self.col]:
                del self.cells[key]
        elif final == "m":
            i = 0
            while i < len(numbers):
                if numbers[i] == 0:
                    self.fg = self.bg = None
                elif numbers[i] in (38, 48) and numbers[i + 1:i + 2] == [2]:
                    colour = tuple(numbers[i + 2:i + 5])
                    if numbers[i] == 38:
                        self.fg = colour
                    else:
                        self.bg = colour
                    i += 4
                i += 1

    def line(self, row):
        cols = [c for (r, c) in self.cells if r == row]
        return "".join(self.cells.get((row, c), (" ",))[0]
                       for c in range(max(cols) + 1)) if cols else ""

    def rows(self):
        return sorted({r for (r, _) in self.cells})


BLOCK = "\u2580"  # upper half block


def run_on_terminal(sim, offset, cols, rows, quiet):
    """Runs the simulator on a pseudo-terminal of that size, shows it frames
    on the raw port, stops it. Returns everything it wrote, its exit status,
    and the checkpoints: (bytes written by then, frame on show by then)."""
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    port = nf.RAW_PORT + offset
    command = [sim, "--bind", "127.0.0.1", "--port-offset", str(offset)]
    if quiet:
        command.append("--quiet")
    proc = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave,
                            close_fds=True)
    os.close(slave)

    written = bytearray()

    def read_all():
        while True:
            try:
                data = os.read(master, 65536)
            except OSError:  # EIO: the simulator closed the terminal
                return
            if not data:
                return
            written.extend(data)

    reader = threading.Thread(target=read_all, daemon=True)
    reader.start()
    checkpoints = []

    def checkpoint(frame):
        # Longer than the redraw interval, so the frame is drawn, and long
        # enough for the reader to have all of it.
        time.sleep(0.12)
        checkpoints.append((len(written), frame))

    try:
        until = time.monotonic() + 5
        while BLOCK.encode() not in written:
            if time.monotonic() > until or proc.poll() is not None:
                raise Mismatch("no picture appeared on the terminal")
            time.sleep(0.02)

        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.settimeout(2)
        sock.connect(("127.0.0.1", port))
        # Random pixels twice, so every cell changes. The bars: runs of one
        # colour within a line. One colour: a run that goes on over the line
        # ends.
        frames = [nf.noise(nf.WIDTH, nf.HEIGHT, 11, 0),
                  nf.noise(nf.WIDTH, nf.HEIGHT, 11, 1),
                  nf.bars(nf.WIDTH, nf.HEIGHT),
                  nf.solid(nf.WIDTH, nf.HEIGHT, (10, 200, 30))]
        for frame in frames:
            sock.send(frame)
            if sock.recv(64) != b"ok\n":
                raise Mismatch("the raw port did not answer ok")
            checkpoint(frame)
        # A log line with no frame after it (the raw port warns about a
        # datagram of the wrong length): the picture must be whole below it.
        sock.send(bytes(100))
        if not sock.recv(64).startswith(b"bad length"):
            raise Mismatch("the raw port took a 100-byte datagram")
        checkpoint(frames[-1])
        sock.close()
    finally:
        if proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
        try:
            status = proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            raise Mismatch("the simulator did not stop on SIGTERM")
        reader.join(timeout=2)
        os.close(master)
    return bytes(written), status, checkpoints


WARNING = "warning: raw: datagram of 100 bytes ignored"


def check_picture(screen, frame, cols, rows, quiet, warned, what):
    """The screen holds one whole picture of `frame`, its caption under it
    and the log lines above it."""
    shown_cols = min(nf.WIDTH, cols)
    shown_rows = min(nf.HEIGHT // 2, rows - 2)
    picture = [r for r in screen.rows() if BLOCK in screen.line(r)]
    # Redrawn in place: one picture on the screen, not one a frame.
    if len(picture) != shown_rows or picture != list(
            range(picture[0], picture[0] + shown_rows)):
        raise Mismatch("%s: %d picture lines are on the screen, expected %d "
                       "together" % (what, len(picture), shown_rows))
    for ty, r in enumerate(picture):
        if screen.line(r) != BLOCK * shown_cols:
            raise Mismatch("%s: picture line %d is not %d blocks wide"
                           % (what, ty, shown_cols))
        for x in range(shown_cols):
            _, fg, bg = screen.cells[(r, x)]
            top = tuple(frame[(ty * 2 * nf.WIDTH + x) * 3:][:3])
            bottom = tuple(frame[((ty * 2 + 1) * nf.WIDTH + x) * 3:][:3])
            if (fg, bg) != (top, bottom):
                raise Mismatch("%s: cell x=%d line %d shows %s over %s, the "
                               "frame has %s over %s"
                               % (what, x, ty, fg, bg, top, bottom))
    caption = screen.line(picture[-1] + 1)
    if "netdmd sim" not in caption or "stream" not in caption:
        raise Mismatch("%s: the caption under the picture reads %r"
                       % (what, caption))
    small = shown_cols < nf.WIDTH or shown_rows < nf.HEIGHT // 2
    if small != ("window too small" in caption):
        raise Mismatch("%s: the caption reads %r" % (what, caption))
    # Log lines scroll above the picture and stay whole.
    above = [screen.line(r) for r in screen.rows() if r < picture[0]]
    wanted = [] if quiet else ["ready", "display: idle", "display: stream"]
    if warned:
        wanted.append(WARNING + ", a frame is %d" % nf.FRAME_BYTES)
    for line in wanted:
        if line not in above:
            raise Mismatch("%s: log line %r is not above the picture: %r"
                           % (what, line, above))
    if quiet and len(above) != len(wanted):
        raise Mismatch("%s: lines above the picture: %r" % (what, above))


def check_terminal(sim, offset, cols, rows, quiet):
    written, status, checkpoints = run_on_terminal(sim, offset, cols, rows,
                                                   quiet)
    what = "terminal %dx%d%s" % (cols, rows, ", --quiet" if quiet else "")
    if status != 0:
        raise Mismatch("%s: exit status %d" % (what, status))
    draws = written.count(b"\x1b[?2026h")
    if draws < len(checkpoints):
        raise Mismatch("%s: %d redraws for the idle picture, %d frames and a "
                       "log line" % (what, draws, len(checkpoints) - 1))
    screen = Screen(cols)
    done = 0
    for number, (upto, frame) in enumerate(checkpoints, 1):
        screen.feed(written[done:upto].decode("utf-8", "replace"))
        done = upto
        last = number == len(checkpoints)
        check_picture(screen, frame, cols, rows, quiet, last,
                      "%s, %s" % (what, "after the log line" if last
                                  else "frame %d" % number))
    return draws


def check_held_terminal(sim, offset):
    """A terminal that stops taking output (as after Ctrl-S) must not keep
    the simulator from stopping on SIGTERM."""
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 140, 0, 0))
    port = nf.RAW_PORT + offset
    proc = subprocess.Popen(
        [sim, "--bind", "127.0.0.1", "--port-offset", str(offset)],
        stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    try:
        # Nobody reads the terminal: its buffer fills and the simulator's
        # next write blocks. Seen from here: a frame goes unanswered.
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.settimeout(0.5)
        sock.connect(("127.0.0.1", port))
        blocked = False
        for i in range(100):
            try:
                sock.send(nf.noise(nf.WIDTH, nf.HEIGHT, 12, i))
                sock.recv(64)
            except ConnectionRefusedError:
                time.sleep(0.05)  # not listening yet
            except socket.timeout:
                blocked = True
                break
            time.sleep(0.04)
        sock.close()
        if not blocked:
            raise Mismatch("held terminal: the simulator never blocked on it")
        proc.send_signal(signal.SIGTERM)
        try:
            status = proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            raise Mismatch("held terminal: the simulator did not stop on "
                           "SIGTERM")
        if status != 0:
            raise Mismatch("held terminal: exit status %d" % status)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)


def cmd_terminal(args):
    # A window with room to spare; one exactly as wide as the picture; one
    # too small for it.
    for cols, rows, quiet in ((140, 40, True), (140, 40, False),
                              (128, 20, True), (100, 12, True)):
        draws = check_terminal(args.sim, args.port_offset, cols, rows, quiet)
        print("ok: terminal %dx%d%s: 4 frames drawn right, %d redraws in "
              "place" % (cols, rows,
                         " --quiet" if quiet else " with log lines", draws))
    check_held_terminal(args.sim, args.port_offset)
    print("ok: terminal that holds its output: stopped on SIGTERM all the same")


def main():
    parser = argparse.ArgumentParser(
        description="Compare what the simulator showed with what was sent.")
    commands = parser.add_subparsers(dest="command", required=True)

    count = commands.add_parser("count", help="frames in the dump so far")
    count.add_argument("dump")
    count.set_defaults(run=cmd_count)

    frames = commands.add_parser(
        "frames", help="recorded frames were shown, in order, unchanged")
    frames.add_argument("dump")
    frames.add_argument("--expect", required=True, metavar="DIR",
                        help="a sender's --record directory")
    frames.add_argument("--after", type=int, default=0, metavar="N",
                        help="look only past the first N entries of the dump")
    frames.add_argument("--source", default="stream",
                        choices=("idle", "stream", "pinball"),
                        help="the source the frames are shown as "
                             "(default stream)")
    frames.add_argument("--timeout", type=float, default=5.0,
                        help="seconds to wait for the frames (default 5)")
    frames.add_argument("--align", default="centre",
                        choices=("left", "centre", "right"),
                        help="where recorded frames narrower than the display "
                             "are expected on it, the rest black "
                             "(default centre)")
    frames.add_argument("--spans-wrap", action="store_true",
                        help="also require that now_ms wrapped between the "
                             "first and the last of them")
    frames.set_defaults(run=cmd_frames)

    fallback = commands.add_parser(
        "fallback", help="the display left the stream after its last frame")
    fallback.add_argument("dump")
    fallback.add_argument("--min-ms", type=int, default=0)
    fallback.add_argument("--max-ms", type=int, default=WRAP - 1)
    fallback.add_argument("--timeout", type=float, default=15.0,
                          help="seconds to wait for it (default 15)")
    fallback.set_defaults(run=cmd_fallback)

    terminal = commands.add_parser(
        "terminal", help="the terminal picture is right and redrawn in place")
    terminal.add_argument("sim", help="the simulator program")
    terminal.add_argument("--port-offset", type=int, required=True,
                          metavar="N",
                          help="the --port-offset to run the simulator with; "
                               "its ports must be free")
    terminal.set_defaults(run=cmd_terminal)

    args = parser.parse_args()
    try:
        args.run(args)
    except Mismatch as e:
        sys.exit("MISMATCH: %s" % e)
    except nf.ToolError as e:
        sys.exit("sim_check.py: error: %s" % e)


if __name__ == "__main__":
    main()
