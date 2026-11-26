# Evidence

Raw console transcripts of [tests/qnx-check.sh](../tests/qnx-check.sh), Fusebox's on-target check, on QNX 8.0 in QEMU (x86-64) with the security policy enforced (`mkqnximage --secpol=secure`). Recorded 2026-11-26 with [scripts/qemu-run.py](../scripts/qemu-run.py).

| File | Image | Policy | Result |
|---|---|---|---|
| [qemu-x86_64-emu-secure.txt](qemu-x86_64-emu-secure.txt) | the Pi build, with [tools/fake-rpi-gpio.c](../tools/fake-rpi-gpio.c) standing in for `rpi_gpio` | `house:qemu-emu.secpol:qemu-net.secpol` | 63 of 63 |
| [qemu-x86_64-sim-secure.txt](qemu-x86_64-sim-secure.txt) | simulated room (pins file) | `house:qemu-net.secpol` | 53 of 53 |

The checks assert behaviour only, never timing. Nothing here has run on a Raspberry Pi 5.

To reproduce, see "Build and run on QNX" in the [README](../README.md).
