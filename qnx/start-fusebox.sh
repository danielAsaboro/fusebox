#!/bin/sh
# Start the fuse box on a Raspberry Pi 5 running the QNX 8.0 Quick Start image.
#
# Copy build/qnx/bin/* and build/qnx/secpol.bin to /data/fusebox on the Pi
# (scripts/deploy-pi.sh does this), then run this script as root:
#
#   sh /data/fusebox/start-fusebox.sh            # with the security policy
#   FB_NO_SECPOL=1 sh /data/fusebox/start-fusebox.sh   # first bring-up only,
#                                     # with binaries from `make qnx SECPOL=0`
#
# With the policy pushed, every fuse is born in its own secpol type, and the
# kernel itself refuses weather_t's open() of /dev/house/valve.
set -e
DIR=${FB_DIR:-/data/fusebox}
cd "$DIR"

# The GPIO server must be up: all pins go through /dev/gpio/msg.
if [ ! -e /dev/gpio/msg ]; then
    echo "fusebox: /dev/gpio/msg missing; start rpi_gpio first" >&2
    exit 1
fi

mkdir -p /dev/house 2>/dev/null || true

if [ -z "$FB_NO_SECPOL" ]; then
    # Point the default policy path at ours and push it to procnto.
    ln -sPf "$DIR/secpol.bin" /proc/boot/secpol.bin
    secpolpush
    exec on -T fusebox_t "$DIR/fuseboxd" --bin "$DIR" --log /tmp/fusebox
else
    exec "$DIR/fuseboxd" --bin "$DIR" --log /tmp/fusebox
fi
