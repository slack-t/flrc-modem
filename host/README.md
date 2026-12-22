# flrc host tools

Python side of the FLRC modem: the HostLink device class, the `flrcctl` CLI and a
Reticulum interface.

## Setup

```bash
python3 -m venv .venv
.venv/bin/pip install pyserial pytest rns==1.6.2
export PYTHONPATH=$PWD/host
```

## flrcctl

```bash
python -m flrc.flrcctl --port /dev/ttyACM0 hello
python -m flrc.flrcctl stats
python -m flrc.flrcctl role auto|master|slave
python -m flrc.flrcctl rdv 2460          # rendezvous channel (MHz); `save` keeps it
python -m flrc.flrcctl tput --tx --seconds 30 --size 500   # needs a `--rx` on the peer
```

### Board settings: `flrcctl config`

Without options it shows the board's settings. With options it changes them in an
order the board accepts (the rendezvous must always be inside the channel list),
then shows the result; `--save` stores it in flash.

```bash
python -m flrc.flrcctl config
# Stay between the Wi-Fi channels, rendezvous on 2450, PA board at 10 dBm out:
python -m flrc.flrcctl config --chanlist wifi-gaps --rdv 2450 --board pa --power 10 --save
# One fixed channel:
python -m flrc.flrcctl config --chanlist 2450 --rdv 2450 --save
```

- `--chanlist`: `all`, `wifi-gaps` (2424, 2450, 2474–2478) or `MHZ[-MHZ][,...]` on the
  2 MHz grid 2402–2480. The link never transmits outside it.
- `--board std|pa` and `--power` (output dBm): std −18…13, pa 8…20 (the chip runs
  26 dB lower, the PA gain measured on the bench; the PA board cannot send below
  about +8 dBm). A board never set to std or pa is held at −6 dBm or less (safe on a PA board).
  Keep the EIRP within your local limit (antenna gain included).
- Set the same chanlist and rdv on both boards; each board is configured over its own
  USB port. A slave refuses a switch outside its list, so mismatched lists cost speed,
  never a transmission on a forbidden channel.

Opening the port does not reset the board (the device class drops RTS before DTR).

## Reticulum

1. Copy `host/rns/FLRCModemInterface.py` and the `host/flrc` folder to
   `~/.reticulum/interfaces/`. The interface finds `flrc` there, so no `PYTHONPATH` is
   needed; this also works in apps with Reticulum built in (MeshChatX, Sideband).
   A `flrc` package on `PYTHONPATH` is used first if there is one.
2. Add to `~/.reticulum/config`:

   ```
   [interfaces]
     [[FLRC Modem]]
       type = FLRCModemInterface
       enabled = yes
       port = /dev/ttyACM0
   ```

3. Restart `rnsd` (or the app).
4. A freshly started program's first announce can take a minute or two on a slow host
   such as a Raspberry Pi: Reticulum computes a proof-of-work stamp for it first.

The interface uses a fixed 2048-byte hardware MTU. Its announced bitrate follows the
link's rate step (64 % of the coded rate, polled every 10 s: about 624 kbps at step 0,
156 kbps at the slowest step). It sends only
when the modem has granted a credit (the device's free buffer count), so a slow radio
link pushes back into Reticulum rather than dropping packets. If the modem is unplugged
or reset, the interface goes offline and reconnects every 2 s.

## Limits

- **The bitrate lags a rate change by up to 10 s.** Reticulum sees the new rate at
  the next STATS poll; a slower step means longer transfers, not lost packets.
- **Closing the port loses data towards the host.** Data the modem has delivered
  to USB while no program has the port open (for example while `rnsd` restarts) is
  discarded by the Linux tty layer; the modem cannot see or count this. Data in the
  other direction is not affected: the modem only takes what it has credit for.
- **A peer restart may repeat data.** When the other board restarts, everything
  it had not acknowledged is sent again, so a few packets it already delivered can
  arrive twice. Reticulum drops such duplicates. Losses are counted in STATS
  (`sdu_drop_restart`, `sdu_drop_reconfig`).
- **Changing role, mode or rdv rebuilds the link** and drops what the local board
  still had queued (counted in `sdu_drop_reconfig`); `power` is applied in place.

## Tests

```bash
python -m pytest host/tests             # no hardware
pytest hil/test_rns_hil.py -m hil -s    # two boards, laptop + Pi
```
