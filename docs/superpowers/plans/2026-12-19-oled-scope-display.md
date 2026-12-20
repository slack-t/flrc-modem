# OLED Scope Display Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the text status screen on the 128×64 SSD1306 with the "Scope" layout, without changing anything the radio or the data path does.

**Architecture:**

- A pure renderer `scope_render(const ScopeModel&, uint8_t* fb)` in `lib/core`. It has no hardware dependencies and is pixel-tested on the host.
- The link task adds a few values it already holds to its existing 100 ms status snapshot, plus a once-a-second copy of 40 per-channel noise values.
- `oled.cpp` keeps I2C, history and blink. It fills the model from the snapshot, renders and flushes.

**Tech Stack:** ESP-IDF via PlatformIO (`t3s3`), Unity host tests (`native`), pytest HIL in `hil/`.

**Spec:** `docs/superpowers/specs/2026-12-19-oled-scope-display-design.md`

## Global Constraints

- **Hard rule:** the display must not affect data transfer or any other radio function in any way.
  - The display task runs on core 0 at **priority 1**, below every host task (6–12).
  - The display never calls `Link`, `ChanScores` or the radio. It reads only `link_get_status()` and `g_stats`.
  - The link task adds at most a 40-value noise copy once per second. Its worst-case cost is exposed as stats key `disp_copy_us`, which must be ≤ 100 on the board.
- **Refresh:** twice a second (500 ms), the same I2C load as today.
- **Frame buffer:** SSD1306 page layout, 1024 bytes. Byte `(y/8)*128 + x`, bit `y%8`.
- **Font:** the existing 5×7 font. A glyph is 6 px wide including its blank column, rows y..y+6. No graphics library.
- **Labels, copied exactly:**
  - `MASTER CH2460` / `SLAVE CH2460` / `RDV CH2460`;
  - `RSSI -69`, `RSSI --`;
  - `MARGIN`, `31DB`;
  - `975 KBPS`;
  - `RX`, `LOSS`.
- **Missing display:** if there is no display or I2C fails, the firmware behaves exactly as without a display.

## Review Focus

1. RSSI of −100 dBm or lower makes the top line too wide. It must not overlap the role/channel label; the space is dropped (`RSSI-100`).
2. Margin outside 0–40 dB (negative, or above 99): the needle clamps to the ruler ends and the text stays 4 chars (`-5DB`, `99DB`).
3. Loss of 10 % or more, up to 100 %: the `LOSS` text stays inside the 7-char column (`LOSS13%`, capped at `LOSS99%`).
4. The current channel is not in the 2402–2480 table (odd rendezvous): no marker, and no write outside the buffer.
5. An idle link (all trace samples 0): a flat trace on the baseline, with no division by zero.

---

### Task 1: Scope renderer

**Files:**
- Create: `firmware/lib/core/font5x7.h` (move `kFont` out of `src/oled.cpp`; `inline constexpr uint8_t kFont5x7[95][5]`)
- Create: `firmware/lib/core/scope_view.h`, `firmware/lib/core/scope_view.cpp`
- Modify: `firmware/src/oled.cpp` (use `kFont5x7` from the header, delete its local copy)
- Test: `firmware/test/test_scope_view/test_scope_view.cpp`

**Interfaces:**
- Produces:
```cpp
constexpr int kScopeTrace = 40;
constexpr int8_t kNoiseNone = INT8_MIN;           // channel never measured
struct ScopeModel {
    bool up = false, master = false, blink_on = true;
    uint16_t chan_mhz = 0;
    int8_t rssi = 0;
    int step = kSlowestStep;
    int margin_db = 0;
    uint16_t loss_pm = 0;                          // per mille
    uint16_t rx_kbps = 0;
    uint16_t trace[kScopeTrace] = {};              // oldest first
    int trace_len = 0;                             // newest sample is trace[trace_len-1]
    int8_t chan_noise[ChanScores::kCount];         // dBm or kNoiseNone
    ScopeModel();                                  // sets every chan_noise to kNoiseNone
};
void scope_render(const ScopeModel& m, uint8_t* fb);   // fb: 1024 bytes, cleared first
```

**Geometry (pinned, because the tests check these pixels):**

