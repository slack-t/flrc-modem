# FLRC Modem for Reticulum: Design

Date: 2026-12-15
Status: approved 2026-12-15

## 1. Intent

Build a fast, reliable point-to-point data link between two Lilygo T3S3
(ESP32-S3 + SX1280) boards, used as a Reticulum (RNS) interface. The boards are
cheap and already on hand; the aim is to get something genuinely useful and
technically ambitious out of them, using current link-layer techniques rather
than a KISS-TNC design.

This replaces the earlier `sx1280-flrc-kiss-tnc` project. That project reached
~7 KB/s for Reticulum file transfer and lost data silently on its USB path
under load. Its lessons inform this design; none of its code is carried over by
default.

**Success** is a link on the office bench that a person can leave running and
trust: it moves Reticulum traffic at roughly 500 kbps, never delivers corrupted
data, never loses data while reporting success, and recovers from trouble by
itself.

## 2. Goals, non-goals, anti-goals

### Goals

- **Throughput:** at least 500 kbps of link-layer goodput (bytes the host
  handed in, delivered intact to the peer host) in one direction, sustained
  for 10 minutes on a clean channel on the bench.
- **Reticulum transfer:** `rncp` of a 10 MB file at ≥ 45 kB/s (stretch: 55 kB/s).
- **Both directions** work at the same time; the airtime is shared by demand.
- **Integrity:** zero corrupted packets delivered to the host, ever.
- **Honest loss:** a packet is only dropped for a counted, reported reason;
  nothing is acknowledged and then lost.
- **Self-recovery:** no wedge needs a reset or replug; radio hangs, lost
  synchronisation and host reconnects all recover automatically.
- **Observability:** every drop reason, retransmission, channel quality figure
  and queue depth is readable from the host at any time.

### Non-goals (for now)

- Range beyond the bench, towers, outdoor deployment.
- More than two nodes, multi-hop, point-to-multipoint.
- Appearing as an IP network interface (USB network adapter). Possible later.
- Dual-radio full duplex and LR2021 hardware. Kept as a later idea; the radio
  driver should be swappable so this stays possible.
- Regulatory compliance work for higher power (see §4).

### Anti-goals

- Silent data loss or corruption, or loss hidden behind a success counter.
- Stopping reading host input to apply backpressure (the old project's fatal
  flaw).
- A design that only works with hand-tuned timing on one specific bench.

## 3. What the bench spike measured

A throwaway spike (`spikes/burst_test`) drove the SX1280 directly from ESP-IDF
and sent 127-byte FLRC packets back to back between the two boards, 2 m apart,
at −18 dBm.

| Mode (1.3 Mbaud) | On air / packet | Gap between packets | Raw packet rate |
|---|---|---|---|
| CR 1/1 | 0.92 ms | 130 µs | 970 kbps |
| CR 3/4 | 1.19 ms | 130 µs | 770 kbps |
| CR 1/2 | 1.73 ms | 130 µs | 545 kbps |

Findings that the design relies on:

1. **Double-buffered TX works**: writing the next packet into the other half
   of the 256-byte radio buffer while one is on air cuts the gap from 225 µs
   to 130 µs, with no corruption.
2. **Continuous RX keeps up; single-shot RX does not** (re-arming takes longer
   than the gap, so every other packet is missed). No stuck-BUSY event
   (erratum 16.1) in ~35 000 packets, but the guard stays in the design.
3. **SPI clock is not the bottleneck** (10 vs 16 MHz made no difference).
4. **The indoor channel is the main source of loss.** Loss varied from 0.1 %
   (2460 MHz) to 4 % and, at times, 27 % (2480 MHz) within minutes, and
   co-channel Wi-Fi (channel 6 at 5 m) adds more. Loss comes in bursts and is
   largely independent of coding rate.
5. **A 2-byte radio CRC is not enough**: ~20 corrupted packets passed it in
   weak-signal runs.
