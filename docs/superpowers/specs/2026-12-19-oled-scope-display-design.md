# OLED "Scope" display — short design

Status: approved 2026-12-19.

## Intent

The 128×64 SSD1306 should look futuristic and still answer the important questions at a glance:

- Is the link up, and is this board the master or the slave?
- Which channel and speed is it using?
- How much margin is left, and is traffic flowing or being lost?

The user picked mockup A3 "Scope" with these changes:

- MARGIN is spelled out.
- Every value is labelled (RSSI, MARGIN, RX, LOSS, KBPS); no made-up abbreviations like "NRG".
- The top line shows the role, the channel and the RSSI.

**Goals:** one screen that is readable from a metre away, refreshes twice a second (the same I2C load as today's display), and costs the radio task nothing.

**Non-goals:** pages or buttons, config menus, graphics libraries.

**Anti-goals:**

- Any lock or work in the radio (link) task beyond copying a few numbers into the existing status snapshot.
- Flicker or I2C stalls that delay other tasks.

**Hard rule (user, 2026-12-19):** the display must not affect data transfer or any other radio function in any way. Concretely:

- The display task runs on core 0 at priority 1, below every host task; the link task owns core 1.
- The display never calls into the link or the radio. It only reads the existing status snapshot.
- The link task's extra work is a once-a-second copy of 40 noise values, with its cost measured on the board.
- Throughput on the boards must match a baseline taken just before the change.
- If the display is missing or I2C fails, nothing else changes.

## Layout (pixels, y from the top)

| y | Content |
|---|---|
| corners | 4-pixel corner brackets on the whole frame |
| 0–7 | `MASTER CH2460` or `SLAVE CH2460` on the left, `RSSI -69` on the right. While searching: `RDV CH2460`, blinking at 1 Hz, with `RSSI --`. |
| 10–24 | Large rate `S0` (font doubled to 10×14); a ladder of 4 squares (filled up to the current step, the current one outlined); `975 KBPS` |
| 27–34 | `MARGIN` label, a ruler from 0 to 40 dB with ticks every 10, a needle at the margin, and the value `31DB` |
| 37–52 | RX trace: delivered kbps over the last 20 s (40 samples at 500 ms, 2 px each), auto-scaled, on a dotted baseline. A dotted divider, then the `RX` value and `LOSS` in % on the right. |
| 55–60 | Spectrum: 40 channels × 3 px, height from each channel's measured noise, dithered dot-matrix |
| 62–63 | Marker under the current channel |

When the link is down, the rate and margin rows show `--`, and the trace and spectrum keep drawing.

## Approaches

1. **Pure renderer in `lib/core` plus a thin `oled.cpp` (recommended, my pick).**
   - `scope_view.{h,cpp}` takes a plain `ScopeModel` struct and draws into a 1024-byte frame buffer.
   - It has no hardware dependencies, so native tests can check pixels: text placement, needle position, ladder fill, spectrum marker, blink phase.
   - `oled.cpp` keeps only I2C, the sampling and the history ring.
2. **Draw directly in `oled.cpp`.**
   - Less code.
   - Nothing is testable without the board, and the layout math is where the bugs would be.
3. **Pull in u8g2.**
   - Nicer fonts.
   - A new dependency and component port for one screen; the existing 5×7 font already does what's needed.

## Data (what changes outside the display)

- `LinkStatus` gains these fields, filled in the link task's existing 100 ms snapshot (a copy of values it already has):
  - `step`, `margin_db`, `loss_pct`, `rdv`;
  - `int8_t chan_noise[40]` (per-channel noise average, from the channel table).
- Kbps comes from the existing `g_stats` counters, as today.
- The trace history lives in the OLED task.

## Left to the builder

- Exact pixel offsets inside each band.
- Dither pattern.
- Trace auto-scale rule (for example, scale to the 20 s peak, at least 100 kbps).

## Testing

- Native tests for `scope_view`, written first.
- One check on the boards with a photo of each state: linked master, linked slave, searching (blinking), and step 3 during a fade.
