# Board configuration: channel restriction, PA board, flrcctl config

Date: 2026-12-19. Status: draft for the user's approval.

## Intent

The user wants to run the link where some frequencies must stay free (for example
nearby HAMNET devices), and to run it on both board variants: the plain T3S3 SX1280 and
the T3S3 SX1280 PA. Each board is configured over its own USB port with `flrcctl`.

Today the master may move the link to any 2 MHz channel from 2402 to 2480 MHz, and the
firmware cannot drive a PA board safely (it never switches the amplifier and allows up
to 13 dBm on the chip, far above the PA's input limit).

## Goals

1. **Channel restriction.** Either one fixed channel, or automatic selection limited to a
   list of allowed channels. The board never transmits outside its list.
2. **Rendezvous channel** stays configurable (`rdv`) and must be in the list.
3. **Output power** configurable on both variants, given as dBm at the antenna connector.
4. **PA board support:** amplifier switch pins driven, chip power kept within the PA's
   input limit.
5. **`flrcctl config`:** read all settings of the board on this USB port and set several
   at once, optionally saving them.

## Non-goals

- Automatic transmit power (dropped by the user).
- Configuring the far board over the radio or over SSH: each board is configured on its
  own host, over USB.
- Automatic detection of the PA board (unproven; may come later after a bench test).
- Making the internal policy thresholds (rate/channel hysteresis) tunable.
- Enforcing an EIRP limit: antenna gain is not known to the firmware. The user stays
  responsible for EIRP ≤ 20 dBm.

## Anti-goals

- A mismatch between the two boards' settings must never put a signal on a frequency a
  board's list forbids.
- A PA board flashed with this firmware must not be damaged by a stored power setting.

## Approaches considered

- **A: USB per board, extend the existing commands and `flrcctl` (chosen by the user).**
  Smallest change; the radio side gains only the new settings.
- B: configure the far board over the radio link. Needs new radio messages, and a change
  that breaks the link (new rendezvous) can leave the far board unreachable. Rejected.
- C: screen or web interface on top of A. More to build; can come later.
- SSH to the Pi from one `flrcctl` call: the user chose plain USB only.

## Design

### Channel list (`chanlist`)

- Board command `chanlist <spec>`; `spec` is a comma-separated list of channels and
  ranges in MHz on the 2 MHz grid (2402, 2404, … 2480), e.g. `2460`, `2440-2470`,
  `2424,2450,2474-2478`.
  - `all` = every channel (today's behaviour, the default).
  - `wifi-gaps` = 2424, 2450, 2474, 2476, 2478: the gaps between Wi-Fi channels 1/6/11
    and above 11, avoiding the Bluetooth advertising channels 2426 and 2480.
  - Odd or out-of-grid values, an empty result, or a list without the current rendezvous
    channel are refused with `ERR` and nothing changes.
- One channel = fixed: no channel moves at all. Several = the master's automatic
  selection (`ChanScores::best`, the fallback and the revert paths) considers only those.
  Noise surveys and the boot scan only listen, so they may still sample every channel
  (the `channels` listing and the display spectrum stay complete).
- `rdv` must be inside the list; `rdv` with a value outside it is refused. `rdv` values
  are restricted to the even grid as well.
- **Each board enforces its own list.** A slave told to switch to a channel outside its
  list does not follow; it stays and the link drops back to the rendezvous channel through
  the existing link-loss path. A board whose current channel is removed from its list
  returns to the rendezvous channel at once.
- Stored in NVS with `save` (bitmask of the 40 channels); applied immediately.

### Board type and power (`board`, `power`)

- Board command `board std|pa`; stored with `save`. Unset on boards that never stored it.
- PA pins (LilyGO pin file): RXEN = GPIO 21, TXEN = GPIO 10. Driven (RXEN high while
  receiving, TXEN high while transmitting, both low otherwise) unless the board is `std`.
  On the plain board these pins are unconnected; earlier bench notes found driving them
  changes nothing.
- `power <dBm>` is the output power at the antenna connector:
  - `std`: chip = output, −18 … +13 dBm.
  - `pa`: chip = output − 17 dB (estimate from LilyGO: 3 dBm in ≈ 20 dBm out), so output
    −1 … +20 dBm; the chip never exceeds +3 dBm. The 17 dB is unmeasured and is noted as
    an estimate until measured on the user's PA board.
  - unset: treated like `std` but the chip is capped at +3 dBm, so an unidentified PA
    board is safe. Existing boards (stored power −18) are unaffected.
- A stored power outside the current board type's range is clamped at boot and reported.

### Readout and `flrcctl config`

- Board command `config` prints one line with every setting: role, cr, rate, range, rdv,
  chanlist (as ranges), board, power (output) and chip power.
- `flrcctl config` with no options prints it as a table. With options, it sends each
  setting in a safe order (board before power, chanlist before rdv when the new rdv is
  outside the old list, or rdv before chanlist otherwise), stops at the first `ERR`, and
  with `--save` stores them:

  ```
  flrcctl --port /dev/ttyACM0 config --board pa --power 10 --chanlist wifi-gaps --rdv 2450 --save
  ```

- The README's `flrcctl` section lists the new options and reminds that both boards need
  the same chanlist and rdv.

## Testing

- Host (native): chanlist parsing and refusals; `best` and the fallback/revert paths pick
  only allowed channels; a fixed channel never moves; the slave refuses a forbidden switch
  and the link recovers on the rendezvous channel (link simulator); power mapping and caps
  per board type.
- Host (Python): `flrcctl config` ordering and error stop against a fake device.
- Boards: same chanlist on both, interference or a forbidden channel cannot move the link
  outside it; existing link and rate HIL suites still pass. PA pins and power: checked on
  the user's PA board, including a measurement of the real amplifier gain if a power
  meter or SDR is available.

## Left to the builder

- How the allowed mask is passed into `ChanScores`/`LinkPolicy` (constructor or setter).
- The exact `config` line format, as long as `flrcctl` parses it.
- Where in the SX1280 driver the RXEN/TXEN pins switch, as long as TX/RX turnaround
  timing is unchanged.
