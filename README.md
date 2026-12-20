# FLRC Modem

A point-to-point data link between two LilyGo T3S3 SX1280 boards (ESP32-S3 + SX1280, 2.4 GHz),
built as a [Reticulum](https://reticulum.network/) interface. It is the successor to
[sx1280-flrc-kiss-tnc](https://github.com/slack-t/sx1280-flrc-kiss-tnc) and shares no code
with it: there is no KISS here, and the host talks to the board over its own framed protocol
with checksums and flow control.

**Status:** it works on the bench and is usable for trials. It has not had field, range or
long unattended tests yet.

**New here?** Start with the [user manual](docs/USER_MANUAL.md).

## What it does

- The link runs on FLRC with ARQ and automatic master/slave roles. It never acknowledges data
  and then loses it, and every drop is counted.
- It picks the rate by itself: on the bench that is about 600 kbps one way and about
  300 kbps each way when both directions are busy.
- It switches channel when the current one gets interference. A channel list restricts which
  channels it may transmit on (for example, to stay between Wi-Fi channels).
- The board type and transmit power are settable. That covers the plain T3S3 and the PA
  variant (+20 dBm max output; its RX/TX switch is driven by the firmware).
- The OLED shows role, channel, RSSI, margin, rate, traffic and loss at a glance. It runs below
  every other task and never touches the radio path.

## Layout

| Path | What |
|---|---|
| `firmware/` | ESP32-S3 firmware (PlatformIO). Hardware-independent logic is in `lib/core`, with native unit tests. |
| `host/` | Python: `flrcctl` CLI, device class, Reticulum interface. See [host/README.md](host/README.md). |
| `hil/` | Hardware-in-the-loop tests and bench results (`hil/results/`). |
| `docs/superpowers/` | Design documents and implementation plans. |
| `spikes/` | Early throwaway experiments. |

## Build and test

```bash
cd firmware
pio test -e native        # unit tests, no hardware
pio run -e t3s3 -t upload # build and flash
```

```bash
python3 -m venv .venv && .venv/bin/pip install pyserial pytest rns==1.6.2
PYTHONPATH=host .venv/bin/python -m pytest host/tests -q
```

The HIL tests need two boards: one on this machine and one on a second host reachable
over ssh. Put that host's `user@host` in `hil/.pi_host` (not committed), or set `FLRC_PI`.

## Radio rules

2.4 GHz ISM limits apply where you operate. In the EU (ETSI EN 300 328) that is 20 dBm EIRP,
antenna gain included. With a high-gain antenna the PA board exceeds that even at its lowest
output (about +8 dBm), so use a plain board there.

## License

GPL-3.0, see [LICENSE](LICENSE).