| Element | Placement |
|---|---|
| Corners | Pixels (0..3,0), (0,0..3) and the mirror images at the other three corners. |
| Top line | Text at y=1. Left label starts at x=1. The RSSI text is right-aligned so its last lit column is x=126. If RSSI ≤ −100, it is written `RSSI-100`. When down: `RDV CH%u` (only when `blink_on`) and `RSSI --`. |
| Rate | Doubled glyphs (each font pixel 2×2) at (2,10): `S0`..`S3`, or `--` when down. |
| Ladder | 4 squares 7×7 at x = 30+10k, y = 13..19. Square k stands for step 3−k and is filled when k ≤ 3−step; otherwise only its 1 px border is drawn. All outlines when down. |
| KBPS | `%u KBPS` of `phy_step(step).coded_kbps`, right-aligned to x=126 at y=14; `-- KBPS` when down. |
| Margin | `MARGIN` at (0,27). Ruler line y=33, x 38..98. Ticks at y 31..32 for x 38, 53, 68, 83, 98. Needle at x = 38 + clamp(margin,0,40)·60/40, lit for y 27..33. Value right-aligned to x=126 at y=27: `%dDB` clamped to −9..99, `--` when down (and no needle). |
| Trace | Sample i drawn as 2 px columns at x = 2·(i + 40 − trace_len), so the newest is at x 78..79. Top at y = 52 − round(v·15/scale), with scale = max(peak of samples, 100). Filled down to y 51. A 0 sample draws nothing. Dotted baseline at y 52 on even x. |
| Divider | Dotted, x=83, y 37..52, on even y. |
| RX/LOSS | `RX %u` at (86,37). `LOSS%u%%` at (86,45), with a space after LOSS when the percent is below 10; percent = (loss_pm+5)/10, capped at 99. |
| Spectrum | Channel i: 2 px column at x = 4+3i, height h = clamp((noise+105)/5 + 1, 1, 6), rows 61−h..60, lit where (x+y) is even. `kNoiseNone`: nothing. |
| Marker | For index = `ChanScores::index(chan_mhz)` ≥ 0: y=63 at x 4+3i..6+3i, and y=62 at x 5+3i. |

- [ ] **Step 0: Take the throughput baseline before any change**

The boards already run the branch firmware (commit `08d1c37`, which matches `1934e9b`), so nothing needs to be flashed.

- Run `.venv/bin/python -m pytest hil/test_link_hil.py::test_goodput_one_way_long hil/test_link_hil.py::test_bidirectional -s` **3 times**.
- Write each run's `goodput_kbps`, `abandoned` and `ingress_overrun` into a new `hil/results/2026-12-19-display.md`, under "Baseline".

Expected: all 6 runs pass. These numbers are the baseline for Task 3.

- [ ] **Step 1: Write the failing tests**

The test file holds its own helpers:

- `px(fb,x,y)`;
- `text_at(fb,x,y,s)`, which compares every glyph pixel of `s` (5 columns × 7 rows per char, 6 px pitch) against `kFont5x7`;
- `model()`, which returns (from a default `ScopeModel`) a linked master on 2460, RSSI −69, step 0, margin 31, loss 0, rx 812, with all noise `kNoiseNone`.

```cpp
void test_corner_brackets()        // px (0,0),(3,0),(0,3),(127,0),(124,0),(0,63),(127,60),(124,63) lit
void test_top_line_master()        // text_at(1,1,"MASTER CH2460") && text_at(80,1,"RSSI -69")
void test_top_line_slave()         // master=false → text_at(1,1,"SLAVE CH2460")
void test_rdv_blinks()             // up=false, blink_on=true → text_at(1,1,"RDV CH2460"); blink_on=false →
                                   //   no lit px in x 1..77, y 1..7; both → text_at(86,1,"RSSI --")
void test_rssi_minus_100_fits()    // rssi=-100 → text_at(80,1,"RSSI-100") && text_at(1,1,"MASTER CH2460")
void test_ladder_step2()           // step=2: interiors (33,16),(43,16) lit; (53,16),(63,16) clear; border (60,13) lit
void test_kbps_text()              // step 0 → text_at(80,14,"975 KBPS"); step 3 → text_at(80,14,"244 KBPS")
void test_margin_needle()          // margin 20 → px (68,27) lit, (67,27),(69,27) clear; text_at(104,27,"20DB")
void test_margin_clamps()          // margin -5 → needle x 38, text_at(104,27,"-5DB"); 150 → needle x 98, text_at(104,27,"99DB")
void test_down_shows_dashes()      // up=false → text_at(86,14,"-- KBPS"); text_at(116,27,"--"); no lit px x39..97 y27..29
void test_trace_scales_to_peak()   // len 40, trace[39]=500, trace[20]=250 → (78,37),(79,37) lit; (40,44) lit, (40,43) clear
void test_trace_short_is_right_aligned() // len 1, trace[0]=100 → (78,37) lit, (0..77, 37..51) all clear
void test_trace_idle_is_flat()     // len 40 all 0 → no lit px x0..79 y37..51; (0,52),(2,52) lit, (1,52) clear
void test_rx_loss_column()         // text_at(86,37,"RX 812"); loss 30 → "LOSS 3%"; 125 → "LOSS13%"; 1000 → "LOSS99%"
void test_spectrum_heights()       // noise[30]=-75 → column x 94 has a lit px in y 55..56; noise[10]=-105 →
                                   //   only y 60 can be lit at x 34..35; noise[5]=kNoiseNone → x 19..20, y 55..60 clear
void test_channel_marker()         // 2460 → index 29: (91,63),(92,63),(93,63),(92,62) lit
void test_marker_off_table()       // chan 2401 → y 62..63 all clear
```

