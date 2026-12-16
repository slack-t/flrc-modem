# FLRC Modem for Reticulum Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Two T3S3 (ESP32-S3 + SX1280) boards form a reliable ≥500 kbps FLRC link that Reticulum uses as a native interface.

**Architecture:** ESP-IDF firmware with a portable, host-tested core (HostLink framing, stream ARQ, TDD MAC, channel manager) and thin ESP-IDF glue (SX1280 driver, USB I/O, tasks). Host side is a Python package (`flrc`) with a HostLink device class, the `flrcctl` CLI and a Reticulum external interface.

**Tech Stack:** C++17 (no exceptions, no RTTI) on ESP-IDF via PlatformIO 6.1.19 + pioarduino `espressif32` 55.03.39 (`framework = espidf`); Unity tests in a PlatformIO `native` env; Python 3.12 with `pyserial`, `pytest`, `rns==1.6.2`.

**Spec:** `docs/superpowers/specs/2026-12-15-flrc-rns-modem-design.md`

## Global Constraints

- Radio: FLRC 1.3 Mbaud (`0x45`), CR 3/4 default (`0x02`), BT 0.5 (`0x20`), AGC preamble 16 bits (`0x30`), 32-bit sync word `7E C5 A2 3D` at reg `0x09CF`, variable length, **4-byte CRC (`0x30`)**, whitening off (`0x08`), AutoFs on, DC-DC regulator.
- Radio packets are 6..127 bytes; data packets are always 127 bytes.
- Continuous RX (`SetRx` period `0xFFFF`) whenever not transmitting; single-shot RX is never used.
- Double-buffered TX: buffer halves `0x00` and `0x80`.
- Every RxDone is screened for the CrcError IRQ (erratum 16.3); BUSY high > 5 ms → counted radio reset + reconfigure (erratum 16.1).
- Default TX power −18 dBm; max frame 20 ms; idle control cadence 50 ms; default rendezvous channel 2460 MHz.
- Pins: SCK 5, MISO 3, MOSI 6, NSS 7, RST 8, BUSY 36, DIO1 9; OLED SSD1306 I2C SDA 18, SCL 17, addr 0x3C.
- SPI 10 MHz. SDU size 1..2048 bytes; zero-length SDUs are rejected and counted.
- CRC32 everywhere is IEEE (zlib `crc32`): reflected poly `0xEDB88320`, init and final XOR `0xFFFFFFFF`.
- Firmware must always keep reading USB input; flow control is credit-based only.
- No dropped data without a named counter; nothing is acknowledged that is not stored.
- Build: `pio run -e t3s3`; host tests: `pio test -e native`; Python tests: `python -m pytest host/tests`.
- Pi (`user@pi-host`) has no sftp: copy files with `tar c … | ssh … tar x`, flash with `esptool` from `~/flrc-bench/.venv`.

## Review Focus

1. **Host reconnects mid-transfer** (port closed and reopened, possibly by a different process): device must answer `hello` with a fresh `HELLO` and a credit count matching its free pool; nothing queued before the reconnect may be lost silently. → Task 3 HIL test `test_reconnect_mid_flood`.
2. **Peer board reboots mid-transfer:** the survivor must detect the new `session_id`, reset its ARQ state for that peer, count `peer_restart`, and resume without a wedge. → Task 7 unit test `test_peer_session_change_resets_rx`, Task 9 test `test_session_change_resets_link`.
3. **Short packets (control, 41 bytes) being lost** as the old project reported: measure control-packet loss on hardware before relying on it. → Task 4 HIL step (`rtest tx … 41`), must be ≤ data-packet loss.
4. **SDU size edges:** 1 byte, exactly 2048 bytes, 2049 bytes (rejected), 0 bytes (rejected). → Task 2 and Task 6 tests.
5. **Role misconfiguration** (both master, or both slave): two masters resolve to one by lower MAC address; two explicit slaves report `link=DOWN reason=no_master` instead of hanging. → Task 9 tests `test_two_masters_lower_mac_wins`, `test_two_slaves_reports_no_master`.

---

## File Structure

