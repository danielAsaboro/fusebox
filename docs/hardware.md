# Hardware

## Parts (about $110, Pi 5 not counted)

| Part | Rough cost |
|---|---|
| Vintage 4–6 plug-fuse panel, Edison base (eBay, salvage) | $35 |
| 6 Edison plug fuses, any rating, intact | $15 |
| 6 warm 3 mm or 5 mm LEDs + 330 Ω resistors (pilot lamps) | $3 |
| 2-channel relay module, 3.3 V logic, active-high | $7 |
| Water sensor module with digital output (low when wet) | $4 |
| 5 V submersible pump + tray of water | $8 |
| Desk lamp on the second relay (low voltage, e.g. a 5 V USB lamp) | $8 |
| Jumper wire, terminal blocks | $10 |
| USB speaker + USB microphone (for the voice fuse, later) | $20 |

Keep everything low-voltage. The fuse panel carries signals only; nothing connects to mains.

## Pins (BCM numbering)

| Signal | Pin | Direction | Notes |
|---|---|---|---|
| Valve fuse socket | 5 | in, pull-up | fuse in = closed to GND = reads 0 |
| Leak fuse socket | 6 | in, pull-up | |
| Lights fuse socket | 13 | in, pull-up | |
| Voice fuse socket | 19 | in, pull-up | |
| Zigbee fuse socket | 26 | in, pull-up | |
| Weather fuse socket | 21 | in, pull-up | |
| Valve pilot lamp | 17 | out | LED + 330 Ω to GND |
| Leak pilot lamp | 27 | out | |
| Lights pilot lamp | 22 | out | |
| Voice pilot lamp | 23 | out | |
| Zigbee pilot lamp | 24 | out | |
| Weather pilot lamp | 25 | out | |
| Leak probe | 16 | in, pull-up | low = wet |
| Pump relay | 20 | out | high = pump on |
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
