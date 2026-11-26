/*
 * Pins. On the Pi (gpio_qnx.c) this is a client of the stock rpi_gpio
 * resource manager at /dev/gpio/msg. On the host (gpio_sim.c) the "room"
 * is a file, $FB_ROOT/sim/pins: one character per BCM pin, so fbctl and
 * the virtual panel can unscrew a fuse or wet the floor, and every driver
 * sees the same physical world even after it restarts.
 */
#ifndef FB_GPIO_H
#define FB_GPIO_H

#define GPIO_PINS 41

int  gpio_open(void);                  /* 0, or -1 with errno */
int  gpio_input(int pin, int pull_up);
int  gpio_output(int pin);
int  gpio_read(int pin);               /* 0, 1, or -1 */
int  gpio_write(int pin, int value);

/* Host only: create the room with every fuse in, the floor dry, relays off. */
int  gpio_sim_reset(void);

#endif