Bodies are the assertions above, using the pixel numbers exactly as given.

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cd firmware && pio test -e native -f test_scope_view`
Expected: FAIL to compile, with "scope_view.h: No such file".

- [ ] **Step 3: Move the font and implement `scope_render` in `lib/core/scope_view.cpp`**

- Use private helpers `glyph`, `text`, `text_right`, `big_text`, `rect` and `hline`/`vline`, all bounds-checked: writes outside 128×64 are dropped.
- `oled.cpp` keeps drawing the old screen in this task, with `kFont5x7`.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `cd firmware && pio test -e native -f test_scope_view`
Expected: all 17 tests PASS.

- [ ] **Step 5: Run the full native suite and the build**

Run: `cd firmware && pio test -e native && pio run -e t3s3`
Expected: every suite passes (167 + 17), and the build reports SUCCESS.

- [ ] **Step 6: Commit**

```bash
git add firmware/lib/core/font5x7.h firmware/lib/core/scope_view.h firmware/lib/core/scope_view.cpp firmware/src/oled.cpp firmware/test/test_scope_view
git commit -m "Display: Scope renderer, pixel-tested on the host"
```

### Task 2: Status values for the display

**Files:**
- Modify: `firmware/lib/core/chanscore.h`, `firmware/lib/core/chanscore.cpp`
- Modify: `firmware/lib/core/link.h`
- Modify: `firmware/src/link_task.h`, `firmware/src/link_task.cpp`
- Test: `firmware/test/test_chanscore/test_chanscore.cpp`

**Interfaces:**
- Consumes: `kNoiseNone`, `ChanScores::kCount` (Task 1).
- Produces:
  - `bool ChanScores::display_noise(uint16_t mhz, int step, int8_t& out) const`: the worse (higher) known end's smoothed average at `step`, rounded and clamped to −127..0; false when neither end is known.
  - `int Link::margin_db() const { return policy_.last_margin_db(); }`
  - `uint16_t Link::loss_pm() const { return loss_pm_; }`
  - `LinkStatus` gains these fields:
    - `int8_t step`;
    - `int16_t margin_db`;
    - `uint16_t loss_pm`;
    - `uint64_t delivered_bytes`;
    - `int8_t chan_noise[ChanScores::kCount]`, initialised to `kNoiseNone`.

- [ ] **Step 1: Write the failing tests** in `test_chanscore.cpp`

```cpp
void test_display_noise_takes_worse_end()  // on_survey(2420, 0, 0, -100, -100, 0); on_survey(2420, 1, 0, -90, -90, 0)
                                           // → display_noise(2420, 0, v) true, v == -90
