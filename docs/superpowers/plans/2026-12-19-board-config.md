# Board Configuration Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Restrict the link to a fixed channel or an allowed channel list, support the PA board's switch pins and power range, and add `flrcctl config` to read and set a board's settings over USB.

**Architecture:** Two pure modules in `lib/core` (channel list parsing, board/power mapping) are tested on the host. The allowed mask is enforced in `ChanScores::best` on the master and in the slave's switch handling in `Link`. The firmware's link task wires the settings, commands and the PA pins. A pure Python module computes the safe command order for `flrcctl config`.

**Tech Stack:** ESP-IDF C++ (PlatformIO, `pio test -e native` with Unity), Python 3 (`pytest`), HIL tests in `hil/`.

**Spec:** `docs/superpowers/specs/2026-12-19-board-config-design.md`

## Global Constraints

- Channel grid: 2402, 2404, … 2480 MHz (40 channels, `ChanScores::kFirst/kStep/kCount`). Bit `i` of a mask = channel `2402 + 2·i`.
- `wifi-gaps` = 2424, 2450, 2474, 2476, 2478. `all` = all 40.
- Rendezvous must be on the grid and inside the list.
- PA pins: RXEN = GPIO 21, TXEN = GPIO 10; driven unless the board is `std`.
- Power = output dBm. `std`: −18…+13, chip = output. `pa`: −1…+20, chip = output − 17. `unset`: −18…+3, chip = output.
- The chip never exceeds +3 dBm on `pa` or `unset`.
- Each board configured over its own USB port only.
- Hard rule from earlier work: none of this may slow the data path; HIL goodput stays within the run-to-run spread.
- Commits end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Branch `flrc-rns-modem`; no push.

## Correction to the spec (ruled while planning)

The spec says a slave refusing a forbidden switch makes the link drop back to the rendezvous channel. In the code the master only switches after the slave echoes (`master_switch_due`), so a refusing slave would instead leave the master's switch pending forever and block all later rate and channel changes. The plan therefore has the master **give up an unechoed switch after `kSwGiveUp = 8` postponements**, count it in a new stat `sw_refused`, and penalise that channel (`scores_.on_interference`). The link stays on its current, allowed channel. Cost if wrong: a switch lost to 8 announcements in a row of heavy loss is dropped, and the policy simply decides again.

## Review Focus

1. Reversed range, spaces, trailing comma or duplicate in a chanlist spec → refused (reversed, spaces, trailing comma) or merged (duplicate), never a partial mask. (Task 1 tests.)
2. A stored mask that lacks the stored rendezvous (older or hand-edited NVS) → at boot the rendezvous bit is added, the link still starts. (Task 4 step.)
3. Changing `board pa` → `board std` (or back) with a stored power outside the new range → power clamped and reported in the reply. (Task 3 test, Task 4 command.)
4. New rendezvous outside the old list and old rendezvous outside the new list → `flrcctl config` still reaches the target without an `ERR`. (Task 5 test.)
5. A slave that refuses a switch must not block later rate changes on the master. (Task 2 test.)

---

### Task 1: Channel list parsing (`chanlist`)

**Files:**
- Create: `firmware/lib/core/chanlist.h`, `firmware/lib/core/chanlist.cpp`
- Test: `firmware/test/test_chanlist/test_chanlist.cpp`

**Interfaces:**
- Produces:
  - `constexpr uint64_t kChanAll = (1ULL << 40) - 1;`
  - `constexpr uint64_t kChanWifiGaps` (bits of 2424, 2450, 2474, 2476, 2478)
  - `int chan_bit(uint16_t mhz);` → 0..39, or −1 off the grid
  - `bool chanlist_has(uint64_t mask, uint16_t mhz);`
  - `bool chanlist_parse(const char* spec, uint64_t& out);` → false leaves `out` unchanged
  - `void chanlist_format(uint64_t mask, char* out, size_t cap);` → `"all"`, or ascending items joined by `,`, consecutive channels as `a-b`

- [ ] **Step 1: Write the failing tests**

```cpp
void test_single_channel()      // "2460" → mask == 1<<29
void test_range_and_list()      // "2424,2450,2474-2478" == kChanWifiGaps
void test_keywords()            // "all" == kChanAll; "wifi-gaps" == kChanWifiGaps
void test_refuses_bad_specs()   // "", "2461", "2400", "2482", "2470-2440", "2424,", "2424, 2450", "abc", "2424-"
                                //   → false and out unchanged (pre-set to 0x5)
void test_duplicates_merge()    // "2460,2460,2458-2460" == bits of 2458, 2460
void test_format()              // kChanAll → "all"; kChanWifiGaps → "2424,2450,2474-2478";
                                //   1<<29 → "2460"; format(parse(s)) == s for each of these
void test_has()                 // has(kChanWifiGaps, 2450) true, 2452 false, 2451 false
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cd firmware && pio test -e native -f test_chanlist`
Expected: FAIL to compile, "chanlist.h: No such file".