6. The boards are the non-PA variant (driving the PA RF-switch pins changed
   nothing).

Datasheet sensitivities at 1.3 Mbaud (SX1280 DS rev 3.3, Table 6-5): CR 1/1
−96 dBm, CR 3/4 −100 dBm, CR 1/2 −99 dBm. CR 3/4 is as robust as CR 1/2 and
50 % faster, so it is the default mode.

## 4. Constraints

- **Hardware:** T3S3 with one SX1280 (non-PA), ESP32-S3, USB-C (USB-Serial-JTAG
  peripheral), SSD1306 OLED. One radio, so the link is half-duplex.
- **FLRC packets:** 6 to 127 bytes of payload (datasheet). All design numbers
  assume 127-byte packets.
- **Hosts:** the laptop (Pop!_OS 24.04) and the Orange Pi 3B (DietPi, aarch64),
  each with one board on USB. Reticulum is not yet installed on the laptop;
  current PyPI release is `rns` 1.6.2.
- **Toolchain:** PlatformIO 6.1.19 with the pioarduino platform 55.03.39 and
  the `espidf` framework (6.2.0's SCons breaks ESP-IDF builds).
- **Regulatory:** on the bench at −18 dBm with stock antennas the EIRP is far
  below 10 dBm. As we understand ETSI EN 300 328, adaptivity (listen before
  talk) and medium-utilisation limits only apply above 10 dBm EIRP, so they
  are out of scope now. The MAC must not rule them out later: burst length is
  a parameter, not a structural assumption.
- **Wi-Fi coexistence:** the office has a strong channel-6 router; the link
  must find and keep a clean channel by itself.

## 5. Approaches considered

1. **New ESP-IDF project from scratch (chosen).** Own lean SX1280 driver, TDD
   MAC, segmentation + selective-repeat ARQ, credit-based host link, native
   Reticulum interface. Most work up front; no inherited limits.
2. **Evolve the old repo.** Faster start, but keeps the Arduino USB stack that
   lost data, three framing generations, and a MAC built around per-datagram
   ACK rounds, which is exactly what TDD replaces.
3. **New project on Arduino + RadioLib.** Quick to start, but RadioLib
   reconfigures the chip around each packet and Arduino's USB layer is the
   part that failed; both cap exactly the numbers that matter.

The user picked approach 1.

## 6. Design

### 6.1 Overview

```
 Host (laptop / OPi)                        T3S3 firmware (ESP-IDF)
 ┌────────────────────────┐  USB   ┌──────────────────────────────────────────┐
 │ Reticulum              │ Serial │ HostLink: framing, CRC, credits, channels │
 │  FLRCModemInterface ───┼─JTAG──┤   │ SDUs                     ▲ SDUs       │
 │ flrcctl (stats/config) │        │   ▼                          │            │
 └────────────────────────┘        │ ARQ: segmentation, SR window, reassembly │
                                   │   │ segments                 ▲            │
                                   │   ▼                          │            │
                                   │ TDD MAC: bursts, control block, channels │
                                   │   │ 127-byte packets         ▲            │
                                   │   ▼                          │            │
                                   │ SX1280 driver (continuous RX, dbl-buf TX)│
                                   └──────────────────────────────────────────┘
```

Both boards run the same firmware. Core protocol logic (HostLink framing, ARQ,
MAC state machine, control-block codec) is portable code with no ESP-IDF
dependency and is unit-tested on the host against a simulated channel. Only the
radio driver, USB I/O, timers and task wiring are ESP-IDF specific.

### 6.2 SX1280 driver

- Direct SPI command driver (no RadioLib), SPI at 10 MHz with polling
  transactions; DIO1 interrupt wakes the MAC task via a task notification.
- FLRC, 1.3 Mbaud, CR 3/4 default (CR 1/2 and 1/1 selectable), BT 0.5,
  16-bit AGC preamble, 32-bit sync word chosen to satisfy erratum 16.4,
  variable length, **4-byte CRC**, whitening off.
- **Continuous RX** whenever not transmitting. Every RxDone is screened for
  CrcError (erratum 16.3).
- **Double-buffered TX**: buffer halves 0x00 and 0x80; the next packet is
  written while the current one is on air. AutoFs on.
- **BUSY watchdog**: BUSY high for more than a few ms triggers a counted
  reset-and-reconfigure of the radio (erratum 16.1 guard).
- A small interface (configure, send burst, start RX, read packet, channel
  set, RSSI) so a different radio (LR2021) can be dropped in later.

### 6.3 TDD MAC

- **Roles:** one board is master, one slave. The role is set from the host
  (`flrcctl role master|slave`) and stored in NVS; if unset, the board with
  the lower MAC address becomes master.
- **Frame:** master burst → turnaround → slave burst → turnaround. Maximum
  frame length is a parameter (default 20 ms). The master sizes its own burst
  and grants the slave a burst length from the slave's reported queue depth,
  so airtime follows demand in both directions.
- **Burst structure:** each burst starts with one **control packet**,
  followed by data packets. The control packet carries: frame number, burst
  length (so the peer knows when its turn starts even if the last data packet
  is lost), the ARQ acknowledgement for the peer's previous burst (cumulative
  sequence number + selective bitmap), queue depth, link-quality report, and
  channel-change commands.
