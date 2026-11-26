# Fusebox

A smart home hub whose front is a 1920s screw-in fuse panel, built on QNX 8.0. Every integration runs as its own process behind its own fuse:
- Unscrew a fuse and that program stops. The rest of the house keeps running.
- If an integration crashes or hangs, only its fuse flickers while it restarts.
- If one keeps failing, its fuse blows and stays dark until you reseat it.
- The kernel itself decides which program may touch which device.

It is verified on QNX 8.0 in QEMU (x86-64). The Raspberry Pi 5 build compiles but has not run on a Pi yet (see [Status](#status)).

> **Bench demonstration only.** Fusebox is a hackathon prototype on low-voltage parts. It is not a safety device and must not be installed on a home's water supply or any mains circuit.

## Why

The common smart-home failure is one integration taking the whole hub down with it. Since January 2025, Home Assistant's own tracker has 31 issues titled "hangs", 31 titled "unresponsive" and 153 about blocking calls in the event loop (GitHub search of home-assistant/core, Nov 26 2026). Three recent ones:
- a logging crash that froze Core until a manual restart ([#178218](https://github.com/home-assistant/core/issues/178218));
- the serial integration hanging Core ([#170257](https://github.com/home-assistant/core/issues/170257));
- a leak that ended in a Pi reboot ([#167401](https://github.com/home-assistant/core/issues/167401)).

All three are fixed now. The architecture that let them take the house down isn't: every integration shares one process with the automations that matter.

The automation that matters most is the leak shut-off. Water damage and freezing account for about one claim a year for every 67 insured US homes, and the average claim is about $15,400 (Triple-I, 2019–2023, [as reported here](https://www.moneytalksnews.com/water-damage-and-freezing-claims-average-checks-to-make-this-winter/)). That is why people buy standalone shut-off valves rather than trust the hub. Fusebox makes the hub as dependable as the standalone valve: the leak rule shares nothing with the integrations around it except a kernel that refuses them.

The same shape, untrusted third-party code next to control that must not stop, is what QNX already sells into building and industrial automation. A home is the instance anyone can picture.

## Run it now (macOS or Linux, no hardware, not QNX)

```bash
make test     # unit tests + 14 end-to-end behaviour tests
make panel    # virtual fuse panel on http://localhost:5730
```

The panel runs a real `fuseboxd` (host build) with all six fuses behind it:
- Click a fuse to unscrew or screw it in.
- Hover a fuse to crash, hang or spin it. Weather also has "rogue".
- Click the water drop to wet or dry the floor. The water valve shuts.
- Once the floor is dry, click the valve to turn the water back on.
- Type "lights on" to talk to the voice fuse.

The same controls from a shell, with `FB_ROOT=/tmp/fusebox-panel`:
- `fbctl status`, `fbctl events`
- `fbctl pull voice`, `fbctl fault radio hang`
- `fbctl leak wet`, `fbctl reopen`
- `fbctl say lights off`

To drive a fuse box already running on QNX instead, pass `--remote` with the command that runs `fbctl` there:

```bash
node panel/server.mjs --remote "ssh root@<qnx-host> /data/fusebox/fbctl"
```

## The house

| Fuse | Program | secpol type | Priority | Talks to |
|---|---|---|---|---|
| Valve | `fb-valve`, driver: leak probe + water shut-off valve relay | `valve_t` | 40 | GPIO |
| Leak | `fb-leak`, rule: shuts the water off when the floor is wet and holds it off until a person turns it back on | `leak_t` | 39 | valve |
| Lights | `fb-lights`, driver: lamp relay | `lights_t` | 30 | GPIO |
| Voice | `fb-voice`, spoken commands (typed text for now) | `voice_t` | 12 | lights |
| Radio | `fb-radio`, a radio integration (simulated: random door and temperature reports) | `radio_t` | 11 | nothing |
| Weather | `fb-weather`, a cloud integration: the next six hours' chance of rain from [Open-Meteo](https://open-meteo.com) over HTTP | `weather_t` | 10 | the network |

`fuseboxd` is the panel itself, running as `fusebox_t` at priority 50. It:
- reads each fuse socket and starts what's behind it;
- learns of crashes from `waitpid` and of hangs from a heartbeat thread per fuse;
- kills anything that crashes, hangs or stops answering, then restarts it with backoff;
- blows the fuse after 5 failures in 30 seconds;
- drives the lamp beside each fuse.

The panel runs under `--respawn`, a small watchdog that only restarts it. A restarted panel adopts the fuses that kept running (`fuses.pid`), so the house never restarts with it. The leak rule keeps working while the panel is down.

The fuses are listed in [house.conf](house.conf), read at start. Adding a fuse there needs its type in [policy/fusebox.secpol](policy/fusebox.secpol) too: the file can't grant what the policy doesn't.

Open-Meteo is free for non-commercial use; its data is CC BY 4.0. Set `FB_LAT` and `FB_LON` for your location, or `FB_WEATHER_OFFLINE=1` to keep Weather off the network.

## What QNX does here

| Primitive | Where |
|---|---|
| Resource managers: every fuse owns `/dev/house/<name>` (`resmgr_attach`, `secpol_resmgr_attach`) | [src/ipc/ipc_qnx.c](src/ipc/ipc_qnx.c) `fb_serve_thread` |
| Synchronous message passing (`MsgSend` of an `_IO_MSG`), one request at a time per server | [src/ipc/ipc_qnx.c](src/ipc/ipc_qnx.c) `fb_call` |
| `TimerTimeout` on every call | same |
| secpol `allow_attach`: only `valve_t` may own `/dev/house/valve` | [policy/fusebox.secpol](policy/fusebox.secpol) |
| secpol `channel connect`: `weather_t`'s `open()` of the valve fails in the kernel | same |
| `derive_type` + `secpol_posix_spawnattr_settypeid`: each fuse is born in its own type | [src/fuseboxd.c](src/fuseboxd.c) `spawn_fuse` |
| Priority scheduling (`SCHED_RR`): each fuse is spawned straight at its own priority (`POSIX_SPAWN_SETSCHEDPARAM`); the valve and the leak rule outrank every integration, and the panel outranks them all | [src/fuseboxd.c](src/fuseboxd.c) `spawn_fuse`, [src/common/fbproc.c](src/common/fbproc.c) |
| `_NTO_CHF_FIXED_PRIORITY` on every fuse's channel: a fuse serves at its own priority whoever calls | [src/ipc/ipc_qnx.c](src/ipc/ipc_qnx.c) |
| QNX's GPIO server (`rpi_gpio`) is itself a separate process in its own type, `gpio_t` | [src/hw/gpio_qnx.c](src/hw/gpio_qnx.c), [qnx/fusebox.build](qnx/fusebox.build) |
| Boot customization: the QEMU images start the GPIO server and the panel in their types from the image's startup (`START_P`); the Pi buildfile fragment does the same with `on -T` | [scripts/qemu-image.sh](scripts/qemu-image.sh), [qnx/fusebox.build](qnx/fusebox.build) |

Three things building on real QNX taught the design (all handled, all covered by the on-target check):
- A spawned child inherits its parent's priority, and secpol caps each fuse type below the panel's 50. So `fuseboxd` spawns each fuse straight at its own priority.
- Priority follows the message: the panel's heartbeat would lift each fuse's server thread to 50, past its cap. Fuse channels are fixed-priority instead. Raising every cap to 50 would have let Weather run at the panel's level.
- secpol reports a refused connect as EPERM, not EACCES. The host stand-in does the same.

One more: resmgr channels use `_NTO_CHF_UNBLOCK`, so a caller whose `TimerTimeout` fires on a hung server stays blocked until the server handles the unblock pulse, which a hung server never does. So `fuseboxd` doesn't rely on the timeout. The main loop kills any server whose heartbeat has gone unanswered too long, and killing the server releases every caller with an error.

**Why QNX.** On Linux, isolating integrations is possible but optional and spread over many tools: systemd units, cgroups, AppArmor or SELinux profiles, D-Bus policy. On QNX it is how the system already works:
- Drivers are ordinary processes, QNX's own GPIO server included, so a driver crash is a restart, not a kernel panic.
- Priority is carried by the message itself, and fixed-priority channels pin it.
- "Who may own this device path, and who may message it" is one policy file that the kernel enforces at `open()`.

## Build and run on QNX

**Versions used:**
- QNX SDP 8.0 (QNX Everywhere, non-commercial).
- `qcc` with GCC 12.2.0: `gcc_ntox86_64`, `gcc_ntoaarch64le`.
- `mkqnximage` from the same SDP.
- Host: Ubuntu 22.04 x86-64. Here it ran in a colima VM with Rosetta on an Apple Silicon Mac. `qemu-system-x86_64` came from Homebrew.

**Targets:**
- QEMU x86-64: verified.
- Raspberry Pi 5: aarch64, builds, not yet run.

The Pi build includes QNX's `<sys/rpi_gpio.h>`, from the `rpi-gpio` project ([gitlab.com/qnx/projects/rpi-gpio](https://gitlab.com/qnx/projects/rpi-gpio), `resmgr/public/sys/rpi_gpio.h`). That header is under QNX's own licence, so it is not in this repository. Download it and pass its directory as `QNX_EXTRA_INC`.

### In QEMU (no hardware)

| Variant | Build | GPIO |
|---|---|---|
| `emu`: the Pi build, emulated | `scripts/qnx-make.sh qnx QARCH=x86_64 QGPIO=qnx EMU=1` | the real Pi code (`gpio_qnx.c`) talking to [tools/fake-rpi-gpio.c](tools/fake-rpi-gpio.c), a stand-in for `rpi_gpio` with the same path and messages, run as `gpio_t` |
| `sim`: simulated room | `scripts/qnx-make.sh qnx QARCH=x86_64 QGPIO=sim` | a pins file |

[scripts/qnx-make.sh](scripts/qnx-make.sh) runs `make` in the SDP container and retries when the toolchain crashes under Rosetta. On a native Linux x86-64 host, `source qnxsdp-env.sh` and run `make` directly.

```bash
# in the SDP environment
VARIANT=emu scripts/qemu-image.sh ~/qnx-sdp/vm-emu-secure house:qemu-emu.secpol:qemu-net.secpol secure
VARIANT=sim scripts/qemu-image.sh ~/qnx-sdp/vm-secure house:qemu-net.secpol secure
# on any host with qemu-system-x86_64
scripts/qemu-run.py ~/qnx-sdp/vm-emu-secure --timeout 1500 --cmd 'sh /data/fusebox/qnx-check.sh'
```

The policy argument joins secpol files. `house` is [policy/fusebox.secpol](policy/fusebox.secpol) plus [policy/qemu-system.secpol](policy/qemu-system.secpol), the rules `secpolgenerate` learned for the image's own system services. The other two add more:
- [policy/qemu-emu.secpol](policy/qemu-emu.secpol): what the stand-in GPIO server needs.
- [policy/qemu-net.secpol](policy/qemu-net.secpol): Weather's route to the network stack, and nothing else. secpol won't let the panel spawn into a type with abilities the panel lacks, so the panel holds the same rule.

`secure` boots with the policy enforced. The learned rules were reviewed so that no fusebox refusal became an allowance.

The learned system rules belong to the image they were learned on. If your SDP or `mkqnximage` produces a different image, relearn them:
1. Build the image with `develop` instead of `secure`.
2. Run [tests/qnx-check.sh](tests/qnx-check.sh).
3. Turn each `secpolgenerate:` line in the console log into a rule.

[tests/qnx-check.sh](tests/qnx-check.sh) is the on-target check. It asserts behaviour, never timing. Raw transcripts are in [evidence/](evidence/).

### On the Pi 5 (not yet run)

```bash
source ~/qnx800/qnxsdp-env.sh
make qnx QNX_EXTRA_INC=<dir with sys/rpi_gpio.h>   # add SECPOL=0 for a first bring-up
scripts/deploy-pi.sh qnxuser@<pi>                  # copies to /data/fusebox
# then on the Pi, as root:
sh /data/fusebox/start-fusebox.sh
```

[qnx/start-fusebox.sh](qnx/start-fusebox.sh) pushes the policy and restarts `rpi_gpio` as `gpio_t`, the only type the drivers may message. It then starts the panel under its watchdog. [qnx/fusebox.build](qnx/fusebox.build) is the same as a boot-image fragment. Its policy must be `fusebox.secpol` merged with the Pi's own learned system rules. Wiring and parts are in [docs/hardware.md](docs/hardware.md).

## How the host build stands in for QNX

The host build exists so the logic can be tested without QNX or hardware. It is not the product.
- Servers are Unix sockets under `$FB_ROOT/dev/house`.
- Each server reads the `channel connect` lines of the same secpol file and refuses callers it doesn't allow.
- Callers are identified by peer pid, which the supervisor maps to a type.
- The room (fuse sockets, leak probe, relays) is a file, `$FB_ROOT/sim/pins`, so it survives driver restarts the way real wires do.

## Status

**Verified on QNX 8.0 in QEMU** (x86-64, policy enforced in `secure` mode). Transcripts are in [evidence/](evidence/):
- **Emulated Pi** (the real Pi GPIO code against the stand-in `rpi_gpio`): Fusebox's 63 on-target checks pass.
- **Simulated room:** its 53 checks pass.

What Fusebox's on-target checks cover:
- **Types and priorities.** Every fuse comes up in its own secpol type, and `pidin` shows each one at its configured priority.
- **Who may reach what.**
  - The kernel lets `leak_t` open the valve and `voice_t` open the lights.
  - It refuses `weather_t`, `radio_t` and `voice_t` at the valve.
  - It refuses `weather_t` at the lights, the panel and the GPIO server.
  - A `weather_t` copy of the valve driver can't take over its path.
- **The leak rule.** A wet floor shuts the water off. The water stays off after the floor dries, until a person turns it back on, and that is refused while the floor is wet.
- **Refused commands.** A rogue Weather's attempts to turn the water back on are refused every time, and so is "turn the water on" said to Voice.
- **The water stays off through each of these:**
  - Voice pulled;
  - Radio hung;
  - Weather spinning on every core;
  - the valve driver killed (the leak rule never restarts);
  - a blown fuse;
  - the panel itself killed (its watchdog restarts it, and every fuse is adopted, none restarted).
- **Failures.** Crash, hang and spin are each detected and restarted. A fuse blows after repeated failures and starts again when reseated.
- **GPIO server.** On the emulated Pi, QNX's GPIO server is itself killed. No fuse is mistaken for pulled, and when the server comes back the room is as it was.
- **Weather.** Weather fetches a real forecast through the network stack.

**Verified on the Mac (host build):** `make test` passes: unit tests for the fuse state machine, the policy and `house.conf`, and 14 out of 14 end-to-end tests. The virtual panel was driven in a browser.

**Built with QNX's toolchain, not run:** the Pi 5 build (aarch64) compiles and links, and so does its `secpol.bin`.

**Not yet verified, needs the Pi 5:**
- The real `rpi_gpio`: whether it answers exactly as the stand-in does, and RP1 pull-ups.
- The wiring, and the Pi's own learned system policy.
- A boot image built from the Pi BSP with [qnx/fusebox.build](qnx/fusebox.build) merged in. `rpi_gpio` ships with the Quick Start image, not the BSP.

**Not built yet:**
- Radio is simulated.
- Voice takes text; there is no speech-to-text front end.

## Licence

Apache-2.0, see [LICENSE](LICENSE). QNX SDP, its libraries and `rpi_gpio.h` are QNX's, under their own licences, and are not part of this repository.
