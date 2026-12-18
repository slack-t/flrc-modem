# Adaptive rate and smarter channel choice — design

Date: 2026-12-18. Extends `2026-12-15-flrc-rns-modem-design.md` (branch `flrc-rns-modem`).

## 1. Intent

The modem will be used on a 27.9 km two-Yagi link (one end at 1045 m ground with the
antenna 50 m up, the other at 597 m with 10 m; clear line of sight, about 85–90 % of
the first Fresnel zone clear at 2.4 GHz). There the signal arrives near the edge of
what the radio can hear, not 30 dB above it as on the bench.

The user's words: "if the link quality is bad it should scale the speed to make sure
the link is stable". Stability comes first, speed second.

Two problems with today's firmware on such a link:

- **It treats every loss as interference.** When loss passes 5 %, it hops to another
  channel and bans the old one for 10 minutes. On a weak link, loss comes from low
  signal, and hopping doesn't help; it only adds outages.
- **It can't trade speed for range.** The rate is a manual per-board setting.
  Changing it restarts the link and drops queued data. The boards also first look
  for each other at the top rate, the least sensitive one.

## 2. Goals, non-goals, anti-goals

Goals:

1. **One link-wide rate, chosen automatically.**
   - The master picks the rate from a short list of steps, using what both ends
     measure.
   - Both boards change rate together, losing no data and without restarting the
     link.
2. **The boards find each other at the slowest step and speed up from there.** This
   applies at startup, after a lost link, and on the rendezvous channel.
3. **Before any decision, the link tells a weak signal apart from interference:**
   - signal near the limit of the current rate → step down, don't hop;
   - strong signal but packets lost, or high noise measured on the channel → move to
     another channel;
   - good margin for a while → try the next faster step, and go back at once if it
     fails.
4. **Noise is measured continuously, at both ends.**
   - The current channel is measured in idle gaps.
   - The other channels are measured in short coordinated survey slots.
   - Each channel gets a smoothed score that ages. It replaces the one-off boot scan
     and the 10-minute ban.
5. **The host and the user can see what's happening:**
   - the current step and the margin;
   - noise per channel;
   - counts of rate changes up and down, with their reasons;
   - the Reticulum interface's announced bitrate follows the current step.

Non-goals:

- A separate rate for each direction (approach B, rejected below).
- LoRa mode as a further step (its speed is a few kbps; FLRC 244 kbps is equally
  sensitive at much higher speed).
- Frequency hopping during normal operation.
- Changing the transmit power automatically.
- Antenna diversity.

Anti-goals (failure even if it "works"):

- **Flapping.** Rate or channel changing back and forth every few seconds on a steady
  link.
- **Losing data during any rate or channel change.** The ARQ guarantees (no acked
  loss, `abandoned` 0 in soaks) must hold.
- **Losing the link because of a change.** A step up that fails, or a switch the peer
  missed, must not cost more than a short pause. It must never lead to a 3 s
  rendezvous fallback.
- **Hopping away from a good channel because of a fade.**
- **Getting slower on the bench.** With 30 dB of margin the link must sit at the top
  step and reach today's throughput (≥ 600 kbps one way).

## 3. Constraints

- **Hardware:** T3S3, one SX1280 (non-PA), half duplex. Transmit power is set by the
  user (EIRP ≤ 20 dBm, ETSI EN 300 328) and stays manual.
  - Regulatory note (my understanding, to be checked by the user): above 10 dBm
    EIRP, EN 300 328 expects adaptive equipment (listen-before-talk or
    detect-and-avoid) or a 10 % medium-utilisation limit. The continuous noise
    sensing and channel avoidance here are a step towards that, but this design
    doesn't claim compliance.
- **Rate steps**, all with 3/4 error correction (SX1280 DS rev 3.3, Table 6-5, PER 1 %):

  | Step | Raw rate | Coded rate | Sensitivity |
  |---|---|---|---|
  | 0 (fastest) | 1.3 Mbaud | 975 kbps | −100 dBm |
  | 1 | 650 kbaud | 488 kbps | −103 dBm |
  | 2 | 520 kbaud | 390 kbps | −104 dBm |
  | 3 (slowest, rendezvous) | 325 kbaud | 244 kbps | −106 dBm |

  The 1.04 Mbaud rate is skipped: no sensitivity gain over 1.3. Coding rates 1/1 and
  1/2 stay available as manual modes for tests, but the automatic ladder doesn't use
  them.
- **Sensitivities are datasheet values, not measured.** The firmware keeps them in
  one table so a later bench measurement can correct them.
