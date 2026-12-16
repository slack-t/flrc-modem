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

Opening the port does not reset the board (the device class drops RTS before DTR).

## Reticulum

1. Copy `host/rns/FLRCModemInterface.py` to `~/.reticulum/interfaces/`.
2. Add to `~/.reticulum/config`:

   ```
   [interfaces]
     [[FLRC Modem]]
       type = FLRCModemInterface
       enabled = yes
       port = /dev/ttyACM0
   ```

3. Start `rnsd` with the `flrc` package importable, e.g.
   `PYTHONPATH=/path/to/flrc-modem/host rnsd`. Set the same `PYTHONPATH` for `rncp`,
   `rnstatus` etc.: if they cannot reach a running `rnsd` they load the config
   themselves and need the package too.
4. A freshly started local program's announces are held by `rnsd` for up to a couple
   of minutes (RNS ingress control) before they go out on the modem.

The interface uses a fixed 2048-byte hardware MTU and announces 600 kbps. It sends only
when the modem has granted a credit (the device's free buffer count), so a slow radio
link pushes back into Reticulum rather than dropping packets. If the modem is unplugged
or reset, the interface goes offline and reconnects every 2 s.

## Tests

```bash
python -m pytest host/tests             # no hardware
pytest hil/test_rns_hil.py -m hil -s    # two boards, laptop + Pi
```
