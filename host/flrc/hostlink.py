"""HostLink frame codec: COBS(type | seq | payload | crc32 LE) + 0x00."""
import struct
import zlib

DATA, CREDIT, CMD, RESP, STATS, LOG, HELLO = range(1, 8)
MAX_PAYLOAD = 2048
_MAX_RAW = MAX_PAYLOAD + 6
_MAX_WIRE = _MAX_RAW + _MAX_RAW // 254 + 2


def cobs_encode(data: bytes) -> bytes:
    out = bytearray(b"\x00")
    code_pos, code = 0, 1
    for b in data:
        if b == 0:
            out[code_pos] = code
            code_pos, code = len(out), 1
            out.append(0)
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_pos] = code
                code_pos, code = len(out), 1
                out.append(0)
    out[code_pos] = code
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        code = data[i]
        i += 1
        if code == 0 or i + code - 1 > n:
            raise ValueError("bad cobs")
        block = data[i:i + code - 1]
        if 0 in block:
            raise ValueError("bad cobs")
        out += block
        i += code - 1
        if code != 0xFF and i < n:
            out.append(0)
    return bytes(out)


def encode(ftype: int, seq: int, payload: bytes) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload too long")
    raw = bytes([ftype & 0xFF, seq & 0xFF]) + bytes(payload)
    raw += struct.pack("<I", zlib.crc32(raw))
    return cobs_encode(raw) + b"\x00"


class Decoder:
    """Feed bytes, get complete frames. Bad frames are counted in `bad`."""

    def __init__(self):
        self.buf = bytearray()
        self.overflow = False
        self.bad = 0

    def feed(self, data: bytes) -> list[tuple[int, int, bytes]]:
        frames = []
        for b in data:
            if b != 0:
                if len(self.buf) < _MAX_WIRE:
                    self.buf.append(b)
                else:
                    self.overflow = True
                continue
            if not self.buf and not self.overflow:
                continue
            frame = self._finish()
            if frame is None:
                self.bad += 1
            else:
                frames.append(frame)
        return frames

    def _finish(self):
        buf, overflow = bytes(self.buf), self.overflow
        self.buf.clear()
        self.overflow = False
        if overflow:
            return None
        try:
            raw = cobs_decode(buf)
        except ValueError:
            return None
        if len(raw) < 6 or len(raw) > _MAX_RAW:
            return None
        body, crc = raw[:-4], struct.unpack("<I", raw[-4:])[0]
        if zlib.crc32(body) != crc:
            return None
        return body[0], body[1], body[2:]