- **Different rates can't hear each other.** A board at step 0 doesn't receive
  packets sent at step 3. Every change needs the same announce / echo / switch-at-frame
  handshake the channel switch already uses (`Link::channel_plan`), with the same
  revert path if the peer stayed behind.
- **The frame grows as the rate falls,** so each frame still carries the same number
  of data packets:
  - 20 ms at step 0, about 40 / 50 / 80 ms at steps 1–3;
  - per-step `MacTiming` packet airtimes measured on the bench, as for today's modes.
- **Every fixed time constant must follow the frame or have its slowest-step value
  checked:**
  - `kPeerHeardUs` (150 ms) and the beacon cadence;
  - `slave_sync_timeout_us`, `link_down_us`, `rendezvous_after_us`;
  - `kMaxAgeUs` (2 s) and the ARQ hold;
  - the 3-frame retransmit timer is already in frames.

  At 80 ms frames, 150 ms is under two frames.
- **The control packet is 41 bytes.** New fields are added by growing it. The wire
  version must change so that mixed firmware fails clearly, not silently.
- **Everything new is pure logic in `lib/core`,** tested natively with the simulator
  first (TDD), like the existing MAC, ARQ and channel manager.
- **The bench can't produce a weak signal** (about 30 dB of margin). Weak-signal
  behaviour is tested in the simulator. On hardware it is tested through a test-only
  RSSI offset (below) and, if the user adds them, attenuators.

## 4. Approaches considered

- **A. One rate for the whole link (chosen by the user).** The master decides from
  both ends' reports and announces it; both switch together. Simplest to get right and
  to simulate; reuses the channel-switch handshake. Cost: if one end is noisier, both
  directions slow down.
- **B. A separate rate per direction.** Each direction runs as fast as its receiver
  allows. The radio would have to change modulation between TX and RX within the
  150 µs turnaround, and timing and tests double. About twice the work of A. Rejected
  for now.
- **C. Choosing the rate per packet.** Impossible: the receiver must know the rate
  before a packet starts.
- **D. LoRa as a deeper step.** At 28 km the slowest FLRC step already has an
  estimated +10 dB. LoRa at equal sensitivity is far slower. Left out.

## 5. Design (the parts decided)

### 5.1 What each end measures

- **Signal at sync.** Each received packet's RSSI, including packets that fail the
  CRC. Today the firmware sets RSSI to 0 for a CRC failure; that reading is what
  separates "strong but corrupted" (interference) from "weak" (fade), so it is kept.
- **Loss split by cause, per peer burst:**
  - received OK;
  - received with CRC failure (and at what RSSI);
  - missing (no sync at all).
- **Noise on the current channel.** Instant RSSI sampled in idle gaps, when neither
  side transmits. The master knows the gaps from its frame plan; the slave knows them
  from the grant. Smoothed separately as a floor and a busy fraction, because Wi-Fi
  is bursty and an average hides it.
- **Noise on other channels.** Measured in survey slots (5.4).

Each end reports in its control packet:

- the signal it sees (`rssi`, today);
- loss (`per_q8`, today);
- new: its noise floor, its busy fraction and its CRC-fail fraction on the current
  channel;
- new: its latest survey sample.

### 5.2 Margin and the decision

For each direction, the master computes the receiving end's **floor**: the higher of
(a) the current step's sensitivity and (b) that end's measured noise floor plus the
FLRC SNR it needs (a table value, measured on the bench).

- **Margin** = signal at that end − floor.
- **Noise raised** = that end's noise floor or busy fraction is well above that
  channel's own history (at the same step, see 5.3).

The link's margin is the worse of the two directions, because one rate serves both.

*My call:* a raised noise floor lowers the margin through (b). Raised noise is also
checked before the weak-signal rule, so on the weak 28 km link interference still
leads to a channel move rather than only stepping down.

The master evaluates every 500 ms, in this order. The first rule that fires wins.

1. **Interference:**
   - loss > 5 %, and
   - noise raised at either end, or (margin ≥ 6 dB and the losses are mostly CRC
     failures at strong RSSI)

   → move to the best-scoring channel (5.3), if one beats the current channel.
   Otherwise fall through to rule 2.
   *Amended after the bench (user decision, 2026-12-18):* loss > 5 % at margin ≥ 10 dB
   also counts as interference, whatever the CRC share: Wi-Fi bursts mostly wipe out
   whole packets rather than corrupting them.
