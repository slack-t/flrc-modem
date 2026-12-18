# Adaptive Rate and Smarter Channel Choice Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The link picks one of four FLRC rate steps automatically, changes rate and
channel without losing data, tells a weak signal apart from interference before it
acts, and keeps measuring noise on all channels at both ends.

**Architecture:**
- **New pure logic in `firmware/lib/core`, built test-first against the simulator:**
  - `phy_step`: the rate table and timing per step;
  - `quality`: what each end measures;
  - `chanscore`: per-channel scores; it replaces ChanMgr's boot-scan-and-ban;
  - `policy`: the decision table.
- **`Link` gains a generalised switch** (rate or channel), survey slots, and a
  fall-back to the slowest step.
- **The SX1280 driver and `link_task` get thin hardware and command glue.** The
  host interface follows the rate.
- **Bench measurements fill the airtime and noise-offset tables at the end.**

**Tech Stack:** C++17 ESP-IDF firmware (PlatformIO, pioarduino platform), Unity
native tests (`pio test -e native`), Python 3 host and HIL tests (`pytest`).

**Spec:** `docs/superpowers/specs/2026-12-18-adaptive-rate-channel-design.md` (extends
`docs/superpowers/specs/2026-12-15-flrc-rns-modem-design.md`).

## Global Constraints

**Rate steps** (all with 3/4 coding):

| Step | Raw rate | modParam1 | Coded rate | Sensitivity | RX bandwidth |
|---|---|---|---|---|---|
| 0 | 1.3 Mbaud | 0x45 | 975 kbps | −100 dBm | 1.2 MHz |
| 1 | 650 kbaud | 0x86 | 488 kbps | −103 dBm | 0.6 MHz |
| 2 | 520 kbaud | 0xAA | 390 kbps | −104 dBm | 0.6 MHz |
| 3 (slowest) | 325 kbaud | 0xC7 | 244 kbps | −106 dBm | 0.3 MHz |

**Timing per step:**
- Frame: 20 / 40 / 50 / 80 ms.
- Starting airtimes until Task 10 measures them: data 1360 / 2720 / 3400 / 5440 µs,
  control 650 / 1300 / 1625 / 2600 µs.

**Thresholds** (starting values, one table, in `policy.h`):
- margin floor = max(sensitivity, noise floor + required SNR);
- step down when margin < 3 dB;
- interference rule needs loss > 5 %, and margin ≥ 6 dB for the "strong CRC failures"
  branch;
- step up needs margin at the next step ≥ 8 dB, loss < 1 % for 10 s, and no step-down
  in the last 60 s;
- a trial lasts 5 s;
- hold-off starts at 60 s, doubles per failed trial, and is capped at 15 min;
- evaluate every 500 ms;
- channel-score half-life 5 min;
- a move needs a 3 dB-equivalent better score.

**Fixed behaviour from the spec:**
- **Rendezvous and fall-back use the slowest step.** After a lost link both sides drop
  to the slowest step on the same channel first, after the current step's
  `slave_sync_timeout_us`; then the existing 3 s rendezvous fallback applies.
- **One pending change at a time:** a rate switch, a channel switch or a survey slot.
- **A failed step-up returns to the previous step,** counts as failed, and doubles that
  step's hold-off.
- **Settle time:** the first link-up from rendezvous skips the 10 s settle before the
  first climb; a recovery at the slowest step does not.
- **Noise readings are tagged with their step.** "Noise raised" compares against the
  same step only; scores convert between steps with the noise-offset table (start:
  10·log10 of the bandwidth ratio).
- **Survey slots:**
  - every 500 ms, alternating the current channel and the next other channel;
  - about 3 ms each, after the slave's reply;
  - both ends measure;
  - the slave reports in its next control packet.
- **Settings:**
  - `rate auto|0..3` and `range_km` are normal NVS settings;
  - only the master's `rate` decides;
  - a pinned step is also used for rendezvous;
  - `mode 12|11` = 1.3 Mbaud manual test mode with auto rate off;
  - `mode 34` = automatic ladder.
- **Test hook:** `rtest rssi_offset <dB>` is test-only and never saved.
- **Wire format:** the control packet gets a version byte (2) and a new length.
  `burst_us` and `grant_us` go on the wire in 4 µs units.
- **No regressions:** today's guarantees hold. No acknowledged loss, `abandoned` 0 in
  soaks, ≥ 600 kbps one way on the bench at step 0.
- **Process:** commit only on branch `flrc-rns-modem`; never push or merge without
  asking. TX power stays as stored (−10 dBm on the bench).

## Review Focus

1. **Mixed firmware.** A v1 peer must never link, and the new board must show why
   (`pkt_unknown` grows). Pinned by Task 2's `test_v1_control_rejected`.
2. **A rate change while the receiver is stalled or the window is full.** It must lose
   nothing and must not let the ARQ give up. Pinned by Task 6's
   `test_rate_change_during_stall_no_loss`.
