/*
 * fb-leak: the rule that matters. When the probe gets wet, shut the water
 * off and keep it off. It stays off after the floor dries, until a person
 * turns it back on (fbctl reopen, or the panel), the way a real leak
 * shut-off works: someone has to look at the leak first.
 *
 * Runs at the highest priority of any fuse except the valve driver, and
 * talks only to the valve. While shut, it re-commands the valve on every
 * check, so a restarted valve driver can't leave the water on.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../common/fbproc.h"

#define CHECK_MS 50
#define CALL_MS  500

static volatile int  g_wet, g_shut, g_valve_ok, g_reopen_asked;
static volatile long g_checks;

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    if (fbproc_common(req, rep)) return;
    switch (req->op) {
    case FB_OP_STATUS:
        fb_body_text(rep, "{\"wet\":%s,\"shutoff\":%s,\"valve_ok\":%s,\"checks\":%ld}",
                     g_wet ? "true" : "false", g_shut ? "true" : "false",
                     g_valve_ok ? "true" : "false", g_checks);
        return;
    case FB_OP_REOPEN:
        if (g_wet) {
            rep->status = EBUSY;
            fb_body_text(rep, "the floor is still wet; water stays off");
            return;
        }
        g_reopen_asked = 1;
        fb_body_text(rep, g_shut ? "turning the water back on" : "the water is on");
        return;
    default:
        rep->status = ENOSYS;
    }
}

static int set_valve(fb_conn *valve, int shut)
{
    fb_body req, rep;
    fb_body_init(&req, FB_OP_SET_VALVE);
    req.arg = shut;
    if (fb_call(valve, &req, &rep, CALL_MS) != 0 || rep.status != 0) return -1;
    g_shut = shut;
    return 0;
}

int main(void)
{
    fbproc_init("leak");
    if (fb_serve_thread("leak", handle, NULL) != 0) { perror("leak: serve"); return 1; }

    fb_conn valve;
    fb_conn_init(&valve, "valve");
    int reported_down = 0, primed = 0;

    fb_log("watching the floor");
    for (;;) {
        fb_body req, rep;
        fb_body_init(&req, FB_OP_STATUS);
        if (!primed && fb_call(&valve, &req, &rep, CALL_MS) == 0 && rep.status == 0) {
            /* Pick up a shut valve left by an earlier run of this rule. */
            g_shut = strstr(rep.data, "\"shutoff\":true") != NULL;
            primed = 1;
        }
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

        if (rep.arg) {
            if (!g_wet) fb_log("water on the floor: shutting the water off");
            g_wet = 1;
            g_reopen_asked = 0;
            set_valve(&valve, 1);
        } else {
            if (g_wet) fb_log("probe dry; water stays off until someone turns it back on");
            g_wet = 0;
            if (g_reopen_asked) {
                if (set_valve(&valve, 0) == 0) { g_reopen_asked = 0; fb_log("water back on"); }
            } else if (g_shut) {
                set_valve(&valve, 1); /* every check: survives a valve driver restart */
            }
        }
        fb_sleep_ms(CHECK_MS);
    }
}