- [ ] **Step 3: Implement `chanlist.h/.cpp`**

Strict tokenizer: items separated by single commas, no spaces; each item `MHZ` or `MHZ-MHZ` with low ≤ high, both on the grid.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `cd firmware && pio test -e native -f test_chanlist`
Expected: 7 tests PASS.

- [ ] **Step 5: Commit**

```bash
git add firmware/lib/core/chanlist.h firmware/lib/core/chanlist.cpp firmware/test/test_chanlist
git commit -m "Core: channel list parsing and formatting"
```

### Task 2: Enforce the allowed mask in channel choice and switches

**Files:**
- Modify: `firmware/lib/core/chanscore.h/.cpp`, `firmware/lib/core/link.h/.cpp`, `firmware/lib/core/stats.h`
- Test: `firmware/test/test_chanscore/test_chanscore.cpp`, `firmware/test/test_link_sim/test_link_sim.cpp`

**Interfaces:**
- Consumes: `chanlist_has`, `kChanAll` (Task 1).
- Produces:
  - `void ChanScores::set_allowed(uint64_t mask);` (default `kChanAll`) and `bool ChanScores::allowed(uint16_t mhz) const;`
  - `void Link::set_allowed(uint64_t mask);` (forwards to `scores_`; call right after construction)
  - `static constexpr int Link::kSwGiveUp = 8;` and stat `X(sw_refused)` (after `X(chan_revert)` in `stats.h`)

- [ ] **Step 1: Write the failing tests**

```cpp
// test_chanscore.cpp
void test_best_skips_disallowed()     // seed 2440 quiet (-100), 2460 noisy (-60), others -60;
                                      //   set_allowed(bits 2460, 2470) → best(…, exclude 2460) never returns 2440;
                                      //   with 2470 at -100 it returns 2470
void test_single_channel_never_moves() // set_allowed(1<<29) → best(…, 2460) == 0 whatever the scores

// test_link_sim.cpp
void test_link_stays_in_allowed_channels()
    // Sim(0,0,0,-1) (automatic rate and channel); both links set_allowed(bits 2440,2460,2470);
    // air.radio(0/1).set_noise(2460,-60) and set_noise(2402..2438,-100) so the quiet channels lie
    // outside the list → run 30 s in 10 ms slices; a and b freq always in {2440,2460,2470}
void test_slave_refuses_forbidden_switch()
    // Sim(0,0,0,-1); master allowed kChanAll, slave allowed only 2460; set_noise(2460,-60) on both
    // radios so the master wants to move → both stay on 2460 for 20 s; a's sw_refused >= 1; then
    // a->set_rate_pin(2) and s.run_until_step(2, +5 s) is true (switches not blocked)
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cd firmware && pio test -e native -f test_chanscore -f test_link_sim`
Expected: FAIL to compile (`set_allowed` undefined).

- [ ] **Step 3: Implement**

- `ChanScores::best` skips channels with `!allowed(mhz)`.
- Slave branch in `Link` (the `c.is_master` handling): a CHANNEL switch to a channel `!scores_.allowed(...)` is treated as no switch (`sw_pending_ = false`), so nothing is echoed.
- `master_switch_due`: count postponements of the current switch; at `kSwGiveUp` cancel it (`sw_pending_ = sw_echoed_ = false`), `sw_refused_++`, and for a CHANNEL switch call `scores_.on_interference(sw_to_, now_us)`. Reset the count when a new switch is announced.
- `fill_stats` copies `sw_refused_`.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `cd firmware && pio test -e native`
Expected: every suite passes (194 + 7 + 4).

- [ ] **Step 5: Commit**

```bash
git add firmware/lib/core firmware/test/test_chanscore firmware/test/test_link_sim
git commit -m "Link: channel choice and switches stay inside the allowed list"
```

### Task 3: Board type and power mapping

**Files:**
- Create: `firmware/lib/core/board.h`, `firmware/lib/core/board.cpp`
- Test: `firmware/test/test_board/test_board.cpp`

**Interfaces:**
- Produces:
  - `enum class Board : uint8_t { UNSET = 0, STD = 1, PA = 2 };`
  - `constexpr int kPaGainDb = 17, kPaChipMaxDbm = 3;`
  - `void power_range(Board b, int& lo, int& hi);`
  - `int clamp_power(Board b, int out_dbm);`
  - `int8_t chip_dbm(Board b, int out_dbm);` (clamps first)
  - `const char* board_name(Board b);` → `"unset"|"std"|"pa"`; `bool parse_board(const char* s, Board& out);` (`std|pa` only)

