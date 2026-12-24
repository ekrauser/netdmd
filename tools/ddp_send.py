#!/usr/bin/env python3
"""Send frames as DDP, with the packets of docs/protocols.md.

DDP (http://www.3waylabs.com/ddp/) over UDP port 4048:

  10-byte header  struct '!BBBBIH': flags, sequence, data type 0x01,
                  destination 0x01, byte offset, data length
  flags           0x40 (version 1), plus 0x01 (push) on the last packet
  sequence        counts 1 to 15 and round again, across frames
  data            at most 1440 bytes a packet

A frame is split into such packets, push on the last. With --rows the first
frame is sent whole and every later one only as that band of rows, addressed
by byte offset.

  ddp_send.py                                   colour bars, 128x32, once
  ddp_send.py --pattern moving                  an animation, until Ctrl-C
  ddp_send.py --width 64 --image face.png       a 64x32 frame
  ddp_send.py --pattern moving --rows 8:16      only rows 8 to 15 move

Python 3 standard library only. Needs netdmd_frames.py beside it.
"""

import argparse
import socket
import struct
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the repo

import netdmd_frames as nf  # noqa: E402

DDP_PORT = 4048
MAX_DATA = 1440      # bytes of pixel data a packet; whole pixels
VERSION_1 = 0x40     # flags: protocol version 1
PUSH = 0x01          # flags: show the buffer now
DATA_TYPE = 0x01
DESTINATION = 0x01   # the default output


class DdpPacketizer:
    """Turns a run of bytes at a byte offset into DDP packets."""

    def __init__(self):
        self.sequence = 0

    def packets(self, data, offset):
        """Yields the datagrams for `data` at `offset`; push on the last."""
        at = 0
        while at < len(data):
            chunk = data[at:at + MAX_DATA]
            self.sequence = self.sequence % 15 + 1  # 1..15; 0 means unused
            last = at + len(chunk) >= len(data)
            flags = VERSION_1 | (PUSH if last else 0)
            yield struct.pack("!BBBBIH", flags, self.sequence, DATA_TYPE,
                              DESTINATION, offset + at, len(chunk)) + chunk
            at += len(chunk)


def parse_rows(text, height):
    try:
        first, end = (int(v) for v in text.split(":"))
    except ValueError:
        raise nf.ToolError("--rows needs FIRST:END, for example 8:16")
    if not 0 <= first < end <= height:
        raise nf.ToolError("--rows %s does not fit a frame %d rows high"
                           % (text, height))
    return first, end


def main():
    parser = argparse.ArgumentParser(
        description="Send frames as DDP, as docs/protocols.md describes.")
    nf.add_common_arguments(parser, DDP_PORT)
    ddp = parser.add_argument_group("DDP")
    ddp.add_argument("--width", type=int, default=nf.WIDTH,
                     help="frame width in pixels (default 128)")
    ddp.add_argument("--height", type=int, default=nf.HEIGHT,
                     help="frame height in pixels (default 32)")
    ddp.add_argument("--rows", metavar="FIRST:END",
                     help="after the first frame, send only rows FIRST up to "
                          "but not including END of each frame")
    args = parser.parse_args()
    if args.width < 1 or args.height < 1:
        raise nf.ToolError("--width and --height must be 1 or more")
    rows = parse_rows(args.rows, args.height) if args.rows else None

    address = (args.host, nf.port_of(args, DDP_PORT))
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    packetizer = DdpPacketizer()
    recorder = nf.Recorder(args.record)
    row_bytes = args.width * 3
    # What a receiver that keeps its buffer between packets now holds.
    canvas = bytearray(args.width * args.height * 3)
    sent = packets = 0
    try:
        for index, frame in nf.frames(args, args.width, args.height):
            if rows and index > 0:
                start, end = rows[0] * row_bytes, rows[1] * row_bytes
            else:
                start, end = 0, len(frame)
            for packet in packetizer.packets(frame[start:end], start):
                sock.sendto(packet, address)
                packets += 1
            canvas[start:end] = frame[start:end]
            recorder.write(args.width, args.height, bytes(canvas))
            sent += 1
    finally:
        sock.close()
        print("sent %d frame%s in %d packets to %s:%d (DDP, %dx%d)"
              % (sent, "" if sent == 1 else "s", packets, address[0],
                 address[1], args.width, args.height))


if __name__ == "__main__":
    nf.run(main)