- **Turnaround** is event-driven (the last packet in a burst carries a "last"
  flag) with a deadline fallback computed from the announced burst length.
- **Idle:** with nothing queued, the master sends a control-only burst every
  50 ms (parameter) and the slave answers, which keeps sync, measures the link
  and lets either side start sending within one frame.
- **Sync loss:** the slave that hears nothing for a timeout listens
  continuously on the current channel; after a longer timeout both sides fall
  back to the rendezvous channel (§6.5). Each transition is counted.

### 6.4 Segmentation and ARQ

Modelled on LTE/5G RLC acknowledged mode.

- **SDU in:** each host packet (a Reticulum packet, normally ≤ 500 bytes; up
  to 2048 bytes supported) gets a CRC32 and is appended to the send stream.
- **Segmentation:** the stream is cut into segments that exactly fill the data
  packets (no padding). A segment header (target ≤ 6 bytes) carries a 16-bit
  sequence number and boundary information so several small SDUs can share one
  packet and large SDUs can span many.
- **Selective repeat:** a send window of several hundred segments. The
  receiver acknowledges in every control packet; the sender retransmits
  exactly the missing segments at the start of its next burst, ahead of new
  data.
- **Delivery:** the receiver reassembles SDUs in order, verifies the CRC32 and
  only then hands them to HostLink. An SDU that fails its CRC is discarded and
  counted (and should never happen given the radio CRC32).
- **Give-up:** a segment not delivered after a retry/time limit causes the
  affected SDU to be dropped on both sides with a counted reason. Reticulum
  tolerates loss; it must not tolerate corruption.
- **Egress reservation:** a segment is acknowledged only when there is room to
  deliver its SDU to the host; when the host is slow, acknowledgements stop and
  the sender holds data, so USB backpressure turns into retransmission, never
  acknowledged loss.

### 6.5 Channel management

- A candidate list of channels across 2402 to 2480 MHz (FLRC uses 1.2 MHz).
- Per-channel quality is tracked from live traffic (CRC errors, missing
  packets, RSSI) and from RSSI noise scans during idle frames.
- The master moves the link to a better channel when the current one degrades
  past a threshold, announcing "switch to channel X at frame N" in the control
  packet (repeated until acknowledged).
- A fixed **rendezvous channel** where both sides go after prolonged sync
  loss, then re-select.
- Measured on this bench: 2460 MHz is clean, 2430 to 2440 MHz is poor (Wi-Fi
  channel 6). The algorithm must find this unaided.

