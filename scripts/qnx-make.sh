#!/bin/bash
# Run a QNX `make` target inside the qnxhost container (colima VM, Rosetta).
#
#   scripts/qnx-make.sh qnx QARCH=x86_64 QGPIO=qnx EMU=1
#
# QNX's x86-64 host toolchain occasionally crashes under Rosetta (signal 11
# in as/cc1/ld). Make picks up where it stopped, so a crashed run is
# simply retried, up to 5 times. A real compile error fails every time and
# is reported.
set -uo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
SDP=${QNX_SDP:-/Users/MAC/qnx-sdp/qnx800}
INC=${QNX_EXTRA_INC:-/Users/MAC/qnx-sdp/extra-include}
for try in 1 2 3 4 5; do
  out=$(docker --context colima-qnx exec -e HOME=/root qnxhost bash -c \
    "source '$SDP/qnxsdp-env.sh' >/dev/null; cd '$HERE' && make -j2 $* QNX_EXTRA_INC='$INC'" 2>&1)
  rc=$?
  if [ $rc -eq 0 ]; then echo "qnx-make: ok (try $try)"; exit 0; fi
  if ! grep -q -E "caught signal|internal compiler error|Segmentation fault" <<<"$out"; then
    grep -v -E "warning:|note:|^ +\||^ +[0-9]+ \||In function|inlined from" <<<"$out" | tail -20
    exit $rc
  fi
  echo "qnx-make: toolchain crashed under emulation, retrying ($try)"
done
echo "qnx-make: gave up after 5 tries" >&2
exit 1