3. **A peer reboot while the link runs at step 2.** The rebooted board comes up at
   rendezvous / slowest; the other side must find it within about 5 s. Pinned by
   Task 6's `test_peer_restart_at_step2_relinks`.
4. **A survey slot and a pending switch in the same frame.** They must never both run.
   Pinned by Task 7's `test_survey_waits_for_pending_switch`.
5. **The 186 µs round trip at 28 km.** It must not break the frame or the slave's
   reply. Pinned by Task 3's `test_prop_delay_28km_links`.

## File Structure

New in `firmware/lib/core`:

| File | Purpose |
|---|---|
| `phy_step.h/.cpp` | Rate table, `timing_for_step()` |
| `quality.h/.cpp` | `QualityMeter`: per-window counts, noise samples, survey samples |
| `chanscore.h/.cpp` | `ChanScores` (replaces `chanmgr.*`, which is deleted in Task 5) |
| `policy.h/.cpp` | `LinkPolicy`: decision table, trial and hold-off state |

Changed:

| File | Change |
|---|---|
| `lib/core/wire.*` | Control v2 |
| `lib/core/mac.*` | `set_timing`, `reserve_gap_us`, propagation delay |
| `lib/core/link.*` | Switch generalisation, survey, fall-back, policy wiring |
| `lib/core/arq_tx.*` | Hold during switch |
| `lib/core/radio_port.h` | `set_step` |
| `lib/sim/*` | Signal model |
| `src/sx1280.*` | `set_step`, RSSI on CRC failure, RSSI offset |
| `src/link_task.cpp`, `src/settings.*` | Commands, settings |
| `host/rns/FLRCModemInterface.py`, `host/flrc/flrcctl.py` | Follow the rate; `channels` |

New tests:
- native: `test/test_phy_step`, `test/test_quality`, `test/test_chanscore`,
  `test/test_policy`;
- additions to `test_wire`, `test_mac`, `test_link_sim`;
- host: `host/tests`;
- HIL: `hil/test_rate_hil.py`.

---

### Task 1: Rate table and timing per step

**Files:**
- Create: `firmware/lib/core/phy_step.h`, `firmware/lib/core/phy_step.cpp`
- Modify: `firmware/lib/core/mac.h` (two new `MacTiming` fields)
- Test: `firmware/test/test_phy_step/test_phy_step.cpp`

**Interfaces:**
- Produces:
  - `struct PhyStep { uint8_t mod_param1; uint16_t raw_kbaud; uint16_t coded_kbps; int8_t sens_dbm; int8_t req_snr_db; int8_t noise_off_db; uint16_t rx_bw_khz; uint32_t data_pkt_us, ctrl_pkt_us, frame_us; };`
  - `constexpr int kStepCount = 4, kSlowestStep = 3;`
  - `const PhyStep& phy_step(int step);` (clamps out-of-range to the slowest);
  - `MacTiming timing_for_step(int step, uint32_t prop_us);`
  - New `MacTiming` fields:
    - `uint32_t prop_us = 0` (one-way propagation);
    - `uint32_t peer_heard_us = 150000`.

**Values:**
- `req_snr_db` starts at 10.
- `noise_off_db` starts at 0, −3, −3 and −6 for steps 0–3.

**How `timing_for_step` scales:**
- `max_frame_us` = `frame_us`.
- `idle_cadence_us` = max(50000, 2·frame).
- `slave_sync_timeout_us` = 10·frame.
- `peer_heard_us` = 3·idle_cadence.
- `link_down_us` = max(1 000 000, 2.5·slave_sync_timeout).
- `rendezvous_after_us` = max(3 000 000, link_down + 1 000 000).
- All other fields stay at their defaults.

- [ ] **Step 1: Write the failing tests**

```cpp
void test_step_table_matches_datasheet() {
    TEST_ASSERT_EQUAL_HEX8(0x45, phy_step(0).mod_param1);
    TEST_ASSERT_EQUAL_HEX8(0xC7, phy_step(3).mod_param1);
    TEST_ASSERT_EQUAL_INT8(-100, phy_step(0).sens_dbm);
    TEST_ASSERT_EQUAL_INT8(-106, phy_step(kSlowestStep).sens_dbm);
    TEST_ASSERT_EQUAL_UINT16(244, phy_step(3).coded_kbps);
    for (int s = 1; s < kStepCount; s++) TEST_ASSERT_TRUE(phy_step(s).sens_dbm < phy_step(s - 1).sens_dbm);
}
void test_step0_timing_equals_todays_defaults() {
    MacTiming d, t = timing_for_step(0, 0);
    TEST_ASSERT_EQUAL_UINT32(d.data_pkt_us, t.data_pkt_us);
    TEST_ASSERT_EQUAL_UINT32(d.max_frame_us, t.max_frame_us);
    TEST_ASSERT_EQUAL_UINT32(d.slave_sync_timeout_us, t.slave_sync_timeout_us);
    TEST_ASSERT_EQUAL_UINT32(150000, t.peer_heard_us);
}
void test_slow_step_keeps_packets_per_frame_and_scales_timeouts() {
    MacTiming t0 = timing_for_step(0, 0), t3 = timing_for_step(3, 0);
    TEST_ASSERT_EQUAL_UINT32(t0.max_frame_us / t0.data_pkt_us, t3.max_frame_us / t3.data_pkt_us);
    TEST_ASSERT_EQUAL_UINT32(800000, t3.slave_sync_timeout_us);
    TEST_ASSERT_TRUE(t3.peer_heard_us >= 3 * t3.max_frame_us);
    TEST_ASSERT_TRUE(t3.rendezvous_after_us > t3.link_down_us);
}
void test_out_of_range_step_is_slowest() { TEST_ASSERT_EQUAL_HEX8(0xC7, phy_step(7).mod_param1); }
```

