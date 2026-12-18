"""FLRC modem device over HostLink (USB-Serial-JTAG)."""
import queue
import struct
import threading
import time

import serial

from . import hostlink as hl


class DeviceError(Exception):
    pass


class Device:
    def __init__(self, port: str):
        self.port = port
        self.ser = None
        self._reader = None
        self._stop = threading.Event()
        self._cv = threading.Condition()
        self._credits = 0
        self._hello = None
        self._rx = queue.Queue()
        self._resp = queue.Queue()
        self._stats = queue.Queue()
        self._hello_n = 0
        self._hello_tok = None
        self._cmd_lock = threading.Lock()
        self._tx_lock = threading.Lock()
        self._send_gate = threading.RLock()   # hello() holds it too: no DATA while a count is in flight
        self._seq = 0
        self._paused = threading.Event()
        self.logs = []
        self.error = None
        self.decoder = hl.Decoder()

    # -- lifecycle -------------------------------------------------------
    def open(self):
        s = serial.Serial()
        s.port = self.port
        s.baudrate = 115200
        s.timeout = 0.05
        # Linux raises DTR and RTS on open. RTS=1 with DTR=0 is the USB-JTAG
        # reset signal, so drop RTS first (DTR stays high), then DTR.
        s.dtr = True
        s.rts = False
        s.open()
        s.dtr = False
        self.ser = s
        self.error = None
        self.decoder = hl.Decoder()
        self._stop.clear()
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()
        self.write_raw(b"\x00")  # close any partial frame the device holds
        self.hello()
        return self

    def close(self):
        self._stop.set()
        if self._reader:
            self._reader.join(1)
        if self.ser:
            self.ser.close()
        self.ser = None

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()

    # -- reader ----------------------------------------------------------
    def _read_loop(self):
        while not self._stop.is_set():
            if self._paused.is_set():
                time.sleep(0.01)
                continue
            try:
                data = self.ser.read(65536)
            except (serial.SerialException, OSError, TypeError) as e:
                self.error = e
                with self._cv:
                    self._cv.notify_all()
                return
            if not data:
                continue
            for ftype, _seq, payload in self.decoder.feed(data):
                self._dispatch(ftype, payload)

    def _dispatch(self, ftype, payload):
        if ftype == hl.DATA:
            self._rx.put(payload)
        elif ftype == hl.CREDIT:
            (n,) = struct.unpack("<H", payload[:2])
            with self._cv:
                self._credits += n
                self._cv.notify_all()
        elif ftype == hl.HELLO:
            info = dict(kv.split("=", 1) for kv in payload.decode().split() if "=" in kv)
            with self._cv:
                # An answer to an earlier hello carries a stale free count: taking it
                # after spending the newer one's credits would overrun the device.
                if "tok" in info and info["tok"] != self._hello_tok:
                    return
                self._credits = int(info.get("credits", 0))
                self._hello = info
                self._cv.notify_all()
        elif ftype == hl.RESP:
            self._resp.put(payload.decode(errors="replace"))
        elif ftype == hl.STATS:
            self._stats.put(payload.decode(errors="replace"))
        elif ftype == hl.LOG:
            self.logs.append(payload.decode(errors="replace"))

    # -- frames ----------------------------------------------------------
    def write_raw(self, data: bytes):
        if self.error:
            raise DeviceError(self.error)
        with self._tx_lock:
            self.ser.write(data)

    def _send(self, ftype, payload):
        with self._tx_lock:
            self._seq = (self._seq + 1) & 0xFF
            frame = hl.encode(ftype, self._seq, payload)
        self.write_raw(frame)

    def hello(self, timeout=3.0) -> dict:
        with self._send_gate, self._cmd_lock:
            deadline = time.time() + timeout
            with self._cv:
                # One token per call: an answer to any of this call's requests is exact
                # (no DATA goes out meanwhile); answers arriving after the call are stale.
                self._hello = None
                self._hello_n = (self._hello_n + 1) & 0xFFFF
                self._hello_tok = f"{self._hello_n:x}"
                tok = self._hello_tok
            while time.time() < deadline:
                self._send(hl.CMD, b"hello " + tok.encode())
                with self._cv:
                    self._cv.wait_for(lambda: self._hello is not None or self.error, 0.5)
                    if self.error:
                        self._hello_tok = None
                        raise DeviceError(self.error)
                    if self._hello is not None:
                        self._hello_tok = None     # any later answer is stale
                        return dict(self._hello)
            with self._cv:
                self._hello_tok = None
        raise TimeoutError("no HELLO from device")

    def command(self, line: str, timeout=2.0) -> str:
        with self._cmd_lock:
            while not self._resp.empty():
                self._resp.get_nowait()
            self._send(hl.CMD, line.encode())
            try:
                return self._resp.get(timeout=timeout)
            except queue.Empty:
                raise TimeoutError(f"no reply to {line!r}") from None

    def next_resp(self, timeout=2.0):
        """Next unsolicited RESP line (e.g. asynchronous test results), or None."""
        try:
            return self._resp.get(timeout=timeout)
        except queue.Empty:
            return None

    def stats(self, timeout=2.0) -> dict:
        with self._cmd_lock:
            while not self._stats.empty():
                self._stats.get_nowait()
            self._send(hl.CMD, b"stats")
            try:
                text = self._stats.get(timeout=timeout)
            except queue.Empty:
                raise TimeoutError("no STATS reply") from None
        out = {}
        for kv in text.split():
            k, _, v = kv.partition("=")
            try:
                out[k] = int(v)
            except ValueError:
                out[k] = v
        return out

    RESYNC_AFTER_S = 1.0

    def send_sdu(self, data: bytes, timeout=5.0) -> None:
        """Sends one SDU once the device has granted a credit. After RESYNC_AFTER_S
        without credit, asks for HELLO: its absolute count repairs credits lost with
        a CREDIT frame corrupted on USB. That is exact because the device handles
        our earlier DATA frames before the hello command, and the send gate keeps
        new DATA out until the answer is in."""
        if not 1 <= len(data) <= hl.MAX_PAYLOAD:
            raise ValueError("SDU must be 1..2048 bytes")
        deadline = time.time() + timeout
        with self._send_gate:
            while True:
                left = deadline - time.time()
                with self._cv:
                    ok = self._cv.wait_for(lambda: self._credits > 0 or self.error,
                                           max(0.0, min(self.RESYNC_AFTER_S, left)))
                    if self.error:
                        raise DeviceError(self.error)
                    if ok:
                        self._credits -= 1
                        break
                if time.time() >= deadline:
                    raise TimeoutError("no credit from device")
                try:
                    self.hello(timeout=min(3.0, max(0.1, deadline - time.time())))
                except TimeoutError:
                    pass
            self._send(hl.DATA, data)

    def recv_sdu(self, timeout=None):
        try:
            return self._rx.get(timeout=timeout)
        except queue.Empty:
            return None

    def pause_reading(self, paused: bool):
        """Stop reading the serial port (simulates a host that cannot keep up)."""
        if paused:
            self._paused.set()
        else:
            self._paused.clear()

    def reopen(self, timeout=20.0):
        """Close and reopen, waiting for the port to come back (e.g. after a board reset)."""
        self.close()
        deadline = time.time() + timeout
        while True:
            try:
                return self.open()
            except (serial.SerialException, OSError, TimeoutError, DeviceError):
                if time.time() > deadline:
                    raise
                time.sleep(0.5)

    @property
    def credits(self):
        return self._credits