```
flrc-modem/
├── firmware/
│   ├── platformio.ini              envs: t3s3 (espidf), native (unity)
│   ├── CMakeLists.txt              ESP-IDF project (PROJECT_VER set; no git describe)
│   ├── sdkconfig.defaults
│   ├── src/                        ESP-IDF only
│   │   ├── CMakeLists.txt
│   │   ├── main.cpp                task creation and wiring
│   │   ├── usb_port.{h,cpp}        USB-Serial-JTAG byte I/O
│   │   ├── host_task.{h,cpp}       HostLink dispatcher, credits, commands
│   │   ├── sx1280.{h,cpp}          SX1280 driver implementing RadioPort
│   │   ├── link_task.{h,cpp}       MAC loop: radio events ↔ Mac ↔ Arq
│   │   ├── settings.{h,cpp}        NVS-backed Settings
│   │   └── oled.{h,cpp}            status screen
│   ├── lib/core/                   portable, no ESP-IDF includes
│   │   ├── crc32.{h,cpp}  cobs.{h,cpp}
│   │   ├── hostlink.{h,cpp}        frame codec
│   │   ├── radio_port.h            abstract radio interface + RxPacket
│   │   ├── wire.{h,cpp}            radio packet codecs (DATA, CONTROL)
│   │   ├── arq_tx.{h,cpp}  arq_rx.{h,cpp}
│   │   ├── mac.{h,cpp}             TDD state machine (time injected)
│   │   ├── chanmgr.{h,cpp}
│   │   ├── link.{h,cpp}            glue: Mac + ArqTx/ArqRx + ChanMgr over RadioPort
│   │   └── stats.h                 counter struct + key=value formatter
│   └── test/                       Unity, run with `pio test -e native`
│       ├── test_codec/  test_wire/  test_arq_tx/  test_arq_rx/
│       ├── test_arq_sim/  test_mac/  test_link_sim/  test_chanmgr/
│       └── sim/channel_sim.{h,cpp} sim_radio.{h,cpp}   lossy channel + RadioPort double
├── host/
│   ├── flrc/__init__.py  hostlink.py  device.py  flrcctl.py
│   ├── rns/FLRCModemInterface.py
│   └── tests/test_hostlink.py  vectors/hostlink.json
├── hil/                            two-board scripts (laptop + Pi)
│   ├── deploy_pi.sh  flash_all.sh  run.py
└── spikes/burst_test/              existing throwaway spike (reference only)
```

## Wire formats (decided here; firmware and host must match)

**HostLink frame (USB):** COBS-encoded, terminated by `0x00`. Decoded: `type u8 | seq u8 | payload | crc32 u32 LE` (CRC over type..payload). Max decoded payload 2048. Types:

| Type | Name | Dir | Payload |
|---|---|---|---|
| 0x01 | DATA | both | one SDU |
| 0x02 | CREDIT | dev→host | `u16 LE` additional credits |
| 0x03 | CMD | host→dev | ASCII command line |
| 0x04 | RESP | dev→host | ASCII reply (`OK …` / `ERR …`) |
| 0x05 | STATS | dev→host | ASCII `key=value` pairs, space-separated |
| 0x06 | LOG | dev→host | ASCII |
| 0x07 | HELLO | dev→host | ASCII `fw=<ver> mtu=2048 credits=<n> role=<r> session=<hex>`; credits are absolute (host resets its count) |

One credit = one DATA frame. Device SDU ingress pool: 32 buffers of 2048 bytes. Commands: `hello`, `stats`, `role master|slave|auto`, `mode 12|34|11`, `power <dbm>`, `rdv <mhz>`, `loop 0|1`, `rtest tx <n> <len>`, `rtest rx`, `rtest stop`, `save`, `reset_stats`.

**Radio DATA packet (127 bytes):** `hdr u8 | seq u16 LE | sdu_off u8 | 123 bytes stream payload`. `hdr`: bits 7..6 type (`01` = DATA), bit 5 = last packet of burst. `sdu_off` = offset in the payload where the first SDU record starts, `0xFF` if none starts here.

**Send stream:** concatenated SDU records `len u16 LE | sdu bytes | crc32 u32 LE`. A stream position that is abandoned is skipped by both sides; the receiver resumes at the next packet with `sdu_off != 0xFF`.

**Radio CONTROL packet (41 bytes):** `hdr u8 (type 00, bit5 last) | session u16 | frame u16 | flags u8 (bit0 sender_is_master, bit1 link_up, bit2 rx_stalled) | burst_us u16 (rest of this burst after this packet) | grant_us u16 (master only) | ack_base u16 (next expected seq) | sack u8[16] (bit i = seq ack_base+1+i received) | discard_to u16 (sender abandoned everything before this seq) | queue_pkts u16 | rssi i8 (peer's last burst as seen) | per_q8 u8 (peer's last burst loss ×256) | chan_cmd u8 (0xFF none, else MHz−2400) | chan_at u16 (frame) | mac_lo u32 (low bytes of sender MAC)`. Exactly 41 bytes; parser rejects any other length. SACK covers ack_base+1..ack_base+128, so at most 129 segments are in flight even though the buffers hold 256.

ARQ window: 256 segments. Retransmit a segment when the peer's SACK shows a later segment but not it, or when 3 frames pass without its coverage. Abandon after 16 transmissions or 2 s age.

---

### Task 1: Project skeleton, CRC32 and COBS

**Files:**
- Create: `firmware/platformio.ini`, `firmware/CMakeLists.txt`, `firmware/sdkconfig.defaults`, `firmware/src/CMakeLists.txt`, `firmware/src/main.cpp` (logs `READY` only), `firmware/lib/core/crc32.{h,cpp}`, `firmware/lib/core/cobs.{h,cpp}`, `firmware/test/test_codec/test_codec.cpp`, `.gitignore` (`.pio/`, `__pycache__/`, `.venv/`)

