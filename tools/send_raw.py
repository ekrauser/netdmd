#!/usr/bin/env python3
"""Send frames to the simulator's raw test port.

The raw port is a test aid of the simulator (src/sim/raw_sink.h), not a
netdmd protocol; the board does not have it. 12288 bytes are one 128x32 RGB
frame: one UDP datagram, or with --tcp the next 12288 bytes of the stream.
The simulator answers each frame with "ok", after it has shown it.

  send_raw.py                                   colour bars, once
  send_raw.py --pattern moving                  an animation, until Ctrl-C
  send_raw.py --image logo.png --fit --count 100 --fps 10
  send_raw.py --tcp --pattern noise --count 20 --ack

Python 3 standard library only. Needs netdmd_frames.py beside it.
"""

import argparse
import select
import socket
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the repo

import netdmd_frames as nf  # noqa: E402

RAW_PORT = nf.RAW_PORT


def read_answer(sock, tcp):
    """One answer of the raw sink: a line of text."""
    if not tcp:
        return sock.recv(2048)
    line = b""
    while not line.endswith(b"\n"):
        byte = sock.recv(1)
        if not byte:
            raise nf.ToolError("the simulator closed the connection")
        line += byte
    return line


def discard_answers(sock):
    """Without --ack the answers are not wanted, and must not pile up."""
    # select, because recv() on a socket with a timeout waits even when asked
    # not to.
    while select.select([sock], [], [], 0)[0]:
        if not sock.recv(65536):
            break


def main():
    parser = argparse.ArgumentParser(
        description="Send 128x32 RGB frames to the simulator's raw test port "
                    "(a test aid, not a netdmd protocol).")
    nf.add_common_arguments(parser, RAW_PORT)
    raw = parser.add_argument_group("raw port")
    raw.add_argument("--tcp", action="store_true",
                     help="send over TCP, one connection for the run, instead "
                          "of one UDP datagram a frame")
    raw.add_argument("--chunk", type=int, default=0, metavar="BYTES",
                     help="with --tcp: write the stream in pieces of this size")
    raw.add_argument("--ack", action="store_true",
                     help="wait for the simulator's 'ok' after each frame and "
                          "fail without it")
    raw.add_argument("--timeout", type=float, default=2.0, metavar="SECONDS",
                     help="how long --ack and connecting wait (default 2)")
    args = parser.parse_args()
    if args.chunk < 0 or (args.chunk and not args.tcp):
        raise nf.ToolError("--chunk needs --tcp and a size above 0")

    address = (args.host, nf.port_of(args, RAW_PORT))
    recorder = nf.Recorder(args.record)
    sent = 0
    sock = None
    try:
        if args.tcp:
            sock = socket.create_connection(address, timeout=args.timeout)
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        else:
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            # Connected, so only the simulator's answers are read, and
            # "nothing is listening there" comes back as an error.
            sock.connect(address)
            sock.settimeout(args.timeout)

        for _, frame in nf.frames(args):
            if args.tcp and args.chunk:
                for at in range(0, len(frame), args.chunk):
                    sock.sendall(frame[at:at + args.chunk])
            elif args.tcp:
                sock.sendall(frame)
            else:
                sock.send(frame)
            if args.ack:
                try:
                    answer = read_answer(sock, args.tcp)
                except socket.timeout:
                    raise nf.ToolError("frame %d: no answer within %g s"
                                       % (sent + 1, args.timeout))
                if answer != b"ok\n":
                    raise nf.ToolError("frame %d: the simulator answered %r"
                                       % (sent + 1, answer))
            else:
                discard_answers(sock)
            recorder.write(nf.WIDTH, nf.HEIGHT, frame)
            sent += 1

        if args.tcp:
            # Close in order: say we are done, then read to the simulator's
            # close, so nothing sent is cut off by a reset.
            sock.shutdown(socket.SHUT_WR)
            try:
                while sock.recv(65536):
                    pass
            except OSError:
                pass
    except ConnectionRefusedError:
        raise nf.ToolError("nothing is listening on %s:%d" % address)
    finally:
        if sock is not None:
            sock.close()
        print("sent %d frame%s to %s:%d (raw %s)"
              % (sent, "" if sent == 1 else "s", address[0], address[1],
                 "TCP" if args.tcp else "UDP"))


if __name__ == "__main__":
    nf.run(main)