void test_display_noise_converts_step()    // one sample at step 0, -100 → at step 3, v == -109 (noise_off -9)
void test_display_noise_unknown()          // fresh ChanScores → display_noise(2430, 0, v) false
```

- [ ] **Step 2: Run them to verify they fail**

Run: `cd firmware && pio test -e native -f test_chanscore`
Expected: FAIL to compile, with "no member named 'display_noise'".

- [ ] **Step 3: Implement `display_noise`**

Use `end_noise` for both ends and take the larger average.

- [ ] **Step 4: Run them to verify they pass**

Run: `cd firmware && pio test -e native -f test_chanscore`
Expected: PASS.

- [ ] **Step 5: Add the `Link` accessors and fill `LinkStatus` in the link task's existing snapshot block (`link_task.cpp`, the block that sets `ls.up` … `ls.rssi`)**

- `step`, `margin_db`, `loss_pm` and `delivered_bytes` are copied on every snapshot.
- `chan_noise` is refreshed only every 10th snapshot (once a second), into a static `int8_t s_noise[40]` before the mutex is taken. Only the `memcpy` happens under the mutex.
- Time the noise refresh with `esp_timer_get_time()`. Keep the maximum in a static `s_disp_copy_us_max` and append `disp_copy_us=%u` to `stats_extra`.

- [ ] **Step 6: Run the full native suite and the build**

Run: `cd firmware && pio test -e native && pio run -e t3s3`
Expected: all suites pass; build SUCCESS.

- [ ] **Step 7: Commit**

```bash
git add firmware/lib/core/chanscore.h firmware/lib/core/chanscore.cpp firmware/lib/core/link.h firmware/src/link_task.h firmware/src/link_task.cpp firmware/test/test_chanscore
git commit -m "Link: status snapshot carries step, margin, loss and channel noise for the display"
```

### Task 3: Scope screen on the board, with a no-impact check

**Files:**
- Modify: `firmware/src/oled.cpp`
- Modify: `hil/results/2026-12-19-display.md` (created in Task 1 Step 0)

**Interfaces:**
- Consumes: `ScopeModel`, `scope_render` (Task 1); `LinkStatus` fields (Task 2).

- [ ] **Step 1: Rewrite `oled_task` in `oled.cpp`**

- Loop every 500 ms with `vTaskDelayUntil`.
- Copy `LinkStatus` and fill a static `ScopeModel`:
  - `rx_kbps` = (delivered_bytes − previous) × 8 / 500;
  - push it into the 40-sample trace (shift left when full);
  - `blink_on` toggles every loop.
- Call `scope_render(model, s_fb + 1)`, then `flush()`.
- Change the task priority in `xTaskCreatePinnedToCore` from 2 to **1** (core 0 unchanged).
- Leave the probe-and-return path for a missing display unchanged.
- Delete the old text screen code (`text()`, `kCols`).

- [ ] **Step 2: Build, flash both boards and deploy**

Run: `cd firmware && pio run -e t3s3 && cd .. && hil/flash_all.sh`
Expected: build SUCCESS, both boards flashed, and the link comes up (`hil/run.py local stats` shows `link=UP`).

- [ ] **Step 3: Repeat the throughput runs with the new screen**

Run the same two tests 3 times, as in Task 1 Step 0. Then read `disp_copy_us` from `hil/run.py local stats` and `hil/run.py pi stats`.

Expected:
- all runs pass, with `abandoned=0` and `ingress_overrun=0`;
- the mean `goodput_kbps` of each test is within the spread of the baseline runs, and no more than 2 % below the baseline mean;
- `disp_copy_us` ≤ 100 on both boards.

Record everything in the results file. If any check fails, stop and debug: the hard rule is broken.

- [ ] **Step 4: Run the rate and channel HIL set**

Run: `.venv/bin/python -m pytest hil/test_rate_hil.py hil/test_channel_hil.py -s`
Expected: same pass set as in `hil/results/2026-12-18-rate.md` (all pass).

- [ ] **Step 5: Check the screen states on the boards**

Ask the user for a photo or a description of each of these states:
- linked master (laptop board) and linked slave (Pi board);
- searching with `RDV` blinking (unplug the peer's antenna or power off the Pi board);
- step 3 during `fade_db` (`hil/test_rate_hil.py::test_rssi_offset_steps_down_no_loss`).

Note the user's answers in the results file.

Expected: the layout matches the spec, and the user accepts it.

- [ ] **Step 6: Commit**

```bash
git add firmware/src/oled.cpp hil/results/2026-12-19-display.md
git commit -m "Display: Scope screen; throughput unchanged against the baseline"
```

## Final checks

- `cd firmware && pio test -e native`: all suites pass.
- `.venv/bin/python -m pytest host/tests`: 15/15.
- `.venv/bin/python -m pytest hil/test_rns_hil.py::test_rncp_1mb -s`: PASS.
