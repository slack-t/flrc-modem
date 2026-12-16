#!/usr/bin/env bash
# Copy host/ and firmware binaries to ~/flrc-modem on the Pi (no sftp there).
set -euo pipefail
PI=${FLRC_PI:-user@pi-host}
cd "$(dirname "$0")/.."
B=firmware/.pio/build/t3s3
tar c --exclude __pycache__ host hil \
    -C "$B" bootloader.bin partitions.bin firmware.bin \
  | ssh "$PI" 'mkdir -p ~/flrc-modem && tar x -C ~/flrc-modem'
echo "deployed to $PI:~/flrc-modem"
