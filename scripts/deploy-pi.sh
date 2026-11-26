#!/bin/sh
# Copy the QNX build to a Pi 5 running the Quick Start image and start it.
#
#   scripts/deploy-pi.sh qnxuser@<pi-address>
#
# Needs `make qnx` first. Starting needs root on the Pi, so the last step
# prints the command to run there instead of running it.
set -e
TARGET=${1:?usage: scripts/deploy-pi.sh user@pi-address}
HERE=$(cd "$(dirname "$0")/.." && pwd)
B="$HERE/build/qnx-aarch64le"

[ -x "$B/bin/fuseboxd" ] || { echo "run make qnx first" >&2; exit 1; }

ssh "$TARGET" 'mkdir -p /data/fusebox'
scp "$B"/bin/* "$B/secpol.bin" "$HERE/qnx/start-fusebox.sh" "$TARGET:/data/fusebox/"
echo "copied. On the Pi, as root:"
echo "  sh /data/fusebox/start-fusebox.sh"
