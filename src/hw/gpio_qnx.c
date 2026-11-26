/*
 * Pins on the Pi 5 under QNX 8.0, through the stock GPIO resource manager
 * (rpi_gpio, from gitlab.com/qnx/projects/rpi-gpio) at /dev/gpio/msg.
 * The message layout comes from its public header <sys/rpi_gpio.h>,
 * which the Quick Start image ships; it is included, not copied.
 */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/rpi_gpio.h>

#include "gpio.h"

static int g_fd = -1;

static int send_msg(unsigned subtype, unsigned pin, unsigned value, int want_reply)
{
    if (g_fd < 0 && gpio_open() != 0) return -1;
    rpi_gpio_msg_t msg = {
        .hdr.type = _IO_MSG,
        .hdr.mgrid = RPI_GPIO_IOMGR,
        .hdr.subtype = subtype,
        .gpio = pin,
        .value = value,
    };
    if (MsgSend(g_fd, &msg, sizeof msg, want_reply ? &msg : NULL,
                want_reply ? sizeof msg : 0) == -1) {
        int e = errno;
        close(g_fd);          /* the GPIO server is a process too; it may restart */
        g_fd = -1;
        errno = e;
        return -1;
    }
    return want_reply ? (int)msg.value : 0;
}

int gpio_open(void)
{
    if (g_fd >= 0) return 0;
    g_fd = open("/dev/gpio/msg", O_RDWR);
    return g_fd < 0 ? -1 : 0;
}

int gpio_input(int pin, int pull_up)
{
    if (send_msg(RPI_GPIO_SET_SELECT, (unsigned)pin, RPI_GPIO_FUNC_IN, 0) != 0) return -1;
    return send_msg(RPI_GPIO_PUD, (unsigned)pin,
                    pull_up ? RPI_GPIO_PUD_UP : RPI_GPIO_PUD_OFF, 0);
}

int gpio_output(int pin)
{
    return send_msg(RPI_GPIO_SET_SELECT, (unsigned)pin, RPI_GPIO_FUNC_OUT, 0);
}

int gpio_read(int pin)
{
    int v = send_msg(RPI_GPIO_READ, (unsigned)pin, 0, 1);
    return v < 0 ? -1 : (v ? 1 : 0);
}

int gpio_write(int pin, int value)
{
    return send_msg(RPI_GPIO_WRITE, (unsigned)pin, value ? 1 : 0, 0);
}

#ifdef FB_SIM_ROOM
/* Emulated Pi (tools/fake-rpi-gpio): the GPIO server owns the room. */
int gpio_sim_reset(void) { return 0; }
#else
int gpio_sim_reset(void) { errno = ENOTSUP; return -1; }
#endif
