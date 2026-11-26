/*
 * fb-valve: the driver that owns the leak probe and the water shut-off
 * valve relay. Serves /dev/house/valve. Only leak_t (and the supervisor)
 * may open it.
 *
 * A restarted driver leaves the relay as it finds it. A real motorised
 * valve holds its position when its controller dies, and a driver crash
 * must never turn the water back on.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "../common/fbproc.h"
#include "../hw/gpio.h"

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
    case FB_OP_SET_VALVE: {
        int shut = req->arg ? 1 : 0;
        int was = gpio_read(PIN_VALVE_RELAY);
        if (gpio_write(PIN_VALVE_RELAY, shut) != 0) { rep->status = errno ? errno : EIO; return; }
        if (was != shut) fb_log("water %s (asked by pid %d)", shut ? "shut off" : "turned on", who->pid);
        rep->arg = shut;
        return;
    }
    case FB_OP_STATUS: {
        int v = gpio_read(PIN_LEAK_SENSOR);
        int shut = gpio_read(PIN_VALVE_RELAY);
        fb_body_text(rep, "{\"wet\":%s,\"shutoff\":%s}", v == 0 ? "true" : "false",
                     shut == 1 ? "true" : "false");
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
        gpio_output(PIN_VALVE_RELAY) != 0) {
        perror("valve: gpio");
        return 1;
    }
    fb_log("serving /dev/house/valve; water %s", gpio_read(PIN_VALVE_RELAY) == 1 ? "off" : "on");
    fb_serve("valve", handle, NULL);
    perror("valve: serve");
    return 1;
}
