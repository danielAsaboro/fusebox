#!/bin/sh
# Start the fuse box on a Raspberry Pi 5 running the QNX 8.0 Quick Start image.
# Not yet run on a Pi: see "Status" in README.md.
#
# Copy the Pi build to /data/fusebox (scripts/deploy-pi.sh does this), then
# run this script as root:
#
#   sh /data/fusebox/start-fusebox.sh                  # with the security policy
#   FB_NO_SECPOL=1 sh /data/fusebox/start-fusebox.sh   # first bring-up only,
#                                    # with binaries from `make qnx SECPOL=0`
#
# With the policy pushed, every fuse is born in its own secpol type, and the
# kernel itself refuses weather_t's open() of /dev/house/valve.
set -e
DIR=${FB_DIR:-/data/fusebox}
cd "$DIR"
mkdir -p /dev/house /tmp/fusebox 2>/dev/null || true

if [ -n "$FB_NO_SECPOL" ]; then
    [ -e /dev/gpio/msg ] || { echo "fusebox: /dev/gpio/msg missing; start rpi_gpio first" >&2; exit 1; }
    exec "$DIR/fuseboxd" --respawn --bin "$DIR" --log /tmp/fusebox
fi

# Point the default policy path at ours and push it to procnto. secpol.bin
# must include the Pi's own learned system rules (see qnx/fusebox.build).
ln -sPf "$DIR/secpol.bin" /proc/boot/secpol.bin
secpolpush

# The drivers may only message gpio_t. The Quick Start image starts
# rpi_gpio in another type, so restart it in gpio_t.
slay -f rpi_gpio > /dev/null 2>&1 || true
on -T gpio_t rpi_gpio
waitfor /dev/gpio/msg 5 || { echo "fusebox: rpi_gpio did not come back as gpio_t" >&2; exit 1; }

exec on -T fusebox_t "$DIR/fuseboxd" --respawn --bin "$DIR" --log /tmp/fusebox