**Interfaces:**
- Produces: `uint32_t crc32(const uint8_t* d, size_t n, uint32_t prev = 0);` `size_t cobs_encode(const uint8_t* in, size_t n, uint8_t* out);` `bool cobs_decode(const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* out_len);` (no trailing 0x00 in either; caller adds/strips delimiter).

- [ ] **Step 1: Write failing tests** `test_crc32_known_vector` (`crc32("123456789") == 0xCBF43926`), `test_crc32_incremental` (split input gives same result), `test_cobs_roundtrip_all_lengths` (lengths 0..600 with random bytes incl. zeros), `test_cobs_no_zero_in_output`, `test_cobs_decode_rejects_embedded_zero`, `test_cobs_decode_rejects_overflow` (cap too small → false).
- [ ] **Step 2: Run** `cd firmware && pio test -e native -f test_codec` → FAIL (undefined symbols).
- [ ] **Step 3: Implement** crc32 (table-driven) and COBS in `lib/core`. Copy `platformio.ini` platform URL and `PROJECT_VER` trick from `spikes/burst_test`; `native` env: `platform = native`, `test_framework = unity`, `build_flags = -std=c++17 -fno-exceptions -fno-rtti`, `lib_compat_mode = off`.
- [ ] **Step 4: Run** `pio test -e native -f test_codec` → PASS; `pio run -e t3s3` → SUCCESS.
- [ ] **Step 5: Commit** `git add firmware .gitignore && git commit -m "firmware skeleton with crc32 and cobs"`

### Task 2: HostLink frame codec (firmware and Python)

**Files:**
- Create: `firmware/lib/core/hostlink.{h,cpp}`, `firmware/test/test_codec/test_hostlink.cpp`, `host/flrc/__init__.py`, `host/flrc/hostlink.py`, `host/tests/test_hostlink.py`, `host/tests/vectors/hostlink.json`

**Interfaces:**
- Consumes: Task 1 `crc32`, `cobs_*`.
- Produces (C++): `enum class FrameType : uint8_t { DATA=1, CREDIT, CMD, RESP, STATS, LOG, HELLO };` `size_t hl_encode(FrameType t, uint8_t seq, const uint8_t* p, size_t n, uint8_t* out, size_t cap);` (returns bytes incl. trailing 0x00, 0 on error) and `class HlDecoder { public: enum Result { NONE, FRAME, BAD }; Result push(uint8_t b); FrameType type() const; uint8_t seq() const; const uint8_t* payload() const; size_t len() const; };` with `static constexpr size_t kMaxPayload = 2048;`
- Produces (Python): `encode(ftype: int, seq: int, payload: bytes) -> bytes`; `class Decoder: def feed(self, data: bytes) -> list[tuple[int, int, bytes]]` (bad frames are counted in `self.bad` and skipped).

- [ ] **Step 1: Write failing tests.** C++: `test_hl_roundtrip_sizes` (payload 0, 1, 2048), `test_hl_rejects_2049`, `test_hl_bad_crc_is_BAD_then_resyncs` (corrupt one byte, next valid frame still decodes), `test_hl_garbage_before_frame`. Python: same four plus `test_vectors_match` which checks `encode()` against every entry of `vectors/hostlink.json` (`{"type":1,"seq":7,"payload_hex":"…","wire_hex":"…"}`, 6 entries incl. empty and 2048-byte payload) and C++ `test_hl_vectors` with the same 6 vectors hard-coded.
- [ ] **Step 2: Run** `pio test -e native -f test_codec` and `python -m pytest host/tests -q` → FAIL.
- [ ] **Step 3: Implement** both codecs; generate the vector file once from the Python encoder and paste the vectors into the C++ test.
- [ ] **Step 4: Run** both test commands → PASS.
- [ ] **Step 5: Commit** `git commit -m "hostlink frame codec with shared vectors"` (add the listed files).

### Task 3: USB port, HostLink dispatcher with credits, Python device class

**Files:**
- Create: `firmware/src/usb_port.{h,cpp}`, `firmware/src/host_task.{h,cpp}`, `firmware/lib/core/stats.h`, `host/flrc/device.py`, `hil/run.py`, `hil/deploy_pi.sh`, `hil/flash_all.sh`
- Modify: `firmware/src/main.cpp`

**Interfaces:**
- Consumes: Task 2 codec.
- Produces (firmware): `struct Sdu { uint16_t len; uint8_t data[2048]; };` `QueueHandle_t g_ingress;` (host→link, `Sdu*`), `QueueHandle_t g_egress;` (link→host, `Sdu*`), pool API `Sdu* sdu_alloc(); void sdu_free(Sdu*);` (32 buffers, `sdu_free` grants one credit). `void host_send(FrameType, const uint8_t*, size_t);` (mutex-protected). `struct Stats` in `stats.h` with `uint32_t` counters, each named exactly as its STATS key, and `size_t stats_format(const Stats&, char* out, size_t cap)`.
- Produces (Python): `class Device(port: str)` with `open()`, `close()`, `hello() -> dict`, `command(line: str, timeout=2.0) -> str`, `stats() -> dict[str, int|str]`, `send_sdu(data: bytes, timeout=5.0) -> None` (blocks for a credit; raises `TimeoutError`), `recv_sdu(timeout) -> bytes | None`. Opens with `dtr=False, rts=False` (no auto-reset).
- `hil/run.py` subcommands used by later tasks: `local <args…>` and `pi <args…>` run `flrcctl`-style actions on either board; `deploy_pi.sh` copies `host/` and firmware binaries to `~/flrc-modem` on the Pi; `flash_all.sh` flashes both boards.