### 6.6 HostLink (USB)

- Runs over the USB-Serial-JTAG port, which keeps flashing and recovery simple.
- Binary framing (COBS or SLIP) with a CRC32 per frame and a channel byte:
  data, control (commands and replies), stats, log.
- **Credit-based flow control:** the host may only send data frames up to the
  number of credits the firmware has granted; the firmware grants credits as
  buffer space frees up. The firmware always keeps reading USB input and never
  relies on the USB driver for backpressure.
- Corrupt or oversize frames are dropped and counted; the host resynchronises
  on the next frame delimiter.
- The firmware reports its build, config and link state on connect, and
  survives the host reopening the port at any time.

### 6.7 Host side

- **`FLRCModemInterface`**: a Reticulum custom interface (Python) that speaks
  HostLink, declares the real bitrate and MTU to Reticulum, handles
  reconnects and board resets, and exposes stats.
- **`flrcctl`**: CLI for role, channel list, mode, power, stats, and a raw
  throughput test that bypasses Reticulum.
- Whether Reticulum can use a hardware MTU larger than 500 bytes on a custom
  interface is to be checked against the installed version; the link supports
  it either way.

### 6.8 Observability

Counters, readable via `flrcctl stats` and the stats channel, at minimum:
packets sent/received per type, CRC errors, segments retransmitted, SDUs
delivered/dropped (per reason), window occupancy, airtime split, channel
switches and per-channel quality, sync losses, radio resets, HostLink frame
errors and credit waits. The OLED shows role, channel, link state and current
throughput.

## 7. Testing and acceptance

- **Host unit tests** for HostLink framing, the ARQ engine and the MAC state
  machine, driven by a simulated channel with configurable random and burst
  loss, corruption and host-side stalls. Property tests: everything the sender
  submits is delivered exactly once in order, or dropped with a counted reason;
  nothing corrupted is ever delivered.
- **Hardware-in-the-loop scripts** using the two boards (laptop + OPi over
  SSH, as in the spike): raw throughput, bidirectional load, host-stall
  (receiver stops reading), channel-degradation (start on a Wi-Fi channel),
  board reset mid-transfer.
- **Acceptance on the bench:**
  - ≥ 500 kbps link-layer goodput, one direction, 10 minutes, clean channel.
  - `rncp` 10 MB at ≥ 45 kB/s.
  - Zero corrupted SDUs and zero acknowledged-but-lost SDUs across all tests.
  - 12-hour soak with mixed traffic: no wedge, no manual intervention.
  - Started on a bad channel, the link moves to a good one by itself.

## 8. Build order

1. Radio driver (from the spike, hardened) + HIL raw tests.
2. HostLink protocol, firmware and host library, with credit flow control.
3. ARQ engine, host-tested against the simulated channel.
4. TDD MAC on hardware, first fixed channel.
5. Channel management.
6. Reticulum interface and `flrcctl`.
7. Soak, tuning, acceptance runs.

## 9. Left to the builder

- Language choice for firmware core (C11 or C++17 without exceptions/RTTI),
  provided core logic stays host-testable.
- Exact bit layouts of the control packet, segment header and HostLink frame,
  within the size targets above.
- Window sizes, retry limits, frame and timeout constants: set from HIL
  measurements.
- Code layout, task priorities and core pinning.

## 10. Calls made without the user

These were decided during design and can be overridden:

- Same firmware on both ends; role from host config, else lower MAC address.
- CR 3/4 as default mode; 20 ms maximum frame; 50 ms idle control cadence.
- −18 dBm default TX power on the bench (as in the spike: strong enough at
  2 m, far from receiver overload).
- Keep the USB-Serial-JTAG port (not a TinyUSB device) for simpler flashing.
- In-order SDU delivery to the host.
- Acceptance numbers in §7 (45 kB/s for `rncp` derived from 500 kbps minus
  Reticulum overhead).
