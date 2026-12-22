# FLRC Modem: User Manual

This manual takes you from two bare boards to a working Reticulum link. You need no radio
knowledge beyond knowing which antenna you use.

**Contents**

1. [What you need](#1-what-you-need)
2. [Install the firmware](#2-install-the-firmware)
3. [Install the host tools](#3-install-the-host-tools)
4. [First test](#4-first-test)
5. [Set up your boards](#5-set-up-your-boards)
6. [Use it with Reticulum](#6-use-it-with-reticulum)
7. [Reading the display](#7-reading-the-display)
8. [Checking the link](#8-checking-the-link)
9. [Troubleshooting](#9-troubleshooting)
10. [Command reference](#10-command-reference)

---

## 1. What you need

- **Two LilyGo T3S3 boards with the SX1280 radio.** Either the plain version or the PA
  version (with an extra amplifier) works. You can mix them.
- **A 2.4 GHz antenna on each board.** Never power a board up without its antenna.
- **A computer for each board,** with a USB cable. Linux is tested (a laptop and a
  Raspberry Pi-class board). Each computer runs Python 3 and, for real use, Reticulum.

The two boards talk only to each other. This is a point-to-point link, not a mesh.

## 2. Install the firmware

You do this once per board, on a computer with [PlatformIO](https://platformio.org/)
installed.

```bash
git clone https://github.com/slack-t/flrc-modem.git
cd flrc-modem/firmware
pio run -e t3s3 -t upload
```

Plug in one board, run the last command, then repeat with the other board. If you have
more than one board connected, add `--upload-port /dev/ttyACM1` (or whichever port it is).

After flashing, the display lights up and shows `RDV CH2460`, blinking. That means the
board is looking for its partner.

## 3. Install the host tools

On **each** computer that has a board attached:

```bash
git clone https://github.com/slack-t/flrc-modem.git
cd flrc-modem
python3 -m venv .venv
.venv/bin/pip install pyserial rns==1.6.2
export PYTHONPATH=$PWD/host
```

The `export` line has to be repeated in every new terminal (or put into your shell profile).

Every command in this manual is then run like this:

```bash
.venv/bin/python -m flrc.flrcctl <command>
```

To keep it short, the rest of the manual writes just `flrcctl <command>`. The board is
expected on `/dev/ttyACM0`. If yours is elsewhere, add `--port /dev/ttyACM1` right after
`flrcctl`.

> On Linux your user must be allowed to use serial ports. If you get "Permission denied",
> add yourself to the `dialout` group (`sudo usermod -aG dialout $USER`) and log in again.

## 4. First test

Put the two boards a few metres apart, both powered and with antennas on.

**1. Is the board there?**

```bash
flrcctl hello
```

You should get one line starting with `fw=`, for example
`fw=0.1.0 mtu=2048 credits=32 role=auto ...`.

**2. Is the link up?** Look at the display: after a few seconds `RDV` changes to `MASTER`
on one board and `SLAVE` on the other. Or ask the board:

```bash
flrcctl stats
```

Look for `link=UP` in the output.

**3. How fast is it?** Start the receiving side first, then the sending side:

```bash
flrcctl tput --rx --seconds 30     # on the receiving computer
flrcctl tput --tx --seconds 30     # on the sending computer
```

The receiving side prints `goodput_kbps=`: on a clean channel, expect around 600 kbps.
`gaps=0 bad=0` means nothing was lost or corrupted.

## 5. Set up your boards

A new board starts at very low power on the rendezvous channel 2460 MHz, which is fine for
the desk. Before using it for real, tell each board what it is and how loud it may be.

`config` without options shows the current settings:

```bash
flrcctl config
```

```
role      auto
cr        34
rate      auto
range     0
rdv       2460
chanlist  all
board     unset
power     -10
chip      -10
```

To change settings, add options. `--save` keeps them after a power cycle. Without
`--save`, the board forgets the change when it restarts.

### 5.1 Board type and transmit power

Tell the board which version it is, and set the output power in dBm:

| Board | Setting | Power range |
|---|---|---|
| Plain T3S3 SX1280 | `--board std` | −18 to +13 dBm |
| PA version | `--board pa` | +8 to +20 dBm |
| Not set yet | — | −18 to −6 dBm (safe for both) |

```bash
flrcctl config --board std --power 0 --save
```

**Stay within the legal limit.** What counts is the power that leaves the antenna (EIRP):
output power plus antenna gain. In the EU the limit for 2.4 GHz is **20 dBm EIRP**.

| Antenna | Max output for 20 dBm EIRP |
|---|---|
| Stick antenna, about 2 dBi | +13 dBm (std) or +18 dBm (PA) |
| Patch, about 8 dBi | +12 dBm (either board) |
| Yagi, about 15 dBi | +5 dBm (std board only: a PA board cannot go below +8 dBm) |

Use the least power that gives a stable link. On a desk, −10 dBm is plenty.

### 5.2 Channels

The link uses 2 MHz channels from 2402 to 2480 MHz. It moves away from busy channels by
itself. You decide which channels it may use:

| `--chanlist` | Meaning |
|---|---|
| `all` | every channel 2402–2480 (default) |
| `wifi-gaps` | only the gaps between the usual Wi-Fi channels 1, 6 and 11 (2424, 2450, 2474–2478) |
| `2440-2460` | a range |
| `2424,2450` | single channels, comma-separated, no spaces |

The **rendezvous channel** (`--rdv`) is where the two boards find each other after a
start or a lost link. It must be inside the channel list.

**Set the same channel list and rendezvous on both boards.** If they differ the link still
works, but it can't use channels the other board forbids, so it may be slower.

```bash
flrcctl config --chanlist wifi-gaps --rdv 2450 --save   # on both boards
```

### 5.3 Other settings

You can usually leave these alone.

| Option | What it does | Default |
|---|---|---|
| `--role master\|slave\|auto` | Who leads the link. With `auto` the boards sort it out themselves. | `auto` |
| `--rate auto\|0..3` | Speed. `auto` picks the fastest that works; a number pins one step (see 7). | `auto` |
| `--range 0..100` | Link length in km. Set it on both boards for links longer than a few km. | `0` |
| `--mode 12\|34\|11` | Coding. Only `34` uses automatic speed; the others are for testing. | `34` |

### 5.4 A full example

Two plain boards with stick antennas, avoiding Wi-Fi:

```bash
flrcctl config --board std --power 10 --chanlist wifi-gaps --rdv 2450 --save
```

Run it on both computers. The board applies the changes in a safe order and prints the
result. If a value is not accepted, it stops, prints `ERR ...` and shows what the board is
set to now.

## 6. Use it with Reticulum

On **each** computer:

1. Copy the interface and its helper folder into Reticulum's interfaces folder (run this
   in the `flrc-modem` folder):

   ```bash
   mkdir -p ~/.reticulum/interfaces
   cp host/rns/FLRCModemInterface.py ~/.reticulum/interfaces/
   cp -r host/flrc ~/.reticulum/interfaces/
   ```

2. Add this to `~/.reticulum/config`, under `[interfaces]`:

   ```
     [[FLRC Modem]]
       type = FLRCModemInterface
       enabled = yes
       port = /dev/ttyACM0
   ```

3. Restart whatever runs Reticulum on that computer: `rnsd`, or an app with Reticulum
   built in that uses `~/.reticulum`, such as MeshChatX, Sideband or NomadNet.

4. Check it: `rnstatus` lists `FLRC Modem` as **Up**. In MeshChatX the interface shows
   up in its interface list.

After updating flrc-modem, copy both again and restart.

Things to know:

- **The first announce can take a minute or two** on a slow computer such as a Raspberry
  Pi. Reticulum does some calculation first. This is normal.
- **Unplugging is fine.** The interface goes offline and reconnects by itself every
  2 seconds.
- **Don't open the port with another program while Reticulum runs.** Only one program can
  use the board at a time. Stop `rnsd` (or the app) before running `flrcctl`.
- File transfers with `rncp` run at roughly 40–55 kB/s.

## 7. Reading the display

```
 ┌────────────────────────────┐
 │MASTER CH2450       RSSI-67 │  ← role, channel (MHz), signal strength (dBm)
 │S0 ■■■■   PA    975KBPS     │  ← speed step, ladder, PA board, radio speed
 │MARGIN ──┼──┼──│──┼──  33DB │  ← signal reserve
 │▁▂▄▆█▇▆▅▄▃        RX 512    │  ← received data over the last 20 s
 │                  LOSS 0%   │
 │▖▖▗▖▖▖▖▗▖▖▖▖▖▖▖▖▖▖▖▖▖▖▖     │  ← noise on each channel, mark under the current one
 └────────────────────────────┘
```

- **Top line:** `MASTER` or `SLAVE` and the channel in MHz. A blinking `RDV` means the
  board has no link and is waiting on the rendezvous channel. `RSSI` is how strong the
  other board is heard: −40 is very strong, −90 is weak.
- **Speed:** `S0` is the fastest step, `S3` the slowest. The four boxes fill up as the
  speed goes up. The number on the right is the radio's speed:

  | Step | Radio speed |
  |---|---|
  | S0 | 975 kbps |
  | S1 | 488 kbps |
  | S2 | 390 kbps |
  | S3 | 244 kbps |

  Actual data throughput is lower because of acknowledgements and turnarounds.
  `PA` appears when the board is set to `board pa`.
- **MARGIN:** how many dB the signal is above what the current speed needs. Above 10 dB is
  comfortable. Near 0 the link will slow down to stay reliable.
- **RX and the graph:** data delivered to this computer, in kbps, and its history.
- **LOSS:** share of radio packets that had to be sent again. These are repeated, not lost:
  your data still arrives complete.
- **Bottom row:** noise on each channel, low on the left (2402 MHz) to high on the right
  (2480 MHz). Taller means busier. The small mark below shows the channel in use.

## 8. Checking the link

`flrcctl stats` prints one long line of `name=value` pairs. The useful ones:

| Field | Meaning |
|---|---|
| `link=UP` / `DOWN` | Is the link up? `down_reason` says why not. |
| `role` | `master` or `slave` |
| `chan_mhz` | Current channel |
| `rate_step`, `rate_kbps` | Current speed step and radio speed |
| `rssi`, `margin_db` | Signal strength and reserve (see section 7) |
| `noise_dbm` | Background noise on the current channel |
| `goodput_tx_kbps`, `goodput_rx_kbps` | Actual data speed in each direction |
| `delivered_bytes` | Data delivered to this computer since the board started |
| `sdu_crc_fail` | Corrupted data caught before delivery. Should stay 0. |
| `sdu_drop_restart`, `sdu_drop_reconfig` | Data dropped because the other board restarted or a setting changed |
| `chan_switch`, `rate_up`, `rate_down` | How often the link changed channel or speed |
| `power`, `chip`, `board` | Your power setting, what the radio chip actually puts out, board type |

`flrcctl channels` lists each channel's noise as heard by both boards, and marks the one in
use with `current`.

The counters start from zero when the board starts. Opening the port does **not** restart
the board.

## 9. Troubleshooting

| Problem | What to try |
|---|---|
| Display stays on blinking `RDV` | Is the other board powered, with antenna? Do both boards have the same `rdv` and is it in both channel lists? Check with `flrcctl config` on each. |
| `flrcctl` hangs or says it can't open the port | Another program (often `rnsd`) has the port. Stop it. Check the port name with `ls /dev/ttyACM*`. |
| `Permission denied` on the port | Add your user to the `dialout` group (section 3). |
| `ERR usage: power ...` | The power is outside the range for this board type. The message shows the allowed range. |
| `ERR ... not on the 2 MHz grid` | Channels and `rdv` must be even numbers between 2402 and 2480. |
| Link is slow, display shows `S2` or `S3` | Weak signal or a busy channel. Check `MARGIN`, aim the antennas, raise power within the legal limit, or try `--chanlist wifi-gaps`. |
| Speed changes now and then | Normal: the link tries a faster step every so often and steps back if it doesn't hold. |
| Link drops when the other side restarts | Normal: it comes back within a few seconds. Data not yet acknowledged is sent again. |
| `config` shows `power_clamped_from=` or `rdv_replaced_from=` | A saved value wasn't valid for this firmware or board, so a safe value is used. Set it again and `--save`. |
| Reticulum doesn't see the other side | Wait 2 minutes for the first announce. Check `rnstatus` on both sides. |
| Reticulum log says `FLRCModemInterface needs the flrc package` | Copy `host/flrc` into `~/.reticulum/interfaces/` (section 6). |

To start over with a board: set everything again with `config ... --save`, then
`flrcctl reboot`.

## 10. Command reference

| Command | What it does |
|---|---|
| `flrcctl hello` | Checks the board is there; shows firmware version |
| `flrcctl stats` | All counters and the link state (section 8) |
| `flrcctl config [options] [--save]` | Shows or changes settings (section 5) |
| `flrcctl channels` | Noise per channel, at both ends |
| `flrcctl save` | Stores the current settings in flash |
| `flrcctl reboot` | Restarts the board |
| `flrcctl power <dBm>` | Changes the power right away (no restart of the link) |
| `flrcctl role / rdv / rate / range / mode <value>` | Change one setting. Prefer `config`, which checks the order. |
| `flrcctl tput --tx` / `--rx` `[--seconds N] [--size B]` | Throughput test (section 4). Not while `rnsd` runs. |
| `flrcctl cmd "<line>"` | Sends a raw command to the board, for experts |

Changing role, rendezvous, mode, range, board type or the channel list restarts the link and drops data still waiting on this
board. Power changes take effect without interrupting the link.