- [ ] **Step 1: Write the failing tests**

```cpp
void test_ranges()        // STD -18..13, PA -1..20, UNSET -18..3
void test_chip_mapping()  // chip(STD,13)==13; chip(PA,20)==3; chip(PA,-1)==-18; chip(UNSET,3)==3
void test_never_over_pa_limit() // for out in -30..30: chip(PA,out) <= 3 && chip(UNSET,out) <= 3 && >= -18
void test_clamp()         // clamp(STD,20)==13; clamp(PA,-18)==-1; clamp(UNSET,13)==3
void test_parse_board()   // "std"→STD, "pa"→PA, "unset"/"PA"/"" → false
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cd firmware && pio test -e native -f test_board`
Expected: FAIL to compile, "board.h: No such file".

- [ ] **Step 3: Implement `board.h/.cpp`**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `cd firmware && pio test -e native -f test_board`
Expected: 5 tests PASS.

- [ ] **Step 5: Commit**

```bash
git add firmware/lib/core/board.h firmware/lib/core/board.cpp firmware/test/test_board
git commit -m "Core: board type and output-power mapping"
```

### Task 4: Firmware wiring: settings, commands, PA pins

**Files:**
- Modify: `firmware/src/settings.h/.cpp`, `firmware/src/link_task.cpp`, `firmware/src/sx1280.h/.cpp`

**Interfaces:**
- Consumes: Tasks 1–3.
- Produces (board commands, replies start with `OK` or `ERR`):
  - `chanlist <spec>` → `OK chanlist=<formatted>`; `ERR` if unparsable or the current rdv is not in it. Restarts the link (`s_restart`).
  - `board std|pa` → `OK board=<b> power=<out> chip=<chip>`; clamps the current power into the new range; restarts the link.
  - `power <dBm>` → range from `power_range(board)`; `ERR usage: power <lo>..<hi>`; reply `OK power=<out> chip=<chip>`.
  - `rdv <MHz>` → `ERR` unless on the grid and in the chanlist.
  - `config` → `OK role=<r> cr=<cr> rate=<auto|0..3> range=<km> rdv=<MHz> chanlist=<formatted> board=<b> power=<out> chip=<chip>`
  - `Settings` gains `uint64_t chan_mask = kChanAll; Board board = Board::UNSET;`; NVS keys `chans` (u64), `board` (u8); `power` loads −18..20.
  - `void Sx1280::set_pa(bool on);`

- [ ] **Step 1: Settings load/save**

Load: a stored mask of 0 or with bits above 39 is ignored; if the stored rdv is not in the mask, add its bit (Review Focus 2); power is clamped with `clamp_power(board, …)`.

- [ ] **Step 2: PA pins in `Sx1280`**

`set_pa(true)` configures GPIO 21 and 10 as outputs. With PA on: `start_rx` sets RXEN 1 / TXEN 0; `tx_burst` sets RXEN 0 / TXEN 1 before the first `OP_SET_TX`. `set_pa(false)` leaves both pins untouched (inputs). Link start calls `set_pa(board != STD)` before `configure`, and `RadioConfig.power_dbm = chip_dbm(board, power)`; `cmd_power` applies `chip_dbm` the same way.

- [ ] **Step 3: Commands and link start**

Add `chanlist`, `board`, `config`; change `power` and `rdv` as above; `Link::set_allowed(s_set.chan_mask)` right after the link is constructed; `chanlist` and `board` added to the existing `s_state` line (`chanlist=… board=… chip=…`).

- [ ] **Step 4: Build and run the native suite**

Run: `cd firmware && pio test -e native && pio run -e t3s3`
Expected: all suites pass; build SUCCESS.

- [ ] **Step 5: Flash and check the commands on both boards**

Run: `hil/flash_all.sh`, then on each board via `.venv/bin/python hil/run.py <local|pi> cmd "<line>"`: `config`; `chanlist 2461` (ERR); `chanlist 2440` (ERR: rdv 2460 not in it); `power 20` (ERR on unset); `board std`; `power 13` (OK); `power -18`; `config`.
Expected: replies as listed, link UP again after each restart, `config` shows `board=std power=-18 chip=-18 chanlist=all rdv=2460`. Do not `save` (the boards keep their stored settings).

- [ ] **Step 6: Commit**

```bash
git add firmware/src
git commit -m "Firmware: chanlist, board and config commands; PA switch pins"
```

### Task 5: `flrcctl config`

**Files:**
- Create: `host/flrc/config.py`, `host/tests/test_config.py`
- Modify: `host/flrc/flrcctl.py`, `host/README.md`

