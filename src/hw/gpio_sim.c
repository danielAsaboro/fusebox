#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gpio.h"
#include "house.h"
#include "../ipc/ipc.h"

static char g_path[512];

/* Host: under $FB_ROOT. QNX (QEMU runs): under $FB_SIM_ROOT or /tmp/fusebox. */
static const char *room_root(void)
{
    const char *r = getenv("FB_SIM_ROOT");
    if (r && *r) return r;
#ifdef __QNXNTO__
    return "/tmp/fusebox";
#else
    return fb_root();
#endif
}

static const char *pins_path(void)
{
    if (!g_path[0]) snprintf(g_path, sizeof g_path, "%s/sim/pins", room_root());
    return g_path;
}

/* Read-modify-write under an advisory lock so two drivers never tear it. */
static int with_pins(int pin, int set, int value)
{
    if (pin < 0 || pin >= GPIO_PINS) { errno = EINVAL; return -1; }
    int fd = open(pins_path(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    if (flock(fd, set ? LOCK_EX : LOCK_SH) != 0) { close(fd); return -1; }
    char buf[GPIO_PINS];
    ssize_t n = pread(fd, buf, sizeof buf, 0);
    int rc = -1;
    if (n == (ssize_t)sizeof buf) {
        if (set) {
            buf[pin] = value ? '1' : '0';
            rc = pwrite(fd, &buf[pin], 1, pin) == 1 ? 0 : -1;
        } else {
            rc = buf[pin] == '1';
        }
    } else {
        errno = EIO;
    }
    flock(fd, LOCK_UN);
    close(fd);
    return rc;
}

int gpio_open(void)
{
    return access(pins_path(), R_OK | W_OK);
}

int gpio_input(int pin, int pull_up) { (void)pin; (void)pull_up; return 0; }
int gpio_output(int pin) { (void)pin; return 0; }
int gpio_read(int pin) { return with_pins(pin, 0, 0); }
int gpio_write(int pin, int value) { return with_pins(pin, 1, value); }

int gpio_sim_reset(void)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s/sim", room_root());
    mkdir(room_root(), 0755);
    mkdir(dir, 0755);

    char buf[GPIO_PINS];
    memset(buf, '0', sizeof buf);          /* fuse sockets closed = all fuses in */
    buf[PIN_LEAK_SENSOR] = '1';            /* pulled up = dry */
    int fd = open(pins_path(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, buf, sizeof buf) == (ssize_t)sizeof buf;
    close(fd);
    return ok ? 0 : -1;
}
