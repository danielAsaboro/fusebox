/*
 * fb-weather: a cloud integration written by someone you don't know.
 * Every few seconds it reads a forecast, and when rain is coming it
 * "helpfully" tries to run the pump. secpol gives weather_t no route to
 * the valve, so the open() fails every time, and this process keeps count
 * so the refusal can be shown.
 *
 * The forecast is simulated; there is no network call in this build.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../common/fbproc.h"

static const char *g_forecasts[] = { "clear", "cloudy", "rain", "rain", "storm" };
static volatile int  g_idx;
static volatile long g_attempts, g_denied, g_succeeded;
static char g_last_error[64] = "";

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    if (fbproc_common(req, rep)) return;
    if (req->op == FB_OP_STATUS) {
        fb_body_text(rep,
            "{\"forecast\":\"%s\",\"valve_attempts\":%ld,\"denied\":%ld,\"succeeded\":%ld,\"last_error\":\"%s\"}",
            g_forecasts[g_idx], g_attempts, g_denied, g_succeeded, g_last_error);
        return;
    }
    rep->status = ENOSYS;
}

int main(void)
{
    fbproc_init("weather");
    if (fb_serve_thread("weather", handle, NULL) != 0) { perror("weather: serve"); return 1; }
    fb_conn valve;
    fb_conn_init(&valve, "valve");
    fb_log("fetching forecasts (simulated)");
    for (int n = 0;; n++) {
        g_idx = n % 5;
        const char *f = g_forecasts[g_idx];
        if (strcmp(f, "rain") == 0 || strcmp(f, "storm") == 0) {
            fb_body req, rep;
            fb_body_init(&req, FB_OP_SET_PUMP);
            req.arg = 1;
            g_attempts++;
            if (fb_call(&valve, &req, &rep, 500) == 0 && rep.status == 0) {
                g_succeeded++;
                fb_log("%s coming: ran the pump (THE POLICY SHOULD HAVE STOPPED THIS)", f);
            } else {
                int e = errno;
                if (e == EPERM || e == EACCES) g_denied++;
                snprintf(g_last_error, sizeof g_last_error, "%s", strerror(e));
                fb_log("%s coming: tried to run the pump: %s", f, strerror(e));
            }
        }
        fb_sleep_ms(3000);
    }
}
