# Board configuration on the boards (2026-12-20)

Firmware with `chanlist`, `board`, `config`, the stricter `power`/`rdv`, the PA switch
pins and the master's give-up on unechoed switches (`sw_refused`). Both boards plain
T3S3 SX1280, set to `board std` in RAM, power −10 dBm, nothing saved.

## Commands (Task 4, both boards)

| Command | Reply |
|---|---|
| `config` (fresh boot) | `OK role=auto cr=34 rate=auto range=0 rdv=2460 chanlist=all board=unset power=-10 chip=-10` |
| `chanlist 2461` | `ERR usage: chanlist all\|wifi-gaps\|MHZ[-MHZ][,...]` |
| `chanlist 2440` | `ERR rdv 2460 is not in that list: set rdv first` |
| `power 20` (unset) | `ERR usage: power -18..3 (board unset)` |
| `board std` | `OK board=std power=-10 chip=-10` |
| `power 13` / `power -18` | `OK power=13 chip=13` / `OK power=-18 chip=-18` |

Link UP on both after each restart.

## `hil/test_config_hil.py`: 3/3 passed (288 s)

STATS sampled every second on both ends during traffic; boards set with `flrcctl config`.

| Test | Channels seen | Traffic |
|---|---|---|
| Fixed channel 2450 (both) | laptop [2450], Pi [2450] | two-way 60 s: 301.0 / 318.5 kbps, 0 gaps |
| Allowed list 2440–2460 (both) | laptop [2460], Pi [2460] | one-way 120 s: 599.9 kbps (602 over the window), 0 gaps, all SDUs |
| Laptop (master) `all`, Pi (slave) `2460` | laptop [2460], Pi [2460] | one-way 60 s: 594.5 kbps, 0 gaps; master `sw_refused=1` |

The bench is quiet enough that the 2440–2460 list never needed a move; the channel
choice inside a list is covered by the simulator (`test_link_stays_in_allowed_channels`).

## Existing suites

`test_link_hil.py` (one-way 120 s) + `test_channel_hil.py`: 9/9 passed. The channel test
now starts on 2438 MHz (inside Wi-Fi channel 6): 2437 is off the 2 MHz grid and the
board refuses it as rendezvous now. It settled on 2402 after 3 s; 590.4 kbps, 1.35 % loss.

| Goodput | Before (CRC-16, `2026-12-19-torn-rx.md`) | Now |
|---|---|---|
| One-way 120 s | 598.3 / 598.8 kbps | 599.2 kbps (repeat run) |
| Two-way laptop / Pi rx | 298.4 / 316.9, 299.3 / 317.5 | 301.4 / 319.1 |

The first one-way run in the suite gave 547 kbps: it started right after the config tests
had restarted the link, while it was still climbing from the slowest step (as "run 1"
in the earlier results). The repeat gave 599.2 kbps. No slowdown of the data path.

## PA board (2026-12-20)

A new T3S3 SX1280-PA board on the laptop (slave), flashed fresh (NVS empty: board
`unset`, power -18); the Pi keeps its plain board (master, -10 dBm). Both on 2460, about
1 m apart on the bench. RSSI is what the Pi hears from the PA board:

| laptop setting | chip dBm | Pi hears | note |
|---|---|---|---|
| unset, power -18 | -18 | -51 | link up straight after flashing |
| unset, power -1 | -1 | -35 | +16 dB for +17 dB at the chip |
| unset, power 3 | 3 | -34 | Pi receiver close to its top at this range |
| pa, power -1 | -18 | -52 | `OK board=pa power=-1 chip=-18` (clamped up from -18) |
| pa, power 5 | -12 | -44 | |
| pa, power 10 | -7 | -41 | |
| std, power -1 | -1 | -36 | laptop link DOWN: switch pins released, no receive path |

- `board pa` replies and clamps as planned; `power 20` gives `chip=3`, `power -2` gives
  `ERR usage: power -1..20 (board pa)`.
- The switch pins work: with them driven, the board sends and receives; released
  (`std`), it still sends, but cannot receive.
- The 17 dB gain is still not measured. That needs a plain board at the same spot,
  and the Pi receiver tops out near -35 dBm on the bench.
- Two runs had about 6 s at chip +3 dBm (≈ +20 dBm out, plus the antenna's gain):
  `unset` with power 3, and a moment of `power 20` while checking the reply.
- Display: `PA` between the rate ladder and the kbps text when the board is set to `pa`.

Goodput with the PA board sending (one way, 500-byte SDUs, 60 s): 600.1 and 599.7 kbps,
no gaps. Two-way 246/323 kbps (passed).

**Lost SDU, not caused by the PA board.** Runs started right after a `board` command
(a link restart) ran at 450, 179 and 180 kbps, and two of them lost exactly one SDU.
`ingress_overrun` on the sending board went 0 → 1: the PC sent an SDU without a free
buffer. Cause: `grant_credits` (host_tx, priority 8) computes
`free_ingress() - s_granted`, and host_rx (priority 12, same core) can take a buffer and
decrement `s_granted` between the two reads, granting one credit too many. It only shows
once the ingress pool fills, here because the link was slow. The link was slow because
the master (the Pi) kept the hold-off from three failed step-up trials while the
laptop's link restarted, so it stayed at step 3 (244 kbps) with 44 dB of margin.
The race dates from the credit transport (180eb83).

**Fix:** `credits_to_grant` (`lib/core/credit.h`) reads `granted` before `free`, so a
frame handled between the two reads can only make the grant one short (made up on the
next grant), never one too many. Unit test `test_credit` failed on the old order
(grant 2 with 1 really free) and passes on the new one.

Slow-link check (Pi pinned to `rate 3`, laptop sends 100-byte SDUs for 60 s):

| firmware | runs | lost SDUs | `ingress_overrun` |
|---|---|---|---|
| before the fix | 3 | 1, 0, 1 | 1, 0, 1 |
| after the fix | 5 | 0 each | 0 each |

(500-byte SDUs before the fix: 2 runs, no loss; fewer grants per second make the race rarer.)

After the fix, `test_link_hil` (60 s runs): 7/8 pass with no gaps. One-way failed once on
speed only (196 kbps, no loss): it started right after `rate auto` replaced the pinned
rate 3, while the master was still climbing. The repeat gave 599.2 kbps.

## After the review fixes

- Command lines up to 255 characters: a valid 129-character chanlist
  (13 two-channel runs, with 2458-2460) was refused as malformed before (cut at 127),
  now `OK`; a 300-character line gets `ERR line too long`.
- Master learns refused channels: mismatch test (laptop `all`, Pi `2460`) 4/4 runs
  pass, `sw_refused` 1–2 per run (before: about one per second in the simulator).
  Goodput in these runs 370, 506, 462, 189 kbps: 2460 had loss bursts then (the
  interference counter rose) and the restricted slave leaves no channel to move to,
  so the master held at step 1. A fresh run in quiet conditions: step 0, no loss,
  598.8 kbps, 1 refusal; both boards fixed on 2460: 598.6 kbps. Mismatched lists cost
  speed when their only shared channel is busy, as the spec accepts.
- Boot power clamp report: built and wired, not triggered on hardware (that needs a
  saved power outside the board's range; nothing was saved).