**Interfaces:**
- Consumes: the `config` reply and commands of Task 4.
- Produces:
  - `parse_config(reply: str) -> dict` (keys of the `config` line; raises `ValueError` on a non-`OK` reply)
  - `chan_set(spec: str) -> set[int]` and `chan_spec(chans: set[int]) -> str` (same rules as Task 1, incl. `all`, `wifi-gaps`)
  - `plan_commands(cur: dict, want: dict) -> list[str]` — `want` holds only the options given (`board`, `power`, `chanlist`, `rdv`, `role`, `mode`, `rate`, `range`)
  - CLI: `flrcctl config [--board std|pa] [--power N] [--chanlist SPEC] [--rdv MHZ] [--role R] [--mode CR] [--rate R] [--range KM] [--save]`

- [ ] **Step 1: Write the failing tests**

```python
def test_parse_config(): # "OK role=auto cr=34 rate=auto range=0 rdv=2460 chanlist=all board=unset power=-18 chip=-18"
                         #   → d["rdv"] == "2460", d["chanlist"] == "all"
def test_chan_roundtrip(): # chan_spec(chan_set("2424,2450,2474-2478")) == "2424,2450,2474-2478"; chan_set("wifi-gaps") same set
def test_board_before_power(): # plan(cur, {"power": 10, "board": "pa"}) == ["board pa", "power 10"]
def test_rdv_inside_old_list_goes_first(): # cur all/2460, want chanlist 2440-2450, rdv 2450
                                           #   → ["rdv 2450", "chanlist 2440-2450"]
def test_rdv_outside_both_lists(): # cur chanlist 2460 rdv 2460; want chanlist 2424,2450 rdv 2450
                                   #   → ["chanlist 2424,2450,2460", "rdv 2450", "chanlist 2424,2450"]
def test_nothing_to_do(): # plan(cur, {}) == []
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `.venv/bin/python -m pytest host/tests/test_config.py -q`
Expected: FAIL, `ModuleNotFoundError: flrc.config`.

- [ ] **Step 3: Implement `config.py` and the CLI subcommand**

Order: `board`, `power`, then the chanlist/rdv sequence (rdv first if the new rdv is in the old list; else chanlist first if the old rdv is in the new list; else the 3-step sequence via the union), then `role`, `mode`, `rate`, `range`, then `save` if `--save`. The CLI reads `config`, sends the plan, stops and returns 1 at the first `ERR` (printing it), then prints the final `config` as a two-column table.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `.venv/bin/python -m pytest host/tests -q`
Expected: all pass (15 + 6).

- [ ] **Step 5: README and commit**

README `flrcctl` section: the `config` example from the spec, and "set the same chanlist and rdv on both boards".

```bash
git add host/flrc/config.py host/flrc/flrcctl.py host/tests/test_config.py host/README.md
git commit -m "flrcctl config: read and set a board's settings in a safe order"
```

### Task 6: On-board checks

**Files:**
- Create: `hil/test_config_hil.py`, `hil/results/2026-12-19-board-config.md`

- [ ] **Step 1: Write the HIL tests**

```python
def test_fixed_channel_holds()   # both boards: rdv 2450 then chanlist 2450 via hil/run.py cmd (no save);
                                 #   60 s tput both ways; every stats sample chan == 2450 on both
def test_allowed_list_holds()    # both: --chanlist 2440-2460; 120 s tput; every sample chan in 2440..2460
def test_mismatch_never_leaves_slave_list()  # master all, slave 2460 only; 60 s; slave chan always 2460,
                                             #   link UP at the end; print the master's sw_refused for the results doc
```

Each test restores `chanlist all` and `rdv 2460` in a `finally`.

- [ ] **Step 2: Run them and the existing suites**

Run: `.venv/bin/python -m pytest hil/test_config_hil.py -m hil -s && FLRC_LONG_SECONDS=120 .venv/bin/python -m pytest hil/test_link_hil.py -m hil -s`
Expected: 3/3 and 8/8 pass; one-way goodput within the spread of `2026-12-19-torn-rx.md` (≈598 kbps).

- [ ] **Step 3: Record and commit**

Results doc: the runs, the goodput comparison, and "PA board: pins and power not yet checked on hardware; amplifier gain 17 dB is an estimate".

```bash
git add hil/test_config_hil.py hil/results/2026-12-19-board-config.md
git commit -m "HIL: channel restriction holds on the boards"
```

## Final checks

- `cd firmware && pio test -e native`: all suites pass.
- `.venv/bin/python -m pytest host/tests`: all pass.
- PA board (when the user connects it): `board pa`, `power -1`, link comes up with a plain board; noted in the results doc.