- [ ] **Step 1: Write the HIL test** `hil/test_hostlink_hil.py` (pytest, marked `hil`, laptop board only): `test_loop_flood_10000` — `loop 1`, send 10 000 random SDUs of random length 1..2048 as fast as credits allow, receive all, assert byte-identical and in order, assert `stats()["hl_bad"] == 0` and `["ingress_overrun"] == 0`; `test_reconnect_mid_flood` — send 500 SDUs, close and reopen the port without draining, call `hello()`, assert credits == 32 minus SDUs still held by the device, then finish the flood and assert every SDU sent after reconnect arrives; `test_zero_length_rejected` — raw DATA frame with empty payload → `stats()["sdu_rejected_len"] == 1`.
- [ ] **Step 2: Run** `python -m pytest hil/test_hostlink_hil.py -m hil` → FAIL.
- [ ] **Step 3: Implement.** `usb_port` installs the IDF `usb_serial_jtag` driver (rx 8 KB, tx 8 KB) and exposes `size_t usb_read(uint8_t*, size_t, TickType_t)` / `void usb_write(const uint8_t*, size_t)`. `host_task` (core 0) reads continuously into `HlDecoder`; DATA with no free pool buffer increments `ingress_overrun` and is dropped (host broke the credit rule); otherwise enqueues to `g_ingress`. In `loop 1` mode a small task moves `g_ingress` → `g_egress`. An egress task writes DATA frames and frees buffers. Credits are batched: send CREDIT when ≥4 accumulated or 10 ms passed.
- [ ] **Step 4: Run** `hil/flash_all.sh && python -m pytest hil/test_hostlink_hil.py -m hil` → PASS.
- [ ] **Step 5: Commit** `git commit -m "hostlink transport with credit flow control"`

### Task 4: SX1280 driver and radio test commands

**Files:**
- Create: `firmware/lib/core/radio_port.h`, `firmware/src/sx1280.{h,cpp}`
- Modify: `firmware/src/host_task.cpp` (route `rtest …` commands), `firmware/src/main.cpp`

**Interfaces:**
- Produces: in `radio_port.h`:
  `struct RadioConfig { uint16_t freq_mhz; uint8_t cr; int8_t power_dbm; };`
  `struct RxPacket { uint8_t len; bool crc_ok; int8_t rssi; int64_t t_us; uint8_t data[127]; };`
  `class RadioPort { public: virtual bool configure(const RadioConfig&) = 0; virtual void set_freq(uint16_t mhz) = 0; virtual void start_rx() = 0; virtual size_t tx_burst(const uint8_t* const* pkts, const uint8_t* lens, size_t n) = 0; virtual bool read_rx(RxPacket& out) = 0; virtual int8_t noise_rssi() = 0; virtual ~RadioPort() = default; };`
  `tx_burst` sends back to back with double buffering, returns the number sent, returns to continuous RX. `read_rx` returns one pending packet (non-blocking). `class Sx1280 : public RadioPort` with `void set_irq_task(TaskHandle_t)` (DIO1 ISR notifies it).
- Stats keys: `radio_tx`, `radio_rx`, `radio_crc`, `radio_reset`, `radio_busy_to`.

- [ ] **Step 1: Write HIL test** `hil/test_radio_hil.py` (both boards): `test_burst_cr34` — Pi `rtest rx`, laptop `rtest tx 3000 127` at 2460 MHz; assert TX period ≤ 1.40 ms/packet and RX delivered ≥ 99 % with 0 payload mismatches; `test_short_packets` — same with length 41; assert loss ≤ loss of `test_burst_cr34` + 1 percentage point.
- [ ] **Step 2: Run** `python -m pytest hil/test_radio_hil.py -m hil` → FAIL.
- [ ] **Step 3: Implement** `Sx1280` by hardening the spike driver (`spikes/burst_test/src/main.c`) to the Global Constraints: 4-byte CRC, BUSY guard with reset, ISR → `vTaskNotifyGiveFromISR`, `rtest` sends the spike's seq/pattern payload and reports `TXDONE …`/`SUMMARY …` as RESP lines.
- [ ] **Step 4: Run** flash both boards, run the HIL test → PASS. Record numbers in `hil/results/YYYY-MM-DD-radio.md`.
- [ ] **Step 5: Commit** `git commit -m "sx1280 driver with double-buffered bursts"`

### Task 5: Radio packet codecs

