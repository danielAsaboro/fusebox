# Hardware

## Parts (about $110, Pi 5 not counted)

| Part | Rough cost |
|---|---|
| A board with 6 E26/E27 lamp holders (Edison screw), or a vintage plug-fuse panel | $10–35 |
| 6 Edison plug fuses, any rating, intact (or any screw-in base that conducts centre to shell) | $15 |
| 6 warm 3 mm or 5 mm LEDs + 330 Ω resistors (pilot lamps) | $3 |
| 2-channel relay module, 3.3 V logic, active-high | $7 |
| Water sensor module with digital output (low when wet) | $4 |
| 12 V normally-open solenoid valve, 1/2" (bench stand-in for a motorised main shut-off) + 12 V supply, a bottle and tubing | $15 |
| Desk lamp on the second relay (low voltage, e.g. a 5 V USB lamp) | $8 |
| Jumper wire, terminal blocks | $10 |
| USB microphone (for the voice fuse, once it has speech-to-text) | $10 |

Keep everything low-voltage. The fuse panel carries signals only; nothing connects to mains or to a home's water supply. This is a bench demonstration, not a safety device.

Plug fuses screw into an Edison base, the same thread as a lamp holder, so ordinary E26/E27 lamp holders on a board make a working panel.

A normally-open valve fails open: if power is lost, water flows. That suits a bench demo. A real shut-off would use a motorised ball valve that holds its position, which is also how `fb-valve` treats the relay: a driver restart never changes it.

## Pins (BCM numbering)

| Signal | Pin | Direction | Notes |
|---|---|---|---|
| Valve fuse socket | 5 | in, pull-up | fuse in = closed to GND = reads 0 |
| Leak fuse socket | 6 | in, pull-up | |
| Lights fuse socket | 13 | in, pull-up | |
| Voice fuse socket | 19 | in, pull-up | |
| Radio fuse socket | 26 | in, pull-up | |
| Weather fuse socket | 21 | in, pull-up | |
| Valve pilot lamp | 17 | out | LED + 330 Ω to GND |
| Leak pilot lamp | 27 | out | |
| Lights pilot lamp | 22 | out | |
| Voice pilot lamp | 23 | out | |
| Radio pilot lamp | 24 | out | |
| Weather pilot lamp | 25 | out | |
| Leak probe | 16 | in, pull-up | low = wet |
| Shut-off valve relay | 20 | out | high = valve closed (water off) |
| Lamp relay | 12 | out | high = lamp on |

The single source of truth for these numbers is [src/core/house.c](../src/core/house.c) and [include/house.h](../include/house.h).

## Wiring a fuse socket

Each socket's centre contact goes to its GPIO pin, and its screw shell goes to GND. An intact plug fuse conducts, so screwing it in pulls the pin low. The supervisor debounces the reading over three ticks, so a fuse half-way through a turn doesn't flap.

The lamp for each fuse is a pilot LED mounted beside the socket, as on old panels. A plug fuse's brass base blocks light from behind, so the glow can't come through the fuse window itself. The virtual panel draws the glow in the window because a screen can.

## Relay modules

Many cheap relay boards are active-low: the relay closes when the pin goes low. Buy an active-high board, or swap the `gpio_write` values in `fb-valve.c` and `fb-lights.c`.

## Open questions to settle on the bench

- The exact path and secpol type of the GPIO server on the Quick Start image (`ls /dev/gpio`, `pidin -f a`).
- Whether `RPI_GPIO_PUD` pull-ups work on the Pi 5's RP1 pins through `rpi_gpio`. If they don't, fit external 10 kΩ pull-ups.
