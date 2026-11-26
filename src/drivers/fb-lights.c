/*
 * fb-lights: the driver that owns the lamp relay. Serves /dev/house/lights.
 * Only voice_t (and the supervisor) may open it.
 */
#include <errno.h>
#include <stdio.h>
#include "../common/fbproc.h"
#include "../hw/gpio.h"

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)ctx;
    if (fbproc_common(req, rep)) return;
    switch (req->op) {
    case FB_OP_SET_LAMP: {
        int on = req->arg ? 1 : 0;
        if (gpio_write(PIN_LAMP_RELAY, on) != 0) { rep->status = errno ? errno : EIO; return; }
        fb_log("lamp %s (asked by pid %d)", on ? "on" : "off", who->pid);
        rep->arg = on;
        return;
    }
    case FB_OP_STATUS: {
        int v = gpio_read(PIN_LAMP_RELAY);
        fb_body_text(rep, "{\"lamp\":%s}", v == 1 ? "true" : "false");
        return;
    }
    default:
        rep->status = ENOSYS;
    }
}

int main(void)
{
    fbproc_init("lights");
    if (gpio_open() != 0 || gpio_output(PIN_LAMP_RELAY) != 0) {
        perror("lights: gpio");
        return 1;
    }
    /* Unlike the pump, the lamp keeps its state across a driver restart:
     * a person should not be plunged into darkness by a software fault. */
    fb_log("serving /dev/house/lights");
    fb_serve("lights", handle, NULL);
    perror("lights: serve");
    return 1;
}