**Files:**
- Create: `firmware/lib/core/wire.{h,cpp}`, `firmware/test/test_wire/test_wire.cpp`

**Interfaces:**
- Produces: `struct DataHdr { bool last; uint16_t seq; uint8_t sdu_off; };` `constexpr size_t kDataPayload = 123; constexpr size_t kDataLen = 127; constexpr size_t kCtrlLen = 41;`
  `void encode_data(const DataHdr&, const uint8_t* payload123, uint8_t* out127);` `bool decode_data(const uint8_t* in, size_t n, DataHdr& h, const uint8_t** payload);`
  `struct Control { bool last; uint16_t session, frame; bool is_master, link_up; uint16_t burst_us, grant_us, ack_base; uint8_t sack[16]; uint16_t discard_to, queue_pkts; int8_t rssi; uint8_t per_q8, chan_cmd; uint16_t chan_at; uint32_t mac_lo; };`
  `void encode_control(const Control&, uint8_t* out41);` `bool decode_control(const uint8_t* in, size_t n, Control& c);` `enum class PktType { DATA, CONTROL, UNKNOWN }; PktType pkt_type(const uint8_t* in, size_t n);`

- [ ] **Step 1: Write failing tests** `test_data_roundtrip`, `test_data_rejects_wrong_len` (126, 128), `test_control_roundtrip_all_fields` (non-zero values in every field, sack pattern `0xA5…`), `test_control_rejects_40_and_42`, `test_pkt_type_unknown_for_type_bits_10_11`, `test_last_flag_independent_of_type`.
- [ ] **Step 2: Run** `pio test -e native -f test_wire` → FAIL.
- [ ] **Step 3: Implement** little-endian codecs per the Wire formats section.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `git commit -m "radio data and control packet codecs"`

### Task 6: ARQ sender

**Files:**
- Create: `firmware/lib/core/arq_tx.{h,cpp}`, `firmware/test/test_arq_tx/test_arq_tx.cpp`

**Interfaces:**
- Consumes: Task 5 `DataHdr`, `encode_data`, `kDataPayload`.
- Produces: `class ArqTx { public: explicit ArqTx(uint16_t first_seq = 0); bool push_sdu(const uint8_t* d, uint16_t n); /* false if 0, >2048, or stream full */ size_t free_bytes() const; bool next_packet(int64_t now_us, uint32_t frame, uint8_t* out127); /* retransmissions first, then new data */ void on_ack(uint16_t ack_base, const uint8_t sack[16], uint32_t frame); uint16_t discard_to() const; uint16_t queue_pkts() const; void reset(uint16_t first_seq); const ArqTxStats& stats() const; };` `struct ArqTxStats { uint32_t tx_new, tx_retx, abandoned, sdu_rejected_len; };`
- Stream buffer 256 × 123 bytes; window 256 segments; partial last segment is only sent when no more data is queued (send what exists, rest of packet zero-padded with `sdu_off` correct).

- [ ] **Step 1: Write failing tests** `test_push_rejects_0_and_2049`, `test_push_accepts_1_and_2048`, `test_segments_fill_123_bytes_no_padding_when_queued`, `test_sdu_off_points_at_record_start`, `test_small_sdus_share_one_packet` (10 × 5-byte SDUs → 1 packet), `test_retx_on_sack_gap` (ack shows seq 2 missing while 3 received → next packet is seq 2), `test_retx_after_3_frames_without_coverage`, `test_abandon_after_16_tx` (abandoned counter 1, `discard_to` advances past it), `test_abandon_after_2s_age`, `test_window_full_blocks_new_data`, `test_seq_wraparound_65535_to_0`.
- [ ] **Step 2: Run** `pio test -e native -f test_arq_tx` → FAIL.
- [ ] **Step 3: Implement.** Per-segment state: `tx_count`, `first_tx_us`, `last_tx_frame`, `acked`. Window base advances over acked or abandoned segments; freed stream bytes become available to `push_sdu`.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `git commit -m "selective-repeat arq sender over sdu stream"`

### Task 7: ARQ receiver

**Files:**
- Create: `firmware/lib/core/arq_rx.{h,cpp}`, `firmware/test/test_arq_rx/test_arq_rx.cpp`

**Interfaces:**
- Consumes: Task 5 codecs; Task 6 record format.
- Produces: `using SduSink = bool (*)(void* ctx, const uint8_t* d, uint16_t n); /* false = no room, retry later */` `class ArqRx { public: ArqRx(SduSink sink, void* ctx); void on_data(const DataHdr& h, const uint8_t* payload123); void on_discard_to(uint16_t seq); void pump(); /* deliver in-order data, call when the sink may have room */ void fill_ack(uint16_t& ack_base, uint8_t sack[16]) const; void reset(); const ArqRxStats& stats() const; };` `struct ArqRxStats { uint32_t rx_seg, rx_dup, rx_out_of_window, sdu_delivered, sdu_crc_fail, resync; };`
- Rule: a segment is stored only if inside `[ack_base, ack_base+256)` and a slot is free; only stored segments are reported in `fill_ack`. When the sink returns false, delivery stops and stored segments stay; when the reorder buffer is full, new segments are not stored and therefore not acknowledged.
- Session handling lives in the link layer (Task 9) and calls `reset()`.

