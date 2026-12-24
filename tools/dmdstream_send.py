#!/usr/bin/env python3
"""Send frames as DMDStream, the frame protocol of libdmdutil's dmdserver.

Raw TCP, port 6789. Each frame is a 25-byte little-endian header and a
payload, as docs/protocols.md describes them:

  "DMDStream" and a zero byte   10 bytes
  version                       1 byte, 1
  mode                          int32: 2 is RGB24, 3 is RGB565
  width, height                 uint16 each
  buffered                      1 byte: keep the frame after a disconnect
  disconnectOthers              1 byte
  payload length                uint32
  payload                       RGB24: R, G, B a pixel, row by row
                                RGB565: one little-endian uint16 a pixel

One connection for the whole run.

  dmdstream_send.py --hold 5                    colour bars for five seconds
  dmdstream_send.py --pattern moving            an animation, until Ctrl-C
  dmdstream_send.py --image logo.png --fit --buffered

Python 3 standard library only. Needs netdmd_frames.py beside it.
"""

import argparse
import socket
import struct
import sys
import time

sys.dont_write_bytecode = True  # no __pycache__ in the repo

import netdmd_frames as nf  # noqa: E402

DMDSTREAM_PORT = 6789
HEADER = struct.Struct("<10sBiHHBBI")
assert HEADER.size == 25
MAGIC = b"DMDStream\0"
VERSION = 1
MODES = {"rgb24": 2, "rgb565": 3}


def to_rgb565(rgb):
    """R, G, B bytes to one little-endian 5-6-5 word a pixel."""
    words = [((rgb[i] >> 3) << 11) | ((rgb[i + 1] >> 2) << 5) | (rgb[i + 2] >> 3)
             for i in range(0, len(rgb), 3)]
    return struct.pack("<%dH" % len(words), *words)


def from_rgb565(payload):
    """What a 5-6-5 word holds, widened to 8 bits by repeating the top bits."""
    out = bytearray()
    for (word,) in struct.iter_unpack("<H", payload):
        r, g, b = word >> 11, (word >> 5) & 0x3F, word & 0x1F
        out += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4),
                      (b << 3) | (b >> 2)))
    return bytes(out)


def message(mode, width, height, payload, buffered, disconnect_others):
    return HEADER.pack(MAGIC, VERSION, MODES[mode], width, height,
                       1 if buffered else 0, 1 if disconnect_others else 0,
                       len(payload)) + payload


def main():
    parser = argparse.ArgumentParser(
        description="Send frames as DMDStream (libdmdutil dmdserver's frame "
                    "protocol) over TCP.")
    nf.add_common_arguments(parser, DMDSTREAM_PORT)
    dmd = parser.add_argument_group("DMDStream")
    dmd.add_argument("--mode", choices=sorted(MODES), default="rgb24",
                     help="pixel format of the payload (default rgb24)")
    dmd.add_argument("--width", type=int, default=nf.WIDTH,
                     help="frame width in pixels (default 128)")
    dmd.add_argument("--height", type=int, default=nf.HEIGHT,
                     help="frame height in pixels (default 32)")
    dmd.add_argument("--buffered", action="store_true",
                     help="set the buffered byte: the frame stays after the "
                          "connection closes")
    dmd.add_argument("--disconnect-others", action="store_true",
                     help="set the disconnectOthers byte")
    dmd.add_argument("--chunk", type=int, default=0, metavar="BYTES",
                     help="write the stream in pieces of this size")
    dmd.add_argument("--hold", type=float, default=0.0, metavar="SECONDS",
                     help="keep the connection open this long after the last "
                          "frame (default 0)")
    dmd.add_argument("--timeout", type=float, default=2.0, metavar="SECONDS",
                     help="how long connecting and sending may take "
                          "(default 2)")
    args = parser.parse_args()
    if not (1 <= args.width <= 65535 and 1 <= args.height <= 65535):
        raise nf.ToolError("--width and --height must be 1 to 65535")
    if args.chunk < 0 or args.hold < 0:
        raise nf.ToolError("--chunk and --hold cannot be negative")

    address = (args.host, nf.port_of(args, DMDSTREAM_PORT))
    recorder = nf.Recorder(args.record)
    sent = 0
    sock = None
    try:
        sock = socket.create_connection(address, timeout=args.timeout)
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for _, frame in nf.frames(args, args.width, args.height):
            payload = frame if args.mode == "rgb24" else to_rgb565(frame)
            data = message(args.mode, args.width, args.height, payload,
                           args.buffered, args.disconnect_others)
            if args.chunk:
                for at in range(0, len(data), args.chunk):
                    sock.sendall(data[at:at + args.chunk])
            else:
                sock.sendall(data)
            # Recorded as a display can show it: 5-6-5 loses the low bits.
            recorder.write(args.width, args.height,
                           frame if args.mode == "rgb24"
                           else from_rgb565(payload))
            sent += 1
        if args.hold:
            time.sleep(args.hold)
        # Close in order: say we are done, then read to the receiver's close.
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
        print("sent %d frame%s to %s:%d (DMDStream %s, %dx%d)"
              % (sent, "" if sent == 1 else "s", address[0], address[1],
                 args.mode, args.width, args.height))


if __name__ == "__main__":
    nf.run(main)