- [ ] **Step 2: Run to verify they fail.**
  - Run: `cd firmware && pio test -e native -f test_phy_step`
  - Expected: compile failure, `phy_step.h` not found.
- [ ] **Step 3: Implement `phy_step.h/.cpp` and the two `MacTiming` fields** with the
  values above.
- [ ] **Step 4: Run** `pio test -e native` (the whole native suite).
  - Expected: all pass. Existing tests are unaffected by the new defaulted fields.
- [ ] **Step 5: Commit.**
  `git add firmware/lib/core/phy_step.* firmware/lib/core/mac.h firmware/test/test_phy_step && git commit -m "Rate step table and per-step MAC timing"`

---

### Task 2: Control packet v2

**Files:**
- Modify: `firmware/lib/core/wire.h`, `firmware/lib/core/wire.cpp`
- Test: `firmware/test/test_wire/test_wire.cpp`

**Interfaces:**
- Produces:
  - `constexpr uint8_t kWireVersion = 2;`
  - New `kCtrlLen`: whatever the layout gives. Assert its value in the test.
  - `enum class SwKind : uint8_t { NONE = 0, CHANNEL = 1, RATE = 2 };`
  - `Control` changes:
    - `chan_cmd` / `chan_at` are replaced by `SwKind sw_kind; uint8_t sw_arg; uint16_t sw_at;`. For CHANNEL, `sw_arg` = MHz − 2400; for RATE, the step.
    - `burst_us` and `grant_us` become `uint32_t` (on the wire: uint16 in 4 µs units, rounded up).
  - New `Control` fields:
    - `uint8_t step;` (the sender's current step);
    - `int8_t noise_dbm;` (sender's noise floor, current channel);
    - `uint8_t busy_q8;`
    - `uint8_t crc_strong_q8;` (fraction of the peer's lost packets that were CRC failures at RSSI ≥ sens + 6 dB);
    - `uint8_t survey_chan; uint16_t survey_at;` (master: announce, `kChanNone` = none);
    - `uint8_t survey_res_chan; int8_t survey_peak_dbm, survey_avg_dbm;` (slave: last result, `kChanNone` = none).
  - The first control byte after the header is `kWireVersion`. `decode_control`
    rejects a different length or version.
- Consumes: nothing new.

- [ ] **Step 1: Write failing tests.**
  - Update the existing round-trip test to set every new field and to check that
    `burst_us = 80000` survives to within 4 µs.
  - Add:

```cpp
void test_v1_control_rejected() {
    uint8_t v1[41] = {0x00};               // type CONTROL, old length
    Control c;
    TEST_ASSERT_FALSE(decode_control(v1, 41, c));
    TEST_ASSERT_EQUAL(PktType::CONTROL, pkt_type(v1, 41));   // still classified, so Link counts it as unknown
}
void test_wrong_version_rejected() {
    Control c{}; uint8_t b[kCtrlLen]; encode_control(c, b);
    b[1] = 1;                               // version byte
    TEST_ASSERT_FALSE(decode_control(b, kCtrlLen, c));
}
```

- [ ] **Step 2: Run.**
  - Run: `pio test -e native -f test_wire`
  - Expected: FAIL (compile errors on new fields).
- [ ] **Step 3: Implement the v2 layout.**
  - Update every user of `chan_cmd` / `chan_at` / `burst_us` / `grant_us` in
    `mac.cpp`, `link.cpp`, `sim_radio.cpp` and the tests to the new names. Behaviour is
    unchanged: CHANNEL is the only kind used so far.
  - `Link::handle_control` already counts undecodable packets as `pkt_unknown`. Keep
    it that way.
- [ ] **Step 4: Run** `pio test -e native`.
  - Expected: all pass.
- [ ] **Step 5: Commit.** "Control packet v2: version byte, rate/survey/noise fields,
  4 µs units".

---

### Task 3: Radio step API and simulator signal model

**Files:**
- Modify: `firmware/lib/core/radio_port.h`, `firmware/lib/sim/sim_radio.h/.cpp`,
  `firmware/lib/sim/channel_sim.h/.cpp`, `firmware/lib/core/mac.h/.cpp`
- Test: `firmware/test/test_link_sim/test_link_sim.cpp`,
  `firmware/test/test_mac/test_mac.cpp`

**Interfaces:**
- Produces:
  - `RadioPort`:
    - `virtual void set_step(int step) = 0;` (in place, keeps frequency and power, ends in RX);
    - `virtual int step() const = 0;`
  - `SimAir`:
    - `void set_path_loss_db(int from, double db);` (signal = 0 dBm TX − loss; default loss 70 → −70 dBm, today's fixed value);
    - `void set_interferer(uint16_t mhz, int at, int8_t level_dbm, double duty);` (`at` = index of the receiving side affected, −1 = both);
    - `void set_prop_delay_us(uint32_t us);`
  - `SimRadio` rules:
    - A packet arrives only if both radios use the same step and frequency.
    - Loss probability from margin `m` = signal − sens(step): `p = 1/(1+exp(1.5*(m+0.5)))`. That gives about 1 % at m ≈ 2.6 dB and 50 % at m = −0.5 dB.
    - While an interferer at the receiver is "on" (probability = duty, drawn per packet), the packet arrives with `crc_ok=false` and `rssi` = signal, if signal < level + req_snr.
    - `noise_rssi()` returns the interferer level with probability duty, else −105 + `noise_off_db(step)`. Today's `set_noise` entries still override it.
    - Packets arrive at TX end + `prop_us`.
  - `Mac`:
    - `void set_timing(const MacTiming& t);` (takes effect at the next frame boundary);
    - the master waits `turnaround_us + 2*prop_us` before expecting the slave's reply;
    - the slave's reply timeout includes `2*prop_us`.
- Consumes: `phy_step()`, `MacTiming::prop_us` (Task 1).

- [ ] **Step 1: Write failing tests** in `test_link_sim.cpp`:

```cpp
void test_step_mismatch_never_links() {
    Sim s(0, 0, 0); s.air.radio(1).set_step(3);       // a at step 0, b at step 3
    s.run(3000000, nullptr, nullptr);
    TEST_ASSERT_FALSE(s.a->mac().link_up());
}
void test_margin_loss_curve() {
    Sim s(0, 0, 0); s.air.set_path_loss_db(0, 100 + 0.5);   // −100.5 dBm at step 0: m = −0.5
    // send 4000 data packets a→b and count: 40–60 % arrive
}
void test_interferer_gives_crc_fail_at_true_rssi() { /* level −80, duty 1.0 at side 1, path loss 70: every packet to b has crc_ok=false, rssi=−70 */ }
void test_prop_delay_28km_links() {
    Sim s(0, 0, 0); s.air.set_prop_delay_us(93);
    // Links configured with timing_for_step(0, 93); 30 s one-way flood: no gaps, abandoned 0, goodput within 3 % of prop 0
}
```

  In `test_mac.cpp`, add `test_set_timing_applies_at_frame_boundary`: the frame after
  the call uses the new `max_frame_us`.
- [ ] **Step 2: Run.**
  - Run: `pio test -e native -f test_link_sim -f test_mac`
  - Expected: FAIL (missing API).
- [ ] **Step 3: Implement** the `RadioPort` additions, the `SimRadio` / `SimAir` model
  and the `Mac` changes. `Link` passes its `MacTiming` through unchanged so far.
- [ ] **Step 4: Run** `pio test -e native`.
  - Expected: all pass, including every existing `test_link_sim` test at the default
    −70 dBm.
- [ ] **Step 5: Commit.** "Radio step API; simulator signal, interference and
  propagation model".

---

### Task 4: Quality measurement and channel scores

**Files:**
- Create: `firmware/lib/core/quality.h/.cpp`, `firmware/lib/core/chanscore.h/.cpp`
- Test: `firmware/test/test_quality/test_quality.cpp`,
  `firmware/test/test_chanscore/test_chanscore.cpp`

**Interfaces:**
- Produces:
  - `struct DirQuality { int8_t rssi_dbm; int8_t noise_dbm; uint8_t busy_q8; uint8_t loss_q8; uint8_t crc_strong_q8; uint32_t pkts; };`
  - `class QualityMeter`, one per Link, for the direction we receive:
    - `void on_burst(uint32_t expected, uint32_t ok, uint32_t crc_fail_strong, uint32_t crc_fail_weak, int8_t rssi_dbm);`
    - `void on_noise_sample(int8_t dbm);` (the current channel);
    - `DirQuality window();` (returns and resets the 500 ms accumulators; noise floor = EWMA of the window's minimum-quartile samples, α 0.25; busy = fraction of samples > floor + 6 dB);
    - `void reset();` (on any rate or channel change).
  - `class ChanScores`:
    - `explicit ChanScores(uint16_t rdv_mhz);`
    - `void seed_boot(uint16_t mhz, int8_t peak_dbm);` (step 0 reading);
    - `void on_survey(uint16_t mhz, int end, int step, int8_t peak, int8_t avg, int64_t now);` (`end` 0 = master, 1 = slave);
    - `void on_interference(uint16_t mhz, int64_t now);` (+10 dB penalty, decays with half-life 300 s);
    - `bool noise_raised(uint16_t mhz, int end, int step, int8_t noise_dbm, uint8_t busy_q8) const;` (> history + 6 dB, or busy > history + 0.2; false with < 3 samples at that step);
    - `float score(uint16_t mhz, int step, int64_t now) const;` (worse end of avg + 10·busy-equivalent, converted to `step` via `noise_off_db`, plus penalty; lower is better);
    - `int best(int step, int64_t now, uint16_t exclude_mhz, uint16_t& out_mhz) const;` (prefers distance on ties; returns 0 if none beats `exclude` by 3 dB, else 1).
- Consumes: `phy_step()` (Task 1).

- [ ] **Step 1: Write failing tests:**

```cpp
// test_quality
void test_window_loss_and_strong_crc_fraction() {
    QualityMeter q; q.on_burst(10, 6, 3, 1, -70);
    DirQuality d = q.window();
    TEST_ASSERT_EQUAL_UINT8(102, d.loss_q8);         // 4/10 × 255
    TEST_ASSERT_EQUAL_UINT8(191, d.crc_strong_q8);   // 3/4 of the lost
    TEST_ASSERT_EQUAL_UINT32(0, q.window().pkts);    // reset after read
}
void test_busy_fraction_from_bursty_noise() { /* 100 samples: 75 at −105, 25 at −80 → floor ≈ −105, busy ≈ 64/255 */ }
// test_chanscore
void test_interference_penalty_decays_half_life_5min() { /* +10 at t, ≈ +5 at t+300 s, ≈ 0 by 30 min */ }
void test_worse_end_counts() { /* master −100, slave −80 on ch A; both −95 on ch B → B scores better */ }
void test_noise_raised_compares_same_step_only() { /* history at step 0 = −100; reading −97 at step 3 → not raised (no step-3 history) */ }
void test_best_needs_3db_gain_and_prefers_distance() { /* … */ }
```

- [ ] **Step 2: Run.**
  - Run: `pio test -e native -f test_quality -f test_chanscore`
  - Expected: FAIL.
- [ ] **Step 3: Implement both classes.** Pure: no radio calls, time passed in.
- [ ] **Step 4: Run** `pio test -e native`.
  - Expected: all pass.
- [ ] **Step 5: Commit.** "Link quality meter and aging per-channel scores".

---

### Task 5: Decision policy

**Files:**
- Create: `firmware/lib/core/policy.h/.cpp`
- Delete: `firmware/lib/core/chanmgr.h/.cpp`, `firmware/test/test_chanmgr` (after
  porting any still-relevant case to `test_policy`)
- Test: `firmware/test/test_policy/test_policy.cpp`

**Interfaces:**
- Produces:
  - `struct PolicyIn { DirQuality to_master, to_slave; int step; uint16_t chan_mhz; bool m_noise_raised, s_noise_raised; };`
  - `enum class Act { NONE, RATE_DOWN, RATE_UP, CHANNEL };`
  - `struct Decision { Act act = Act::NONE; uint8_t step = 0; uint16_t mhz = 0; };`
  - `class LinkPolicy`:
    - `LinkPolicy(ChanScores& scores);`
    - `void set_pin(int step);` (−1 = auto; a pin forces RATE moves to it and disables rule 3);
    - `Decision evaluate(const PolicyIn& in, int64_t now);` (called every 500 ms by Link; applies the rules in the spec's order);
    - `void on_rate_applied(int step, bool trial, int64_t now);`
    - `void on_trial_result(bool ok, int64_t now);`
    - `void on_link_lost_to_slowest(int64_t now);` (marks the settle);
    - `void on_first_link(int64_t now);` (skips the settle);
    - `void on_channel_applied(uint16_t mhz, int64_t now);`
    - `int hold_off_s(int step) const;`
  - Counters: `rate_down`, `rate_up`, `rate_up_failed`, `chan_interference`.
  - `static int margin_db(const DirQuality& d, int step);` (signal − max(sens, noise + req_snr)).
- Consumes: Tasks 1 and 4.

The rule order is fixed by the spec (§5.2). Rule 1 (interference) falls through to
rule 2 when `ChanScores::best` finds nothing. At step 3, rule 2 tries a channel or stays.

- [ ] **Step 1: Write failing tests**, one per rule plus the trial life cycle:

```cpp
void test_weak_signal_steps_down_not_channel();          // margin 2 dB, loss 8 %, no noise raised → RATE_DOWN to step+1
void test_interference_moves_channel_even_when_weak();    // margin 4 dB, loss 8 %, s_noise_raised → CHANNEL
void test_strong_crc_failures_move_channel();             // margin 15, loss 10 %, crc_strong 80 % → CHANNEL
void test_interference_without_better_channel_steps_down(); // all channels equal → RATE_DOWN
void test_slowest_step_tries_channel_else_stays();
void test_step_up_after_10s_clean_with_8db_margin();
void test_failed_trial_returns_one_step_and_doubles_holdoff(); // hold 60 → 120 → 240 s, cap 900
void test_successful_trial_resets_holdoff();
void test_first_link_skips_settle_recovery_does_not();
void test_pin_forces_step_and_blocks_climb();
void test_margin_uses_noise_floor_when_above_sensitivity(); // noise −90, req_snr 10, step 0 → floor −80
```

- [ ] **Step 2: Run.**
  - Run: `pio test -e native -f test_policy`
  - Expected: FAIL.
- [ ] **Step 3: Implement `LinkPolicy`.**
  - Replace `ChanMgr` in `Link` with `ChanScores` + `LinkPolicy`.
  - Keep today's behaviour paths working: the boot seed via `Link::seed_noise`, and
    rendezvous never banned.
  - Delete `chanmgr.*` and `test_chanmgr`.
- [ ] **Step 4: Run** `pio test -e native`.
  - Expected: all pass. Today's channel tests in `test_link_sim`
    (`set_freq_loss` → moves off) still pass, because a lossy channel at −70 dBm is
    "strong CRC/loss" → CHANNEL.
  - Sim note: `set_freq_loss` drops packets without delivering a CRC failure. Make it
    deliver `crc_ok=false` at the true RSSI, so the old tests describe interference.
- [ ] **Step 5: Commit.** "Decision policy: weak signal vs interference, trials,
  hold-offs; replaces ChanMgr".

---

### Task 6: Rate switch, fall-back to the slowest step, first link at the slowest step

**Files:**
- Modify: `firmware/lib/core/link.h/.cpp`, `firmware/lib/core/arq_tx.h/.cpp`
- Test: `firmware/test/test_link_sim/test_link_sim.cpp`,
  `firmware/test/test_arq_tx/test_arq_tx.cpp`

**Interfaces:**
- Produces, on `Link`:
  - `int step() const;`
  - `void set_rate_pin(int step);` (−1 = auto; only acted on while master);
  - `uint32_t rate_downs() const, rate_ups() const, rate_up_fails() const, rate_reverts() const;`
  - Constructor: the `MacTiming t` parameter is replaced by `uint32_t prop_us`. The
    link builds its timing from `timing_for_step()`, starts at `kSlowestStep` (or the
    pin), and calls `radio_.set_step()`.
- Produces, on `ArqTx`: `void set_switching(bool)`. While true, the queue holds like a
  stalled peer (the same freeze as `held()`).
- Consumes:
  - Tasks 1–5;
  - `Mac::set_timing`;
  - `RadioPort::set_step`;
  - `Control::sw_kind/sw_arg/sw_at`.

**Behaviour to build:**
- **Generalised switch.** `channel_plan` → `switch_plan`, covering CHANNEL and RATE
  with the same announce, echo and switch-at-frame steps. The slave reverts a rate
  change, like a channel change, if the master isn't heard within 3 new-step frames
  (`rate_revert`).
- **Evaluation.** Every 500 ms the master builds `PolicyIn` (own `QualityMeter` window
  plus the slave's control fields) and calls `LinkPolicy::evaluate`.
- **Trials.** A trial is judged 5 s after a step-up.
- **Fall-back.** With no peer control for the current step's `slave_sync_timeout_us`
  and step ≠ slowest, the board sets the slowest step on the same channel (both roles).
  Rendezvous then behaves as today, at the slowest step.

- [ ] **Step 1: Write failing sim tests** (the spec §5.9 table plus Review Focus 2 and 3):

```cpp
void test_strong_signal_climbs_to_step0_and_stays();     // starts slowest; within 3 s at step 0; 10 min: 0 rate changes after
void test_margin_drop_steps_down_no_loss();               // path loss 70→98 mid-flood: at step ≥1 within 2 s; gaps 0, abandoned 0
void test_margin_return_climbs_with_at_most_one_failed_trial_per_step();
void test_interferer_moves_channel_not_rate();            // interferer duty 0.5 at side 1 on current channel
void test_fade_on_clean_channel_steps_down_no_move();     // path loss +8 dB for 20 s
void test_missed_rate_announce_reverts_link_stays_up();   // drop the slave's echo/next frames around the switch
void test_lost_at_step0_both_slowest_within_1s();         // blackout 400 ms
void test_drifting_margin_under_6_changes_per_hour();     // margin sine ±4 dB around a boundary, period 10 min, 1 h virtual
void test_rate_change_during_stall_no_loss();             // receiver refuses SDUs 3 s across a forced step change
void test_peer_restart_at_step2_relinks();                // pin step 2, restart_b(new session) → link up within 5 s, no acked loss
void test_slave_pin_is_ignored();                         // set_rate_pin(1) on slave only → stays at master's choice
```

  In `test_arq_tx`, add `test_switching_freezes_give_up_limits`.
- [ ] **Step 2: Run.**
  - Run: `pio test -e native -f test_link_sim -f test_arq_tx`
  - Expected: the new tests FAIL.
- [ ] **Step 3: Implement it in `Link` / `ArqTx`.**
  - Update the `Sim` helper and every `Link(...)` construction in the tests to the new
    constructor: `prop_us` instead of `MacTiming`.
  - The existing tests that assume step-0 timing from t=0 must now allow the climb
    from the slowest step. Give them a `warm_up()` that runs until `step()==0`, or pin
    step 0 where a test is about something else.
- [ ] **Step 4: Run** `pio test -e native` (whole suite).
  - Expected: all pass.
- [ ] **Step 5: Commit.** "Link-wide rate switching, fall-back to slowest step,
  rendezvous at slowest".

---

### Task 7: Survey slots and noise sampling

**Files:**
- Modify: `firmware/lib/core/link.h/.cpp`, `firmware/lib/core/mac.h/.cpp`
- Test: `firmware/test/test_link_sim/test_link_sim.cpp`,
  `firmware/test/test_mac/test_mac.cpp`

**Interfaces:**
- Produces:
  - `void Mac::reserve_gap_us(uint32_t us);` (the master's next frame starts that much later);
  - `Link` constants: `kSurveyEveryUs = 500000`, `kSurveyUs = 3000`, `kSurveySamples = 12`;
  - `Link::survey_count() const`.
- Consumes: `Control::survey_*` (Task 2), `QualityMeter::on_noise_sample`,
  `ChanScores::on_survey`.

**Behaviour to build:**
- The master announces `survey_chan` / `survey_at` 2 frames ahead. Slots alternate
  between the current channel and the next other channel, round robin.
- At frame `survey_at`, after the slave's reply, both ends:
  1. tune to the survey channel (no retune when it's the current one);
  2. take `kSurveySamples` `noise_rssi()` readings spread over `kSurveyUs`;
  3. return and `start_rx`.
- **Where the results go:**
  - current-channel samples → `QualityMeter`;
  - all samples → `ChanScores`;
  - the slave reports its result in the next control packet.
- **Never during a pending switch.** A survey is not announced while a switch is
  pending, and a pending survey is cancelled if a switch is announced.

- [ ] **Step 1: Write failing tests:**

```cpp
void test_survey_covers_all_channels_in_45s_both_ends();   // ChanScores has ≥1 sample per channel for end 0 and 1
void test_survey_costs_under_2_percent_goodput();          // 60 s flood goodput vs Link with surveys disabled (test hook)
void test_survey_waits_for_pending_switch();               // force a channel switch; no frame has both
void test_missed_survey_announce_costs_only_a_sample();    // drop one control packet; link up, no gap
void test_survey_finds_quiet_channel_for_move();           // interferer on current, quiet ch elsewhere → moves there
```

  In `test_mac.cpp`, add `test_reserve_gap_delays_next_frame`.
- [ ] **Step 2: Run** the same filters. Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `pio test -e native`.
  - Expected: all pass. Task 6's tests still meet their limits with surveys on.
- [ ] **Step 5: Commit.** "Survey slots: continuous noise sensing at both ends".

---

### Task 8: Firmware integration: driver, settings, commands, stats

**Files:**
- Modify:
  - `firmware/src/sx1280.h/.cpp`;
  - `firmware/src/link_task.cpp`;
  - `firmware/src/settings.h/.cpp`;
  - `firmware/src/radio_test.cpp` (if it calls `configure` with a mode).
- Test: build only (`pio run -e t3s3`). Hardware behaviour is verified in Task 10.

**Interfaces:**
- Produces, in `Sx1280`:
  - `set_step(int)`: SetModulationParams `{phy_step(s).mod_param1, CR 3/4, BT 0.5}`, keeping frequency, power and packet params; standby → modulation → RX;
  - `step()`;
  - `read_rx` keeps the packet-status RSSI on CRC failure;
  - `void set_rssi_offset(int8_t db)`, subtracted from packet RSSI and `noise_rssi`.
- Produces, in `Settings`:
  - `int8_t rate = -1;` (−1 = auto);
  - `uint8_t range_km = 0;`
  - NVS keys `"rate"` and `"range"`.
- Commands:
  - `rate auto|0..3`: in place, no rebuild. On the slave it replies
    `OK rate=<x> (applies when this board is master)`.
  - `range 0..100` → `prop_us = range_km * 3336 / 1000`. Takes effect with a link
    rebuild.
  - `channels`: one line per channel: `mhz score m_avg s_avg m_peak s_peak age_s`.
  - `rtest rssi_offset <dB>`
  - `mode 12|11` keep today's rebuild at 1.3 Mbaud with that CR, and pin the link to
    step 0 with auto off (the `RadioConfig.cr` path). `mode 34` = auto.
- Status:
  - `format_state` adds `rate_step`, `rate_kbps`, `margin_db`, `noise_dbm`,
    `peer_noise_dbm`, `busy_pm`, `peer_busy_pm`, `surveys`.
  - `STATS_COUNTERS` adds `rate_down`, `rate_up`, `rate_up_failed`, `rate_revert`,
    `chan_interference`, `chan_survey_better`.
- Consumes: Tasks 1–7.

- [ ] **Step 1:** Run `cd firmware && pio run -e t3s3`.
  - Expected: FAIL (`Sx1280` doesn't implement the pure virtual `set_step` / `step`).
- [ ] **Step 2: Implement** the driver, settings and commands above.
  - `build_link` no longer uses `timing_for(cr)` for mode 34.
  - It passes `prop_us` and applies `s_set.rate` via `set_rate_pin`.
  - It seeds `ChanScores` from the boot scan as today.
- [ ] **Step 3:** Run `pio run -e t3s3 && pio test -e native`.
  - Expected: build OK, native all pass.
- [ ] **Step 4: Commit.** "Firmware: SX1280 rate steps, rate/range/channels commands,
  rate stats".

---

### Task 9: Host follows the rate

**Files:**
- Modify: `host/rns/FLRCModemInterface.py`, `host/flrc/flrcctl.py`,
  `host/tests/fake_modem.py`, `host/README.md` (Limits section)
- Test: `host/tests/test_credits_and_rns.py`

**Interfaces:**
- Produces:
  - `FLRCModemInterface` polls `device.stats()` every 10 s while online and sets
    `self.bitrate = int(stats["rate_kbps"]) * 1000 * 64 // 100`. 64 % is the measured
    goodput share at step 0: 620 of 975.
  - `flrcctl channels` prints the firmware's `channels` reply.
- Consumes: the `rate_kbps` state key (Task 8).

- [ ] **Step 1: Write the failing test.** `test_bitrate_follows_rate_kbps`: the fake
  modem reports `rate_kbps=244`, and within a poll the interface's `bitrate` equals
  156160.
- [ ] **Step 2: Run.**
  - Run: `.venv/bin/python -m pytest host/tests -k bitrate`
  - Expected: FAIL.
- [ ] **Step 3: Implement.** Make the poll interval a class constant so the test can
  shorten it.
- [ ] **Step 4: Run** `.venv/bin/python -m pytest host/tests`.
  - Expected: all pass.
- [ ] **Step 5: Commit.** "Host: Reticulum bitrate follows the link rate; flrcctl
  channels".

---

### Task 10: Bench calibration, HIL tests, soak

**Files:**
- Modify: `firmware/lib/core/phy_step.cpp` (measured values), `hil/test_radio_hil.py`
- Create: `hil/test_rate_hil.py`, `hil/results/2026-12-18-rate.md`

**Interfaces:** consumes all earlier tasks. Produces the measured `data_pkt_us`,
`ctrl_pkt_us` and `noise_off_db` per step.

- [ ] **Step 1: Flash both boards.**
  - Run `hil/flash_all.sh`, then `hil/deploy_pi.sh`.
  - Expected: both link UP at step 0 within 5 s of boot (`run.py local stats` shows
    `rate_step=0`).
- [ ] **Step 2: Measure.** Parametrise `test_burst_cr34` over steps 0–3. The `rtest`
  burst takes a step argument (add it in `radio_test.cpp`).
  - Record `period_us` for 127 B and 41 B packets.
  - Record the idle `noise_rssi` average per step on a quiet channel.
  - Put measured airtime + 5 % margin and the measured offsets into `phy_step.cpp`.
    Native tests must stay green.
  - Commit "Measured airtimes and noise offsets per rate step".
- [ ] **Step 3: Write `hil/test_rate_hil.py`:**

```python
def test_full_margin_runs_step0_600kbps(): ...           # 60 s one-way: rate_step 0 on both, ≥ 600 kbps, gaps 0
def test_forced_rate_mid_transfer_no_loss(): ...          # local master: --at-cmd "10:rate 3", "20:rate 1", "30:rate auto"; gaps 0, abandoned 0
def test_rssi_offset_steps_down_no_loss(): ...           # Pi: --at-cmd "10:rtest rssi_offset 32"; rate_step ≥ 1 by 15 s, rate_down ≥ 1, gaps 0, abandoned 0
def test_rssi_offset_removed_climbs_back(): ...          # offset 32 then 0 at 40 s: rate_step 0 by 120 s
```

  The `rate` commands go to whichever board reports `role=master`.
- [ ] **Step 4: Run.**
  - Run: `.venv/bin/python -m pytest hil/test_rate_hil.py hil/test_link_hil.py hil/test_channel_hil.py -m hil -s`
  - Expected: all pass.
- [ ] **Step 5: Run a 4 h soak.**
  - Run: `.venv/bin/python hil/soak.py --hours 4 > hil/results/soak-run.log 2>&1`, in
    the background.
  - Expected: 0 failures.
  - Record `rate_*` counters and channel switches per hour in
    `hil/results/2026-12-18-rate.md`.
- [ ] **Step 6: Commit** the results file and `test_rate_hil.py`.

---

## Final checks

- `cd firmware && pio test -e native` → all pass.
- `pio run -e t3s3` → builds.
- `.venv/bin/python -m pytest host/tests` → all pass.
- HIL: `test_rate_hil.py`, `test_link_hil.py`, `test_channel_hil.py`,
  `test_rns_hil.py::test_rncp_1mb` pass.
- 4 h soak: 0 failures, recorded.