- [ ] **Step 1: Write failing tests** `test_in_order_delivery`, `test_reorder_out_of_order_segments`, `test_duplicate_counted_not_redelivered`, `test_sdu_spanning_17_segments_2048_bytes`, `test_crc_fail_sdu_dropped_and_counted` (flip a payload bit inside a record), `test_discard_to_resyncs_at_next_sdu_off` (hole abandoned → next complete SDU delivered, `resync == 1`), `test_sink_full_withholds_ack` (sink returns false → `fill_ack` does not advance beyond stored data and segments past a full buffer are not acknowledged), `test_sack_bitmap_bits`, `test_peer_session_change_resets_rx` (after `reset()`, seq 0 accepted again and nothing old delivered).
- [ ] **Step 2: Run** `pio test -e native -f test_arq_rx` → FAIL.
- [ ] **Step 3: Implement** reorder ring of 256 × 123 bytes plus a stream parser that walks records (`len`, bytes, `crc32`) across segment boundaries.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `git commit -m "arq receiver with reorder buffer and egress reservation"`

### Task 8: ARQ simulation property test

**Files:**
- Create: `firmware/test/sim/channel_sim.{h,cpp}`, `firmware/test/test_arq_sim/test_arq_sim.cpp`

**Interfaces:**
- Consumes: `ArqTx`, `ArqRx`, codecs.
- Produces: `class ChannelSim { public: ChannelSim(uint32_t seed, double p_loss, double p_burst_start, uint32_t burst_len, double p_corrupt); bool pass(uint8_t* pkt, size_t n); /* false = lost; may flip bits and then reports crc_ok=false like the radio */ };`

- [ ] **Step 1: Write failing tests**, each pushing 5 000 random SDUs (1..2048 bytes) through a sender/receiver pair with an ACK every 15 packets: `test_clean_channel_exact_delivery`, `test_10pct_random_loss_exact_delivery`, `test_burst_loss_exact_delivery` (burst start 1 %, length 30), `test_corruption_never_delivered` (`p_corrupt` 2 %; corrupted packets are discarded as CRC failures; every delivered SDU equals its original), `test_host_stall_no_loss` (sink refuses for 2 000 steps then accepts; delivered sequence exact, `abandoned == 0`), `test_extreme_loss_abandons_counted` (60 % loss: every SDU either delivered intact in order or covered by an abandon count; nothing corrupted).
- [ ] **Step 2: Run** `pio test -e native -f test_arq_sim` → FAIL until the sim exists, then must PASS against Tasks 6–7 without changes; any failure is a bug in Task 6/7 to fix here.
- [ ] **Step 3: Implement** `ChannelSim`.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `git commit -m "arq property tests over simulated lossy channel"`

### Task 9: TDD MAC state machine

**Files:**
- Create: `firmware/lib/core/mac.{h,cpp}`, `firmware/test/test_mac/test_mac.cpp`

**Interfaces:**
- Consumes: `Control` codec.
- Produces: `enum class Role { MASTER, SLAVE, AUTO };` `struct MacTiming { uint32_t data_pkt_us = 1320, ctrl_pkt_us = 580, turnaround_us = 150, max_frame_us = 20000, idle_cadence_us = 50000, slave_sync_timeout_us = 200000, link_down_us = 1000000, rendezvous_after_us = 3000000; };`
  `struct MacAction { enum Kind { NONE, TX_BURST } kind; uint16_t max_data_pkts; Control ctrl; };`
  `class Mac { public: Mac(Role, uint32_t my_mac_lo, uint16_t session, MacTiming); MacAction on_control(const Control& c, int64_t now_us); void on_data_rx(bool last, int64_t now_us); MacAction on_tick(int64_t now_us); void on_burst_done(int64_t now_us); void set_my_queue(uint16_t pkts); int64_t next_deadline_us() const; Role role() const; bool link_up() const; bool peer_session_changed(); /* true once after a change */ const char* down_reason() const; };`
  The caller fills `ctrl.ack_base`, `sack`, `discard_to`, `rssi`, `per_q8` from ARQ/radio before encoding; the Mac fills session, frame, roles, burst_us, grant_us, queue_pkts.
- Grant rule: master burst = `max_frame_us − 2·turnaround − slave_grant`; slave grant = `ctrl + min(slave_queue, budget) · data_pkt`, capped at half the frame when the master also has data, else the whole remainder.

