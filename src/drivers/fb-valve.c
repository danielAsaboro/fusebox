/*
 * fb-valve: the driver that owns the leak probe and the pump relay.
 * Serves /dev/house/valve. Only leak_t (and the supervisor) may open it.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "../common/fbproc.h"
#include "../hw/gpio.h"

static int g_pump;

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)ctx;
    if (fbproc_common(req, rep)) return;
    switch (req->op) {
    case FB_OP_READ_LEAK: {
        int v = gpio_read(PIN_LEAK_SENSOR);
        if (v < 0) { rep->status = errno ? errno : EIO; return; }
        rep->arg = v == 0; /* water closes the probe to ground */
        return;
    }
    case FB_OP_SET_PUMP: {
        int on = req->arg ? 1 : 0;
        if (gpio_write(PIN_PUMP_RELAY, on) != 0) { rep->status = errno ? errno : EIO; return; }
        if (on != g_pump) fb_log("pump %s (asked by pid %d)", on ? "on" : "off", who->pid);
        g_pump = on;
        rep->arg = on;
        return;
    }
    case FB_OP_STATUS: {
        int v = gpio_read(PIN_LEAK_SENSOR);
        fb_body_text(rep, "{\"wet\":%s,\"pump\":%s}", v == 0 ? "true" : "false",
                     g_pump ? "true" : "false");
        return;
    }
    default:
        rep->status = ENOSYS;
    }
}

int main(void)
{
    fbproc_init("valve");
    if (gpio_open() != 0 || gpio_input(PIN_LEAK_SENSOR, 1) != 0 ||
        gpio_output(PIN_PUMP_RELAY) != 0) {
        perror("valve: gpio");
        return 1;
    }
    gpio_write(PIN_PUMP_RELAY, 0); /* a fresh driver starts with the pump off */
    fb_log("serving /dev/house/valve");
    fb_serve("valve", handle, NULL);
    perror("valve: serve");
    return 1;
}
