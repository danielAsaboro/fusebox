/*
 * fb-leak: the rule that matters. While the probe is wet, keep the pump
 * running; once the floor has stayed dry for a while, stop it.
 *
 * Runs at the highest priority of any fuse except the valve driver, and
 * talks only to the valve. If the valve driver restarts, the next call
 * reconnects and the pump is commanded again on the very next check.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../common/fbproc.h"

#define CHECK_MS     50
#define DRY_HOLD_MS  2000
#define CALL_MS      500

static volatile int  g_wet, g_pump, g_valve_ok;
static volatile long g_checks;

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    if (fbproc_common(req, rep)) return;
    if (req->op == FB_OP_STATUS) {
        fb_body_text(rep, "{\"wet\":%s,\"pump\":%s,\"valve_ok\":%s,\"checks\":%ld}",
                     g_wet ? "true" : "false", g_pump ? "true" : "false",
                     g_valve_ok ? "true" : "false", g_checks);
        return;
    }
    rep->status = ENOSYS;
}

static int set_pump(fb_conn *valve, int on)
{
    fb_body req, rep;
    fb_body_init(&req, FB_OP_SET_PUMP);
    req.arg = on;
    if (fb_call(valve, &req, &rep, CALL_MS) != 0 || rep.status != 0) return -1;
    g_pump = on;
    return 0;
}

int main(void)
{
    fbproc_init("leak");
    if (fb_serve_thread("leak", handle, NULL) != 0) { perror("leak: serve"); return 1; }

    fb_conn valve;
    fb_conn_init(&valve, "valve");
    int64_t last_wet = 0;
    int reported_down = 0;

    fb_log("watching the floor");
    for (;;) {
        fb_body req, rep;
        fb_body_init(&req, FB_OP_READ_LEAK);
        if (fb_call(&valve, &req, &rep, CALL_MS) != 0 || rep.status != 0) {
            if (!reported_down) fb_log("valve unreachable (%s); retrying",
                                       strerror(errno ? errno : rep.status));
            reported_down = 1;
            g_valve_ok = 0;
            fb_sleep_ms(CHECK_MS);
            continue;
        }
        if (reported_down) fb_log("valve back");
        reported_down = 0;
        g_valve_ok = 1;
        g_checks++;

        int64_t now = fb_now_ms();
        if (rep.arg) {
            if (!g_wet) fb_log("water detected, running the pump");
            g_wet = 1;
            last_wet = now;
            set_pump(&valve, 1); /* every check: survives a valve restart */
        } else {
            if (g_wet) fb_log("probe dry");
            g_wet = 0;
            if (g_pump && now - last_wet > DRY_HOLD_MS) {
                if (set_pump(&valve, 0) == 0) fb_log("floor stayed dry, pump off");
            }
        }
        fb_sleep_ms(CHECK_MS);
    }
}
