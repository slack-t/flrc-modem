#!/usr/bin/env bash
# Build, flash the laptop board, deploy to the Pi and flash the Pi board.
set -euo pipefail
# Pi login: $FLRC_PI, else the first line of hil/.pi_host (not committed).
PI=${FLRC_PI:-$(head -n1 "$(dirname "$0")/.pi_host" 2>/dev/null || echo user@pi-host)}
PORT=${FLRC_PORT:-/dev/ttyACM0}
PI_PORT=${FLRC_PI_PORT:-/dev/ttyACM0}
cd "$(dirname "$0")/.."
(cd firmware && pio run -e t3s3 -t upload --upload-port "$PORT")
if [ "${1:-}" != "--local-only" ]; then
  hil/deploy_pi.sh
  ssh "$PI" "cd ~/flrc-modem && ~/flrc-bench/.venv/bin/python -m esptool --chip esp32s3 -p $PI_PORT \
     write_flash 0x0 bootloader.bin 0x8000 partitions.bin 0x10000 firmware.bin"
fi
