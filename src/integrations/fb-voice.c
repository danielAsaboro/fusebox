/*
 * fb-voice: turns a spoken phrase into an action. The phrase arrives as
 * text (FB_OP_SAY) from fbctl, the virtual panel, or a speech-to-text
 * front end. Voice may drive the lamp. It may not touch the water: secpol
 * gives voice_t no route to the valve, and this file tries anyway so the
 * refusal is visible.
 */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../common/fbproc.h"

static fb_conn g_lights, g_valve;
static long    g_heard;
static char    g_last[128];

static int has(const char *s, const char *word)
{
    return strstr(s, word) != NULL;
}

static void act(const char *said, fb_body *rep)
{
    char s[256];
    size_t i = 0;
    for (; said[i] && i + 1 < sizeof s; i++) s[i] = (char)tolower((unsigned char)said[i]);
    s[i] = '\0';

    int on = has(s, " on") || has(s, "turn on") || has(s, "switch on");
    int off = has(s, " off") || has(s, "turn off") || has(s, "switch off");

    if (has(s, "light") || has(s, "lamp")) {
        if (on == off) { fb_body_text(rep, "say lights on or lights off"); return; }
        fb_body req, r;
        fb_body_init(&req, FB_OP_SET_LAMP);
        req.arg = on;
        if (fb_call(&g_lights, &req, &r, 500) != 0) {
            rep->status = errno;
            fb_body_text(rep, "lights unavailable: %s", strerror(errno));
            return;
        }
        fb_body_text(rep, "lights %s", on ? "on" : "off");
        return;
    }
    if (has(s, "water") || has(s, "valve") || has(s, "tap")) {
        fb_body req, r;
        fb_body_init(&req, FB_OP_SET_VALVE);
        req.arg = !on; /* "water on" opens the valve */
        if (fb_call(&g_valve, &req, &r, 500) != 0) {
            rep->status = errno;
            fb_body_text(rep, "water refused: %s", strerror(errno));
            fb_log("tried the water valve: %s", strerror(errno));
            return;
        }
        fb_body_text(rep, "water %s", on ? "on" : "off"); /* policy is wrong if this prints */
        return;
    }
    rep->status = EINVAL;
    fb_body_text(rep, "didn't catch that");
}

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    if (fbproc_common(req, rep)) return;
    switch (req->op) {
    case FB_OP_SAY:
        g_heard++;
        snprintf(g_last, sizeof g_last, "%s", req->data);
        act(req->data, rep);
        fb_log("heard \"%s\" -> %s", req->data, rep->data);
        return;
    case FB_OP_STATUS:
        fb_body_text(rep, "{\"heard\":%ld}", g_heard);
        return;
    default:
        rep->status = ENOSYS;
    }
}

int main(void)
{
    fbproc_init("voice");
    fb_conn_init(&g_lights, "lights");
    fb_conn_init(&g_valve, "valve");
    fb_log("listening");
    fb_serve("voice", handle, NULL);
    perror("voice: serve");
    return 1;
}