2. **Link at risk, from weak signal:**
   - margin < 3 dB, or
   - loss > 5 % that rule 1 didn't take, at margin < 10 dB (amended: above that a
     slower step cannot help; the rate stays and the ARQ resends)
   The same holds for rule 3's "loss < 1 %" and for failing a trial: loss at ≥ 10 dB
   of margin neither blocks a climb nor fails a trial (bench 2026-12-18).

   → step down one rate, immediately. Repeat after the switch settles if still true.
   At the slowest step there is nothing lower: try a channel move if one scores better
   by the usual margin, else stay.
3. **Room to go faster:**
   - margin at the next faster step would be ≥ 8 dB, and
   - loss < 1 % for 10 s, and
   - no step-down in the last 60 s

   → step up one rate. This is a trial. If loss passes 5 % or margin falls below
   3 dB within 5 s, go back to the previous step. That counts as a failed trial and
   doubles that step's hold-off (60 s up to 15 min); a trial that lasts 5 s resets it.
   If the trial loses the link, the 5.5 fallback to the slowest step applies, and it
   still counts as a failed trial of that step.

These thresholds are starting values in one table, tuned in simulation and on the
bench.

**Neither cause is clear** (loss > 5 % with margin 3–6 dB): step down first, because
that helps against both causes, and the slower steps also use a narrower receive
bandwidth (0.6 / 0.3 MHz).

Only one change runs at a time. A rate change and a channel change are never both
pending.

### 5.3 Channel scores (replaces the boot scan and the 10-minute ban)

Each channel has a score built from:

- **Noise at both ends.** The worse end counts: the far end is often the one hit.
- **Loss history while the link used it.** Interference losses count; weak-signal
  losses don't.

**Noise readings depend on the step.** Receive bandwidth is 1.2 / 0.6 / 0.6 /
0.3 MHz, so the same channel reads up to about 6 dB quieter at step 3.

*My call:* every noise reading is stored with the step it was taken at.
- "Noise raised" compares only against history from the same step.
- Channel scores convert readings to the current step with a per-step offset table.
  It starts at 10·log10 of the bandwidth ratio and is corrected by a bench
  measurement, done in the same task as the airtimes.
- Survey slots measure at the current step, so the radio's modulation is not changed
  inside the slot.

Scores age, with a half-life of about 5 minutes, so a channel that was bad becomes a
candidate again on its own; that replaces the ban.

Choosing a channel:

- A move picks the best score, but only if it beats the current channel by a margin
  (3 dB-equivalent) to avoid flapping.
- Ties prefer channels farther from the current one, because Wi-Fi is 20 MHz wide.
- The rendezvous channel is scored too, but never avoided.

The boot scan stays as the first data. At startup only one end has measured, so the
first move uses that, like today.

### 5.4 Survey slots

- **Schedule.** About once per second, the master announces a survey slot in its
  control packet: which channel, and at which frame.
- **What happens in the slot:**
  1. Both ends leave the link channel for about 3 ms.
  2. Each takes peak and average instant RSSI there.
  3. Both come back.
- **Timing.** The slot sits in the frame gap after the slave's reply. That costs about
  1–2 % of airtime at step 0, less at slower steps, and covers all 40 channels in
  about 40 s.
- **Reporting.** The slave reports its sample in the next control packet.
- **Under full load the surveys still run.** They're part of the frame plan, not idle
  time.
- **If the slave misses the slot announcement,** it simply doesn't leave. That costs
  one missing sample, not the link.

### 5.5 Rate switch handshake

- **Same mechanism as the channel switch.** It adds a `rate_cmd` (step) and reuses
  `chan_at`-style frame scheduling: one pending change, kind = channel or rate.
  1. The master announces the change and waits for the slave's echo.
  2. Both switch at the agreed frame boundary.
  3. The master's first packet after the switch goes out at the new rate.
- **The slave reverts** if it doesn't hear the master within a few new-size frames
  after switching. Same as `chan_revert`, but for the rate.
- **The master falls back** if the link doesn't come back at the new step within
  about 1 s. It goes to the slowest step on the same channel, which both ends also
  reach on their own after a sync loss (5.6). Only after that fails does today's 3 s
  rendezvous fallback apply.
- **The ARQ keeps all state** across the change, and its give-up limits are held
  during the switch, like the outage hold in abdc779. `MacTiming` changes with the
  step; segment numbers and windows don't.

### 5.6 Finding each other

- **Rendezvous uses the slowest step.** Beacons, the scan, and the first link-up all
  run on the rendezvous channel at the slowest step.
