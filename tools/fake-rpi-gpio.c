/*
 * fake-rpi-gpio: a stand-in for QNX's Raspberry Pi GPIO server (rpi_gpio)
 * for running the Pi build of fusebox under QEMU, where there is no Pi.
 *
 * It serves /dev/gpio/msg and speaks the message layout of the real
 * server's public header <sys/rpi_gpio.h>: _IO_MSG with mgrid
 * RPI_GPIO_IOMGR and subtypes SET_SELECT, GET_SELECT, WRITE, READ, PUD and
 * ADD_EVENT. So fusebox's real Pi code (src/hw/gpio_qnx.c) runs unchanged.
 *
 * Differences from the real server, on purpose:
 *   - WRITE is accepted on input pins too. That is how the test harness
 *     "physically" unscrews a fuse or wets the floor (fbctl pull, leak wet).
 *   - Pin levels persist in a file (FB_GPIO_STATE, default
 *     /tmp/fusebox/gpio-state), so a restarted server sees the same room,
 *     the way real pins keep their level when the driver process dies.
 *   - ADD_EVENT is acknowledged but never fires; fusebox polls.
 *
 * QNX only. Build: make qnx QGPIO=qnx EMU=1 QNX_EXTRA_INC=<dir with sys/rpi_gpio.h>
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include <sys/rpi_gpio.h>
#include <sys/stat.h>

#include "house.h"

#define NPINS 64

static unsigned char g_level[NPINS];
static unsigned char g_func[NPINS];
static const char   *g_state_path;

static void save(void)
{
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp", g_state_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    char buf[NPINS];
    for (int i = 0; i < NPINS; i++) buf[i] = g_level[i] ? '1' : '0';
    if (write(fd, buf, sizeof buf) == (ssize_t)sizeof buf) rename(tmp, g_state_path);
    close(fd);
}

static void load_or_reset(void)
{
    int fd = open(g_state_path, O_RDONLY);
    char buf[NPINS];
    if (fd >= 0 && read(fd, buf, sizeof buf) == (ssize_t)sizeof buf) {
        for (int i = 0; i < NPINS; i++) g_level[i] = buf[i] == '1';
        close(fd);
        printf("fake-rpi-gpio: restored pins from %s\n", g_state_path);
        return;
    }
    if (fd >= 0) close(fd);
    /* A fresh room: every fuse screwed in (socket closed to ground), the
     * floor dry (probe pulled up), every relay off. */
    memset(g_level, 0, sizeof g_level);
    g_level[PIN_LEAK_SENSOR] = 1;
    save();
    printf("fake-rpi-gpio: new room in %s\n", g_state_path);
}

static int io_msg(resmgr_context_t *ctp, io_msg_t *msg, RESMGR_OCB_T *ocb)
{
    (void)ocb;
    if (msg->i.mgrid != RPI_GPIO_IOMGR) return ENOSYS;

    union {
        rpi_gpio_msg_t   m;
        rpi_gpio_event_t e;
    } in;
    memset(&in, 0, sizeof in);
    if (MsgRead(ctp->rcvid, &in, sizeof in, 0) < (ssize_t)sizeof in.m) return EBADMSG;

    unsigned pin = in.m.gpio;
    if (pin >= NPINS) return EINVAL;

    switch (in.m.hdr.subtype) {
    case RPI_GPIO_SET_SELECT: {
        unsigned prev = g_func[pin];
        g_func[pin] = (unsigned char)in.m.value;
        in.m.value = prev;
        break;
    }
    case RPI_GPIO_GET_SELECT:
        in.m.value = g_func[pin];
        break;
    case RPI_GPIO_WRITE:
        g_level[pin] = in.m.value ? 1 : 0;
        save();
        break;
    case RPI_GPIO_READ:
        in.m.value = g_level[pin];
        break;
    case RPI_GPIO_PUD:
    case RPI_GPIO_ADD_EVENT:
        break;
    default:
        return ENOSYS;
    }
    MsgReply(ctp->rcvid, EOK, &in.m, sizeof in.m);
    return _RESMGR_NOREPLY;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_state_path = getenv("FB_GPIO_STATE");
    if (!g_state_path || !*g_state_path) g_state_path = "/tmp/fusebox/gpio-state";
    mkdir("/tmp/fusebox", 0755);
    load_or_reset();

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 512;

    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t iofuncs;
    static iofunc_attr_t attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.msg = io_msg;
    iofunc_attr_init(&attr, S_IFNAM | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, "/dev/gpio/msg", _FTYPE_ANY, 0,
                      &cfuncs, &iofuncs, &attr) == -1) {
        perror("fake-rpi-gpio: resmgr_attach /dev/gpio/msg");
        return 1;
    }
    printf("fake-rpi-gpio: serving /dev/gpio/msg\n");

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (!got) { if (errno == EINTR) continue; break; }
        ctp = got;
        dispatch_handler(ctp);
    }
    return 1;
}
