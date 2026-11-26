# Fusebox

A smart home hub built into a 1920s screw-in fuse panel, running QNX 8.0 on a Raspberry Pi 5. Every integration sits behind its own fuse. Unscrew one and that program stops, and the rest of the house keeps running. If an integration crashes or hangs, only its fuse flickers while it restarts. If one keeps failing, its fuse blows and stays dark until you reseat it.

It answers the most common smart home failure: one integration freezes the hub, and the leak rule and the heating go down with it (Home Assistant core issues #178218, #170257 and #167401).

## Run it now (macOS or Linux, no hardware)

```bash
make test     # unit tests + 12 end-to-end behaviour tests
make panel    # virtual fuse panel on http://localhost:5730
```

The panel runs a real `fuseboxd` with all six fuses behind it.
- Click a fuse to unscrew or screw it in.
- Hover a fuse to crash, hang or spin it.
- Click the water drop to wet or dry the floor.
- Type "lights on" to talk to the voice fuse.

From a shell, with `FB_ROOT=/tmp/fusebox-panel`, the same controls are `fbctl status`, `fbctl pull voice`, `fbctl leak wet`, `fbctl fault zigbee hang`, `fbctl say lights off` and `fbctl events`.

## The house

| Fuse | Program | secpol type | Priority | Talks to |
|---|---|---|---|---|
| Valve | `fb-valve`, driver: leak probe + pump relay | `valve_t` | 40 | GPIO |
| Leak | `fb-leak`, rule: pump runs while the floor is wet | `leak_t` | 39 | valve |
| Lights | `fb-lights`, driver: lamp relay | `lights_t` | 30 | GPIO |
| Voice | `fb-voice`, spoken commands | `voice_t` | 12 | lights |
| Zigbee | `fb-zigbee`, radio integration (simulated) | `zigbee_t` | 11 | nothing |
| Weather | `fb-weather`, a cloud integration that keeps trying to run the pump | `weather_t` | 10 | nothing |

`fuseboxd` is the panel itself, running as `fusebox_t` at priority 50. It:
- reads each fuse socket and starts what's behind it;
- checks every program's heartbeat on a thread of its own;
- kills anything that crashes, hangs or stops answering, then restarts it with backoff;
- blows the fuse after 5 failures in 30 seconds;
- drives the lamp beside each fuse.

The table lives in [src/core/house.c](src/core/house.c), and the rules in [policy/fusebox.secpol](policy/fusebox.secpol).

## What QNX does here

| Primitive | Where |
|---|---|
| Resource managers: every fuse owns `/dev/house/<name>` | [src/ipc/ipc_qnx.c](src/ipc/ipc_qnx.c) |
| Synchronous message passing (`MsgSend` of an `_IO_MSG`), one request at a time per server | same |
| `TimerTimeout` on every call | same |
| secpol `allow_attach`: only `valve_t` may own `/dev/house/valve` | [policy/fusebox.secpol](policy/fusebox.secpol) |
| secpol `channel connect`: `weather_t`'s `open()` of the valve fails in the kernel | same |
| `derive_type` + `secpol_posix_spawnattr_settypeid`: each fuse is born in its own type | [src/fuseboxd.c](src/fuseboxd.c) |
| Priority scheduling (`SCHED_RR`): each fuse is spawned straight at its own priority (`POSIX_SPAWN_SETSCHEDPARAM`); the valve and the leak rule outrank every integration, and the panel outranks them all | [src/fuseboxd.c](src/fuseboxd.c), [src/common/fbproc.c](src/common/fbproc.c) |
| `_NTO_CHF_FIXED_PRIORITY` on every fuse's channel: a fuse serves at its own priority whoever calls | [src/ipc/ipc_qnx.c](src/ipc/ipc_qnx.c) |
| The stock GPIO server (`rpi_gpio`) is itself a separate process | [src/hw/gpio_qnx.c](src/hw/gpio_qnx.c) |
| Boot image: policy pushed and panel started from the image | [qnx/fusebox.build](qnx/fusebox.build) |

Three things only real QNX showed (all fixed, all covered by the on-target check):
- A child spawned by `fuseboxd` inherits its priority 50, which secpol refuses for every fuse type, so the spawn itself fails with EPERM. Fuses are now born at their own priority.
- Priority follows the message: the supervisor's heartbeat would lift each fuse's server thread to 50, which secpol also refuses. Fuse channels are now fixed-priority. Raising every type's ceiling to 50 would have let Weather run at the supervisor's level.
- secpol refuses a channel connect with EPERM ("Operation not permitted"), not EACCES. The host stand-in now does the same.

A gotcha the design handles: resmgr channels use `_NTO_CHF_UNBLOCK`, so a timed-out caller of a hung server stays blocked until that server handles the unblock pulse, which it never will. So `fuseboxd` doesn't trust the timeout. Each fuse has its own heartbeat thread, and the main loop kills any server whose heartbeat has gone unanswered too long. Killing the server releases every caller with an error.

**Why not Linux.** A careful Linux setup (systemd units, cgroups, AppArmor, D-Bus policy) can isolate integrations as processes too. Here, the drivers are processes as well, including QNX's own GPIO server. Priority is part of the message protocol. And the whole "who may touch the valve" question is one policy file the kernel enforces.

## On QNX in QEMU (no hardware)

Needs the QNX SDP 8.0 on a Linux x86-64 host (here: a colima VM with Rosetta on an Apple Silicon Mac) and `qemu-system-x86_64`. [scripts/qnx-make.sh](scripts/qnx-make.sh) runs `make` in that VM and retries when QNX's toolchain crashes under Rosetta.

There are two images:

| Variant | Build | GPIO | Checks |
|---|---|---|---|
| `emu`: the Pi build, emulated | `scripts/qnx-make.sh qnx QARCH=x86_64 QGPIO=qnx EMU=1` | the real Pi code (`gpio_qnx.c`) talking to [tools/fake-rpi-gpio.c](tools/fake-rpi-gpio.c), a stand-in for QNX's `rpi_gpio` with the same path and messages | 53 |
| `sim`: simulated room | `scripts/qnx-make.sh qnx QARCH=x86_64 QGPIO=sim` | a pins file | 43 |

```bash
VARIANT=emu scripts/qemu-image.sh ~/qnx-sdp/vm-emu-secure house:qemu-emu.secpol secure   # in the SDP environment
scripts/qemu-run.py ~/qnx-sdp/vm-emu-secure --cmd 'sh /data/fusebox/qnx-check.sh'
```

The policy argument joins secpol files. `house` is [policy/fusebox.secpol](policy/fusebox.secpol) plus [policy/qemu-system.secpol](policy/qemu-system.secpol), the rules `secpolgenerate` learned for the image's own system services. [policy/qemu-emu.secpol](policy/qemu-emu.secpol) adds what the stand-in GPIO server needs. The learned rules were reviewed so that no fusebox refusal became an allowance. `secure` boots with the policy enforced. [tests/qnx-check.sh](tests/qnx-check.sh) is the on-target check.

## On the Pi 5

```bash
source ~/qnx800/qnxsdp-env.sh      # QNX SDP 8.0 (Linux or Windows host)
make qnx QNX_EXTRA_INC=<dir with sys/rpi_gpio.h>   # or add SECPOL=0 for a first bring-up
scripts/deploy-pi.sh qnxuser@<pi>  # copies to /data/fusebox
# then on the Pi, as root:
sh /data/fusebox/start-fusebox.sh
```

Wiring and parts are in [docs/hardware.md](docs/hardware.md).

## How the host build stands in for QNX

The host build exists so the logic can be tested without hardware, and it is not the product. Servers are Unix sockets under `$FB_ROOT/dev/house`. Each server reads the `channel connect` lines of the same secpol file and refuses callers they don't allow. Callers are identified by peer pid, mapped to a type by the supervisor. The room (fuse sockets, leak probe, relays) is a file, `$FB_ROOT/sim/pins`, so it survives driver restarts the way real wires do.

## Status

**Verified on QNX 8.0 in QEMU** (x86-64, policy enforced in `secure` mode):
- **Emulated Pi** (the real Pi GPIO code against the stand-in `rpi_gpio`): 53 out of 53 on-target checks pass.
- **Simulated room:** 43 out of 43 pass.

What the checks cover:
- Every fuse comes up in its own secpol type, and `pidin` shows each one at its configured priority: 50r, 40r, 39r, 30r, 12r, 11r and 10r.
- The kernel lets `leak_t` open the valve and `voice_t` open the lights. It refuses `weather_t`, `zigbee_t` and `voice_t` at the valve, and `weather_t` at the lights, the panel and the GPIO server. A `weather_t` copy of the valve driver can't take over its path.
- Weather's attempts to run the pump are refused every time, and so is "run the pump" said to Voice.
- The leak rule keeps the pump running through each of these:
  - Voice pulled;
  - Zigbee hung;
  - Weather spinning on every core;
  - the valve driver killed (its restart turns the pump back on, and the leak rule never restarts);
  - a blown fuse.
- Crash, hang and spin are each detected and restarted. A fuse blows after repeated failures and starts again when reseated.
- On the emulated Pi, QNX's GPIO server is itself killed. No fuse is mistaken for pulled, and when the server comes back the room and the pump are as they were.

**Verified on the Mac (host build):** 519 unit checks and 12 out of 12 end-to-end tests pass. The virtual panel was driven in a browser.

**Built with QNX's toolchain, not run:** the Pi 5 build (aarch64) compiles and links, and so does its `secpol.bin`. Running aarch64 under QEMU needs one more QNX package (QEMU's aarch64 board startup), not yet installed.

**Not yet verified (needs the Pi 5):**
- The real GPIO server: whether `rpi_gpio` on the Quick Start image answers exactly as the stand-in does, its secpol type (written as `gpio_t`), and RP1 pull-ups.
- The wiring, and the Pi's own learned system policy.
- Zigbee and Weather are simulated. The Voice fuse takes text, and there is no speech-to-text front end yet.
