#!/bin/bash
# Build a QNX 8.0 QEMU image with fusebox in /data/fusebox, started at boot
# as fusebox_t. Run inside a Linux host with the QNX SDP sourced.
#
#   scripts/qemu-image.sh VMDIR POLICY MODE
#     VMDIR   where mkqnximage keeps the image (created if missing)
#     POLICY  secpol sources to compile into /proc/boot/secpol.bin, joined
#             with ':'; bare names are looked up in policy/. "house" means
#             fusebox.secpol:qemu-system.secpol.
#     MODE    develop (policy generation) | secure (policy enforced)
#
# Environment: ARCH (x86_64 | aarch64le), VARIANT (sim | emu).
#   sim  simulated-room build:  make qnx QARCH=$ARCH QGPIO=sim
#   emu  the real Pi build with tools/fake-rpi-gpio standing in for the
#        Pi's GPIO server:      scripts/qnx-make.sh qnx QARCH=$ARCH QGPIO=qnx EMU=1
set -euo pipefail
VM=${1:?vm dir}; POLICY=${2:?policy}; MODE=${3:?develop|secure}
HERE=$(cd "$(dirname "$0")/.." && pwd)
ARCH=${ARCH:-x86_64}
VARIANT=${VARIANT:-sim}
B=$HERE/build/qnx-$ARCH-$VARIANT/bin
[ -x "$B/fuseboxd" ] || { echo "no build in $B (see the header of this script)" >&2; exit 1; }

POLICY=${POLICY/#house/fusebox.secpol:qemu-system.secpol}
mkdir -p "$HERE/build"
OUT=$HERE/build/qemu-$VARIANT-policy.secpol
: > "$OUT"
IFS=: read -r -a parts <<<"$POLICY"
for f in "${parts[@]}"; do
  case "$f" in */*) ;; *) f=$HERE/policy/$f ;; esac
  cat "$f" >> "$OUT"
done

mkdir -p "$VM/local/snippets"
{
  echo "[uid=0 gid=0 dperms=755 type=dir] fusebox"
  for f in "$B"/*; do echo "[perms=755] fusebox/$(basename "$f")=$f"; done
  echo "[perms=755] fusebox/qnx-check.sh=$HERE/tests/qnx-check.sh"
} > "$VM/local/snippets/data_files.custom"

{
  echo 'echo "---> Starting fusebox"'
  echo 'mkdir -p /tmp/fusebox'
  if [ -x "$B/fake-rpi-gpio" ]; then
    echo 'START_P(gpio_t) /data/fusebox/fake-rpi-gpio > /tmp/fusebox/gpio.out 2>&1 &'
    echo 'waitfor /dev/gpio/msg 10'
  fi
  echo 'START_P(fusebox_t) /data/fusebox/fuseboxd --respawn --bin /data/fusebox --log /tmp/fusebox > /tmp/fusebox/fuseboxd.out 2>&1 &'
} > "$VM/local/snippets/post_start.custom"

cd "$VM"
mkqnximage --noprompt --type=qemu --arch="$ARCH" --cpu=2 --ram=1G \
  --ssh-ident=none --secpol="$MODE" --policy="$OUT" --build --force
