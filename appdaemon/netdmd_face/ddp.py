"""Sends frames to the display as DDP (docs/protocols.md): UDP, 1440 bytes of
picture a packet, the last one marked to show the whole."""
import socket
import struct

MAX_DATA = 1440             # a multiple of 3: whole pixels


class Sender:
    def __init__(self, ip, port=4048):
        self._addr = (ip, port)
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._seq = 0

    def retarget(self, ip):
        """Send to another address from the next packet on."""
        self._addr = (ip, self._addr[1])

    def send(self, frame):
        for at in range(0, len(frame), MAX_DATA):
            part = frame[at:at + MAX_DATA]
            self._seq = self._seq % 15 + 1        # 1..15; 0 means unused
            flags = 0x40 | (at + len(part) >= len(frame))
            self._sock.sendto(struct.pack("!BBBBIH", flags, self._seq, 1, 1, at, len(part)) + part,
                              self._addr)

    def close(self):
        self._sock.close()