- **After the first link-up from rendezvous the master speeds up** with rule 3, but
  without the 10 s wait for the first climb: margin is clear from the first reports.
  Hold-offs still apply.
- **After a recovery that fell back to the slowest step** (a fade or a lost trial),
  the normal 10 s wait applies. This avoids an immediate failing trial while the fade
  lasts.
- **On sync loss the slave drops to the slowest step** on the current channel before
  it falls back to rendezvous. This happens after `slave_sync_timeout_us`, and the
  master does the same when its replies stop. A deep fade therefore costs a short
  pause at the slowest step, not a rendezvous.

### 5.7 Visibility

- `state` / `STATS` gain:
  - `rate_step`, `rate_kbps`, `margin_db`;
  - `noise_db` and `busy_pm` for both ends;
  - counters `rate_down`, `rate_up`, `rate_up_failed`, `rate_revert`;
  - `chan_switch` split by reason (interference, survey-better, fallback).
- A `channels` command lists the score, noise at both ends and age per channel. That
  closes the deferred "no channel list" minor.
- New commands:
  - `rate auto`: the default;
  - `rate <step>`: pins a step, for tests and for users who want a fixed rate.

  *My call* on how these fit with the existing settings:
  - **`rate` is a normal setting.** It is saved with `save` like `power`. It takes
    effect in place through the 5.5 handshake, with no link rebuild.
  - **Only the master's `rate` setting decides.** On the slave the command answers
    `OK rate=<x> (applies when this board is master)` and is stored. That keeps role
    `auto` simple, and the HIL test issues `rate` on whichever board is master.
  - **A pinned step is also used for rendezvous,** so a pinned link behaves exactly
    like a fixed-rate one.
  - **`mode 12|11` stays a manual test mode:** 1.3 Mbaud at that coding rate,
    automatic rate off, link rebuilt as today. `mode 34` (the default) means the
    automatic ladder.
- Test-only `rtest rssi_offset <dB>`: subtracts a fixed amount from every RSSI the
  board measures, so the bench can play a weak link. It isn't saved to NVS.
- The host interface updates the Reticulum `bitrate` from `rate_kbps` in the status,
  instead of the fixed 600 000.

### 5.8 Simulator

`SimAir` / `ChannelSim` gain a signal model:

- **A path loss per direction,** giving the signal in dBm.
- **Loss as a function of margin to the current step's sensitivity.** A steep curve,
  about 1 % loss at 0 dB and 50 % at −2 dB.
- **Per-channel interferers** with a level and a duty cycle. They cause CRC failures
  at the true RSSI, and raise that channel's noise reading at the affected end only.
- **Fades:** a time-varying path loss, as steps or a slow drift.
- **Rates must match:** packets sent at another step never arrive.

The existing loss and burst options stay.

### 5.9 Acceptance

Simulator tests:

| Scenario | Expected |
|---|---|
| Strong signal | Stays at step 0 |
| Margin drops by 10 dB | Steps down within 2 s, no data lost |
| Margin returns | Climbs back without more than one failed trial per step |
| Wi-Fi-like interferer on the current channel at both ends or one end | Moves channel and doesn't step down |
| Fade on a clean channel | Steps down and doesn't move |
| Slave misses the announce (rate) | Reverts, link stays up, no rendezvous |
| Lost at step 0 | Both at the slowest step within 1 s |
| 1 h run with a slowly drifting margin around a step boundary | Fewer than 6 rate changes per hour |

HIL tests:

- `rate` forced mid-transfer: no gaps, `abandoned` 0.
- `rtest rssi_offset` mid-transfer: steps down, no loss.
- Bench at full margin: step 0, ≥ 600 kbps.
- 4 h soak: passes, with `rate_*` counters and channel switches per hour recorded.

## 6. Left to the builder

- Exact thresholds and smoothing constants, within the rules above.
- Survey slot length and placement inside the frame.
- The exact packet airtimes per step (measured on the bench).
- The control packet layout and the wire version number.
- `burst_us` and `grant_us` are uint16 microseconds today. An 80 ms frame overflows
  them, so they must widen or change unit along with the wire version.
- Over 27.9 km a packet takes about 93 µs each way. That is 186 µs round trip,
  against today's 150 µs turnaround. The reply timing must allow the propagation
  delay, either as a setting or by measuring it, and a simulator test must cover it.
- How the channel manager and the new rate logic are split into classes. For example,
  ChanMgr growing into a link-quality manager with a rate part and a channel part,
  both pure logic.
