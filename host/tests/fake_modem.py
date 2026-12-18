"""In-memory stand-in for the modem's serial port, speaking HostLink."""
import struct
import threading
import time

from flrc import hostlink as hl


class FakeModem:
    """Answers `hello` with an absolute credit count (`free`), records DATA frames,
    and returns credits only when told to (grant) — so a lost CREDIT frame can be
    simulated by never granting."""

    def __init__(self, free=2):
        self.port = self.baudrate = self.timeout = None
        self.dtr = self.rts = False
        self.free = free
        self.data = []
        self.hellos = 0
        self.stats_text = "link_up=1 rate_kbps=975"   # answer to the `stats` command
        self._dec = hl.Decoder()
        self._out = bytearray()
        self._lock = threading.Lock()
        self._seq = 0

    # serial.Serial surface used by Device
    def open(self):
        pass

    def close(self):
        pass

    def write(self, b):
        for ftype, _seq, payload in self._dec.feed(bytes(b)):
            if ftype == hl.CMD and payload == b"hello":
                self.hellos += 1
                self._emit(hl.HELLO, f"fw=fake mtu=2048 credits={self.free} role=auto "
                                     f"session=0001".encode())
            elif ftype == hl.CMD and payload == b"stats":
                self._emit(hl.STATS, self.stats_text.encode())
            elif ftype == hl.DATA:
                self.data.append(payload)
        return len(b)

    def read(self, n):
        with self._lock:
            if self._out:
                chunk = bytes(self._out[:n])
                del self._out[:n]
                return chunk
        time.sleep(0.01)
        return b""

    # test controls
    def grant(self, n):
        self._emit(hl.CREDIT, struct.pack("<H", n))

    def deliver(self, payload):
        self._emit(hl.DATA, payload)

    def _emit(self, ftype, payload):
        self._seq = (self._seq + 1) & 0xFF
        with self._lock:
            self._out += hl.encode(ftype, self._seq, payload)