- [ ] **Step 1: Write failing tests** with virtual time: `test_master_idle_beacons_every_50ms`, `test_slave_answers_after_last_flag_plus_turnaround`, `test_slave_answers_at_deadline_when_last_lost`, `test_grant_follows_slave_queue`, `test_both_busy_split_half`, `test_frame_never_exceeds_20ms`, `test_master_starts_next_frame_when_slave_silent`, `test_slave_sync_loss_after_200ms`, `test_link_down_after_1s`, `test_rendezvous_after_3s`, `test_session_change_resets_link` (`peer_session_changed()` true once), `test_two_masters_lower_mac_wins`, `test_two_slaves_reports_no_master` (`link_up()==false`, `down_reason()=="no_master"`), `test_auto_role_lower_mac_is_master`.
- [ ] **Step 2: Run** `pio test -e native -f test_mac` → FAIL.
- [ ] **Step 3: Implement** the state machine (states MASTER_TX, MASTER_RX, SLAVE_RX, SLAVE_TX, SEARCH) driven only by the three inputs and `now_us`.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `git commit -m "tdd mac state machine"`

### Task 10: Two-node link simulation

**Files:**
- Create: `firmware/lib/core/link.{h,cpp}`, `firmware/test/test_link_sim/test_link_sim.cpp`

**Interfaces:**
- Consumes: `Mac`, `ArqTx`, `ArqRx`, codecs, `RadioPort`, `ChannelSim`.
- Produces: `class Link { public: Link(RadioPort& radio, Role role, uint32_t mac_lo, uint16_t session, SduSink sink, void* ctx, MacTiming t = {}); bool submit_sdu(const uint8_t* d, uint16_t n); void on_radio_event(int64_t now_us); /* drains read_rx */ void on_tick(int64_t now_us); int64_t next_deadline_us() const; void fill_stats(Stats&) const; };` This is the glue the firmware task will call; it is fully portable.
- Test double: `class SimRadio : public RadioPort` in `test/sim/` that connects two Links through `ChannelSim` with airtime from `MacTiming` and virtual time.

- [ ] **Step 1: Write failing tests**: `test_one_way_goodput_at_least_500kbps` (virtual 10 s, clean channel, CR 3/4 timing; goodput counted in delivered SDU bytes), `test_bidirectional_both_progress` (each direction ≥ 200 kbps), `test_5pct_burst_loss_exact_delivery`, `test_peer_restart_recovers` (recreate one Link mid-run with a new session; transfer resumes, survivor counts `peer_restart == 1`), `test_receiver_host_stall_no_loss`.
- [ ] **Step 2: Run** `pio test -e native -f test_link_sim` → FAIL.
- [ ] **Step 3: Implement** `Link` and `SimRadio`; on `peer_session_changed()` call `ArqRx::reset()` and `ArqTx::reset()` (unsent SDUs stay queued; in-flight ones are re-sent from the new seq 0).
- [ ] **Step 4: Run** → PASS. If goodput < 500 kbps in simulation, tune `MacTiming` defaults here, not in later tasks.
- [ ] **Step 5: Commit** `git commit -m "portable link layer with two-node simulation"`

### Task 11: Firmware integration and on-air acceptance (fixed channel)

**Files:**
- Create: `firmware/src/link_task.{h,cpp}`, `firmware/src/settings.{h,cpp}`
- Modify: `firmware/src/main.cpp`, `firmware/src/host_task.cpp`, `host/flrc/device.py`
- Create: `host/flrc/flrcctl.py`, `hil/test_link_hil.py`

**Interfaces:**
- Consumes: `Link`, `Sx1280`, HostLink pool and queues.
- Produces: `struct Settings { Role role; uint8_t cr; int8_t power_dbm; uint16_t rdv_mhz; }; Settings settings_load(); bool settings_save(const Settings&);` (NVS namespace `flrc`). `flrcctl` subcommands: `stats`, `role`, `mode`, `power`, `rdv`, `save`, `tput-tx --seconds S --size N`, `tput-rx --seconds S` (prints `goodput_kbps=…`).
- STATS must include at least (spec §6.8): `radio_tx radio_rx radio_crc radio_reset radio_busy_to tx_new tx_retx abandoned rx_seg rx_dup sdu_delivered sdu_crc_fail sdu_rejected_len resync peer_restart sync_loss link_up down_reason role chan_mhz chan_switch per_q8 rssi queue_pkts airtime_tx_us airtime_rx_us hl_bad ingress_overrun credit_wait goodput_tx_kbps goodput_rx_kbps`. Every counter in `ArqTxStats`, `ArqRxStats` and the radio maps to one of these keys.
- `link_task` runs on core 1: waits on task notification with timeout `next_deadline_us`, moves `g_ingress` SDUs into `Link::submit_sdu` while it accepts, delivers via sink into `g_egress` (sink returns false when the egress pool is empty).

