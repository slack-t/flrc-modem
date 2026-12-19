"""In-memory stand-in for the modem's serial port, speaking HostLink."""
import struct
import threading
import time

from flrc import hostlink as hl


class FakeModem:
    """Answers `hello` with an absolute credit count (`free`), records DATA frames,
    and returns credits only when told to (grant) — so a lost CREDIT frame can be
    simulated by never granting."""

    def __init__(self, free=2, model_buffers=False, hello_delay=0.0):
        self.port = self.baudrate = self.timeout = None
        self.dtr = self.rts = False
        self.free = free
        self.data = []
        self.hellos = 0
        # model_buffers: DATA takes a free buffer; one arriving with none is an overrun
        # (dropped, as the firmware's ingress_overrun). hello_delay: HELLO answers late,
        # with the free count taken when the command arrived (as the firmware does).
        self.model_buffers = model_buffers
        self.hello_delay = hello_delay
        self.overrun = 0
        self.stats_text = "link_up=1 rate_kbps=975"   # answer to the `stats` command
        self.cmd_handler = None   # other commands: fn(line) -> RESP text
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
            if ftype == hl.CMD and payload.split(b" ")[0] == b"hello":
                self.hellos += 1
                args = payload.split(b" ")[1:]
                tok = f" tok={args[0].decode()}" if args else ""
                self.last_hello_tok = args[0].decode() if args else None
                text = (f"fw=fake mtu=2048 credits={self.free} role=auto session=0001{tok}").encode()
                if self.hello_delay:
                    threading.Timer(self.hello_delay, self._emit, (hl.HELLO, text)).start()
                else:
                    self._emit(hl.HELLO, text)
            elif ftype == hl.CMD and payload == b"stats":
                self._emit(hl.STATS, self.stats_text.encode())
            elif ftype == hl.CMD and self.cmd_handler:
                self._emit(hl.RESP, self.cmd_handler(payload.decode()).encode())
            elif ftype == hl.DATA:
                if self.model_buffers:
                    if self.free <= 0:
                        self.overrun += 1
                        continue
                    self.free -= 1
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
