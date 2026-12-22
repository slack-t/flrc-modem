# Reticulum external interface for the FLRC modem (RNS 1.6.2).
#
# Install: copy this file and the host/flrc folder to ~/.reticulum/interfaces/
# (or <configdir>/interfaces/), then add:
#
#   [[FLRC Modem]]
#     type = FLRCModemInterface
#     enabled = yes
#     port = /dev/ttyACM0
#
# RNS loads this file with exec(); `Interface` and `RNS` are provided as globals.
import hashlib
import queue
import threading
import time

try:
    from flrc.device import Device, DeviceError
except ImportError:
    # Packaged apps (MeshChatX, Sideband) ignore PYTHONPATH: look for a copy of the
    # `flrc` folder next to this file, in Reticulum's interfaces directory.
    import sys
    if RNS.Reticulum.interfacepath and RNS.Reticulum.interfacepath not in sys.path:
        sys.path.insert(0, RNS.Reticulum.interfacepath)
    try:
        from flrc.device import Device, DeviceError
    except ImportError as e:  # pragma: no cover - depends on the user's setup
        raise ImportError("FLRCModemInterface needs the flrc package: copy the flrc-modem "
                          "host/flrc folder next to this file, or set PYTHONPATH to the "
                          "flrc-modem host/ directory") from e


class FLRCModemInterface(Interface):
    HW_MTU = 2048
    FIXED_MTU = True
    AUTOCONFIGURE_MTU = False
    RECONNECT_S = 2.0
    SEND_TIMEOUT_S = 5.0
    OUT_QUEUE = 64          # packets waiting for modem credit; more are dropped
    STATS_POLL_S = 10.0     # how often the announced bitrate follows the link rate
    GOODPUT_PCT = 64        # goodput share of the coded rate (620 of 975 kbps at step 0)

    def __init__(self, owner, configuration):
        super().__init__()
        c = Interface.get_config_obj(configuration)
        self.name = c["name"]
        self.port = c["port"] if "port" in c else None
        if not self.port:
            raise ValueError(f"No port specified for {self}")
        self.owner = owner
        self.HW_MTU = FLRCModemInterface.HW_MTU
        self.bitrate = 600000
        self.online = False
        self.device = None
        self.out_dropped = 0
        self.queued_pkts = 0
        self.tx_pkts = 0
        self.rx_pkts = 0
        self._lock = threading.Lock()
        self._out = queue.Queue(maxsize=self.OUT_QUEUE)
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()
        self._sender = threading.Thread(target=self._send_loop, daemon=True)
        self._sender.start()

    # -- connection supervision -----------------------------------------
    def _connect(self):
        dev = Device(self.port)
        dev.open()
        info = dev.hello()             # before publishing: no sender can race it
        with self._lock:
            self.device = dev
        RNS.log(f"{self} connected: fw={info.get('fw')} mtu={info.get('mtu')} "
                f"role={info.get('role')}", RNS.LOG_NOTICE)
        self.online = True
        return dev

    def _disconnect(self):
        self.online = False
        with self._lock:
            dev, self.device = self.device, None
        if dev:
            try:
                dev.close()
            except Exception:
                pass

    def _run(self):
        while not self.detached:
            try:
                dev = self._connect()
                next_poll = 0.0
                while not self.detached:
                    if time.time() >= next_poll:
                        next_poll = time.time() + self.STATS_POLL_S
                        self._follow_rate(dev)
                    if dev.error:
                        raise DeviceError(dev.error)
                    data = dev.recv_sdu(timeout=0.5)
                    if data:
                        self.rxb += len(data)
                        self.rx_pkts += 1
                        self._log_pkt("rx", data)
                        self.owner.inbound(data, self)
                    if dev.logs:
                        for line in dev.logs[:]:
                            RNS.log(f"{self} device: {line}", RNS.LOG_DEBUG)
                        dev.logs.clear()
            except Exception as e:
                if not self.detached:
                    RNS.log(f"{self} lost the modem ({e}); retrying", RNS.LOG_ERROR)
            self._disconnect()
            if not self.detached:
                time.sleep(self.RECONNECT_S)

    def _follow_rate(self, dev):
        # The modem picks one of four rate steps; Reticulum's timeouts and announce
        # pacing use the bitrate, so it follows the step the link runs at now.
        try:
            kbps = int(dev.stats().get("rate_kbps", 0))
        except (TimeoutError, ValueError, TypeError):
            return
        if kbps > 0:
            bitrate = kbps * 1000 * self.GOODPUT_PCT // 100
            if bitrate != self.bitrate:
                RNS.log(f"{self} link rate {kbps} kbps, bitrate now {bitrate} bps", RNS.LOG_VERBOSE)
                self.bitrate = bitrate

    # -- RNS interface API -----------------------------------------------
    def process_outgoing(self, data):
        # Called from Reticulum's Transport: never wait here. Packets queue for the
        # sender thread, which waits for modem credit (the backpressure).
        if not self.online:
            return
        if not 1 <= len(data) <= self.HW_MTU:
            RNS.log(f"{self} dropped a {len(data)} byte packet (MTU {self.HW_MTU})",
                    RNS.LOG_ERROR)
            return
        try:
            self._out.put_nowait(bytes(data))
            self.queued_pkts += 1
        except queue.Full:
            self.out_dropped += 1
            if self.out_dropped in (1, 10, 100) or self.out_dropped % 1000 == 0:
                RNS.log(f"{self} modem not accepting data, {self.out_dropped} packets "
                        f"dropped so far", RNS.LOG_WARNING)

    def _send_loop(self):
        while not self.detached:
            try:
                data = self._out.get(timeout=0.5)
            except queue.Empty:
                continue
            with self._lock:
                dev = self.device
            if dev is None:
                self.out_dropped += 1
                continue
            try:
                dev.send_sdu(data, timeout=self.SEND_TIMEOUT_S)
                self.txb += len(data)
                self.tx_pkts += 1
                self._log_pkt("tx", data)
            except TimeoutError:
                self.out_dropped += 1
                RNS.log(f"{self} modem gave no credit for {self.SEND_TIMEOUT_S} s, packet "
                        f"dropped", RNS.LOG_WARNING)
            except Exception as e:
                self.out_dropped += 1
                RNS.log(f"{self} send failed: {e}", RNS.LOG_ERROR)

    # -- diagnostics -------------------------------------------------------
    def _log_pkt(self, direction, data):
        # Same digest on both ends: a packet can be traced from the sender's rnsd log
        # to the receiver's. Logged at the most verbose level only.
        RNS.log(f"{self} pkt {direction} {len(data)} B "
                f"{hashlib.sha256(data).hexdigest()[:12]}", RNS.LOG_EXTREME)

    def counters(self):
        return {"queued_pkts": self.queued_pkts, "tx_pkts": self.tx_pkts,
                "rx_pkts": self.rx_pkts, "out_dropped": self.out_dropped,
                "out_queue": self._out.qsize(), "txb": self.txb, "rxb": self.rxb}

    def detach(self):
        self.detached = True
        self._disconnect()

    def should_ingress_limit(self):
        return False

    def __str__(self):
        return f"FLRCModemInterface[{self.name}]"


interface_class = FLRCModemInterface
