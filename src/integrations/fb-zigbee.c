/*
 * fb-zigbee: the radio integration. This build simulates the radio: a
 * hallway door contact and a temperature sensor reporting every couple of
 * seconds. It exists to be the fragile part people complain about (a
 * dongle unplugged, a stack that wedges) and to show that when it dies or
 * hangs, nothing else in the house notices.
 *
 * A real coordinator over USB serial (devc-serusb) is not wired up yet.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "../common/fbproc.h"

static volatile int    g_door_open;
static volatile double g_temp_c = 20.5;
static volatile long   g_reports;

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    if (fbproc_common(req, rep)) return;
    if (req->op == FB_OP_STATUS) {
        fb_body_text(rep, "{\"radio\":\"simulated\",\"door\":\"%s\",\"temp_c\":%.1f,\"reports\":%ld}",
                     g_door_open ? "open" : "closed", g_temp_c, g_reports);
        return;
    }
    rep->status = ENOSYS;
}

int main(void)
{
    fbproc_init("zigbee");
    if (fb_serve_thread("zigbee", handle, NULL) != 0) { perror("zigbee: serve"); return 1; }
    srand((unsigned)fb_now_ms());
    fb_log("radio up (simulated)");
    for (;;) {
        fb_sleep_ms(2000);
        g_temp_c += ((rand() % 5) - 2) * 0.1;
        if (rand() % 6 == 0) g_door_open = !g_door_open;
        g_reports++;
    }
}