- [ ] **Step 1: Write HIL tests** (channel fixed at 2460 MHz): `test_goodput_one_way_10min` (≥ 500 kbps, `sdu_crc_fail == 0`, byte-exact check of every SDU), `test_bidirectional` (both ≥ 200 kbps), `test_receiver_stall` (Pi stops reading for 30 s, then resumes: zero loss), `test_reset_peer_mid_transfer` (reset Pi board via esptool `--after hard_reset` command; laptop side resumes, `peer_restart` ≥ 1, no corruption).
- [ ] **Step 2: Run** `python -m pytest hil/test_link_hil.py -m hil` → FAIL.
- [ ] **Step 3: Implement** the task wiring, settings and `flrcctl`.
- [ ] **Step 4: Run** `hil/flash_all.sh && hil/deploy_pi.sh && python -m pytest hil/test_link_hil.py -m hil` → PASS. Save numbers in `hil/results/`.
- [ ] **Step 5: Commit** `git commit -m "firmware link integration and on-air acceptance"`

### Task 12: Channel management

**Files:**
- Create: `firmware/lib/core/chanmgr.{h,cpp}`, `firmware/test/test_chanmgr/test_chanmgr.cpp`, `hil/test_channel_hil.py`
- Modify: `firmware/lib/core/link.cpp`

**Interfaces:**
- Produces: `class ChanMgr { public: ChanMgr(uint16_t rdv_mhz); void seed_noise(uint16_t mhz, int8_t rssi); void on_burst_result(uint32_t sent, uint32_t lost); bool want_switch(int64_t now_us, uint16_t& to_mhz); void on_switched(uint16_t mhz, int64_t now_us); uint16_t current() const; uint16_t rendezvous() const; };`
- Channels 2402..2480 MHz step 2 MHz. Switch when EWMA loss > 5 % over ≥ 200 packets; a channel left for being bad is blacklisted for 10 minutes; initial ranking from a master-side noise scan (5 ms per channel) at startup. Switch announced via `chan_cmd`/`chan_at` ≥ 3 frames ahead and repeated until the slave echoes it; both switch at frame `chan_at`.

- [ ] **Step 1: Write failing tests** `test_initial_pick_is_quietest`, `test_no_switch_below_5pct`, `test_switch_above_5pct_after_200pkts`, `test_blacklist_10min`, `test_rendezvous_never_blacklisted`; link-sim test `test_link_moves_off_bad_channel` (SimRadio with 30 % loss on the start channel) and `test_switch_command_lost_both_rejoin_via_rendezvous`.
- [ ] **Step 2: Run** `pio test -e native -f test_chanmgr` and `-f test_link_sim` → FAIL.
- [ ] **Step 3: Implement** and wire into `Link`.
- [ ] **Step 4: Run** native tests → PASS; HIL `test_starts_on_2437_moves_off` (start on Wi-Fi channel 6, within 30 s the link is on a channel with < 2 % loss) → PASS.
- [ ] **Step 5: Commit** `git commit -m "automatic channel selection"`

### Task 13: Reticulum interface and rncp acceptance

**Files:**
- Create: `host/rns/FLRCModemInterface.py`, `hil/test_rns_hil.py`, `host/README.md`

**Interfaces:**
- Consumes: `flrc.device.Device`.
- Produces: an RNS external interface: file `FLRCModemInterface.py` copied to `~/.reticulum/interfaces/`, module-level `interface_class = FLRCModemInterface`, constructor `FLRCModemInterface(owner, configuration)` (RNS 1.6.2 loader, `RNS/Reticulum.py` ~line 1404). Subclass `RNS.Interfaces.Interface.Interface`; set `HW_MTU = 2048`, `FIXED_MTU = True`, `bitrate = 600000`; `process_outgoing(data)` → `Device.send_sdu`; a reader thread calls `self.owner.inbound(data, self)`; reconnects on serial errors and sets `online`. Config keys: `port`.

- [ ] **Step 1: Write HIL test** `test_rncp_10mb` — both hosts run a separate `rnsd` instance under the bench user with a config dir in `~/flrc-modem/rns-config` containing only this interface; `rncp` a 10 MB random file; assert hash match and ≥ 45 kB/s.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** the interface; install `rns==1.6.2` into the project `.venv` on both hosts.
- [ ] **Step 4: Run** → PASS. Record throughput and whether RNS used the 2048-byte MTU (from `rnstatus`/logs) in `hil/results/`.
- [ ] **Step 5: Commit** `git commit -m "reticulum external interface"`

### Task 14: OLED status and soak

**Files:**
- Create: `firmware/src/oled.{h,cpp}`, `hil/soak.py`

**Interfaces:**
- Consumes: `Stats`, `Mac::role/link_up`, `ChanMgr::current`.

- [ ] **Step 1: Write** `hil/soak.py --hours 12`: mixed traffic (rncp every 5 min, continuous small-SDU flood at 50 kbps, a peer board reset every 2 h), polling `stats` every 10 s into `hil/results/soak-*.csv`; exits non-zero on any `sdu_crc_fail > 0`, link down > 10 s, or a stats query timing out.
- [ ] **Step 2: Implement** the OLED screen (role, channel MHz, link state, kbps in/out), refreshed every 500 ms from a core-0 task.
- [ ] **Step 3: Run** `python hil/soak.py --hours 12` → exit 0.
- [ ] **Step 4: Commit** `git commit -m "oled status and 12h soak"`
