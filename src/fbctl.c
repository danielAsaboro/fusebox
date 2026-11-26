/*
 * fbctl: talk to the fuse box from a shell.
 *
 *   fbctl status [--json]          every fuse, and the room
 *   fbctl events                   what the panel has seen
 *   fbctl say "lights off"         speak to the voice fuse
 *   fbctl reopen                   turn the water back on after a leak
 *   fbctl query <fuse>             one fuse's own status line
 *   fbctl fault <fuse> crash|hang|spin   (weather also: rogue)
 *   fbctl wait <fuse> <state> [ms] block until a fuse reaches a state
 *   fbctl probe <server>           open /dev/house/<server> and ping it
 *
 * Simulated room only (host build, QEMU; on the Pi you use your hands):
 *   fbctl pull <fuse> | insert <fuse>
 *   fbctl leak wet | dry
 */
#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "fb.h"
#include "house.h"
#include "common/fbproc.h"
#include "hw/gpio.h"
#include "ipc/ipc.h"

static int call(const char *server, uint16_t op, const char *data, fb_body *rep, int ms)
{
    fb_conn c;
    fb_conn_init(&c, server);
    fb_body req;
    fb_body_init(&req, op);
    if (data) fb_body_text(&req, "%s", data);
    int rc = fb_call(&c, &req, rep, ms);
    int e = errno;
    fb_conn_close(&c);
    errno = e;
    if (rc != 0) {
        if (e == ENOENT && !strcmp(server, "panel"))
            fprintf(stderr, "fbctl: /dev/house/panel is not there (is fuseboxd running?)\n");
        else if (e == ENOENT)
            fprintf(stderr, "fbctl: /dev/house/%s is not there (its fuse is out, blown or restarting)\n", server);
        else fprintf(stderr, "fbctl: %s: %s\n", server, strerror(e));
    }
    return rc;
}

/* Pull a string value out of the panel's flat JSON for one fuse. */
static int fuse_field(const char *json, const char *fuse, const char *key, char *out, size_t n)
{
    char needle[64];
    snprintf(needle, sizeof needle, "\"name\":\"%s\"", fuse);
    const char *p = strstr(json, needle);
    if (!p) return -1;
    const char *end = strchr(p, '}');
    char k[40];
    snprintf(k, sizeof k, "\"%s\":", key);
    const char *v = strstr(p, k);
    if (!v || (end && v > end)) return -1;
    v += strlen(k);
    if (*v == '"') v++;
    size_t i = 0;
    while (v[i] && v[i] != '"' && v[i] != ',' && v[i] != '}' && i + 1 < n) { out[i] = v[i]; i++; }
    out[i] = '\0';
    return 0;
}

static int cmd_status(int json)
{
    fb_body rep;
    if (call("panel", FB_OP_PANEL_STATUS, NULL, &rep, 1000) != 0) return 1;
    if (json) { printf("%s\n", rep.data); return 0; }
    printf("%-8s %-11s %-11s %5s %8s %8s\n", "fuse", "kind", "state", "prio", "pid", "restarts");
    for (int i = 0; i < HOUSE_FUSES; i++) {
        const fuse_def *d = &house_fuses[i];
        char kind[16], state[16], pid[16], restarts[16];
        fuse_field(rep.data, d->name, "kind", kind, sizeof kind);
        fuse_field(rep.data, d->name, "state", state, sizeof state);
        fuse_field(rep.data, d->name, "pid", pid, sizeof pid);
        fuse_field(rep.data, d->name, "restarts", restarts, sizeof restarts);
        printf("%-8s %-11s %-11s %5d %8s %8s\n", d->name, kind, state, d->priority,
               strcmp(pid, "0") ? pid : "-", restarts);
    }
    const char *room = strstr(rep.data, "\"room\":");
    if (room) {
        room += 7;
        int n = (int)strlen(room);
        if (n > 0 && room[n - 1] == '}') n--; /* the outer object's brace */
        printf("room: %.*s\n", n, room);
    }
    return 0;
}

static int cmd_wait(const char *fuse, const char *want, int ms)
{
    if (!house_find(fuse)) { fprintf(stderr, "fbctl: no fuse %s\n", fuse); return 2; }
    int64_t deadline = fb_now_ms() + ms;
    char state[16] = "?";
    while (fb_now_ms() < deadline) {
        fb_body rep;
        fb_conn c;
        fb_conn_init(&c, "panel");
        fb_body req;
        fb_body_init(&req, FB_OP_PANEL_STATUS);
        if (fb_call(&c, &req, &rep, 500) == 0 &&
            fuse_field(rep.data, fuse, "state", state, sizeof state) == 0 &&
            strcmp(state, want) == 0) {
            fb_conn_close(&c);
            return 0;
        }
        fb_conn_close(&c);
        fb_sleep_ms(50);
    }
    fprintf(stderr, "fbctl: %s still %s after %d ms (wanted %s)\n", fuse, state, ms, want);
    return 1;
}

#ifdef FB_SIM_ROOM
static int cmd_pin(int pin, int value, const char *what)
{
    if (gpio_write(pin, value) != 0) {
        fprintf(stderr, "fbctl: cannot change the room (%s): %s\n", what, strerror(errno));
        return 1;
    }
    return 0;
}
#endif

static void usage(void)
{
    fprintf(stderr,
        "usage: fbctl status [--json] | events | say PHRASE | query FUSE | reopen\n"
        "             fault FUSE crash|hang|spin|rogue | wait FUSE STATE [MS] | probe SERVER\n"
#ifdef FB_SIM_ROOM
        "             pull FUSE | insert FUSE | leak wet|dry\n"
#endif
        "fuses: valve leak lights voice radio weather\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(); return 2; }
    if (!getenv("FB_HOUSE")) {
        /* The same house.conf fuseboxd reads: the one next to the binaries. */
        char self[PATH_MAX], conf[PATH_MAX];
        if (realpath(argv[0], self)) {
            snprintf(conf, sizeof conf, "%s/house.conf", dirname(self));
            if (access(conf, R_OK) == 0) setenv("FB_HOUSE", conf, 1);
        }
    }
    const char *cmd = argv[1];
    fb_body rep;

    if (!strcmp(cmd, "status")) return cmd_status(argc > 2 && !strcmp(argv[2], "--json"));

    if (!strcmp(cmd, "events")) {
        if (call("panel", FB_OP_PANEL_EVENTS, NULL, &rep, 1000) != 0) return 1;
        fputs(rep.data, stdout);
        return 0;
    }
    if (!strcmp(cmd, "say") && argc > 2) {
        char phrase[512] = "";
        for (int i = 2; i < argc; i++) {
            strncat(phrase, argv[i], sizeof phrase - strlen(phrase) - 2);
            if (i + 1 < argc) strcat(phrase, " ");
        }
        if (call("voice", FB_OP_SAY, phrase, &rep, 1500) != 0) return 1;
        printf("%s\n", rep.data);
        return rep.status ? 1 : 0;
    }
    if (!strcmp(cmd, "reopen") && argc == 2) {
        if (call("panel", FB_OP_PANEL_REOPEN, NULL, &rep, 1500) != 0) return 1;
        printf("%s\n", rep.data);
        return rep.status ? 1 : 0;
    }
    if (!strcmp(cmd, "query") && argc == 3) {
        if (call("panel", FB_OP_PANEL_QUERY, argv[2], &rep, 1500) != 0) return 1;
        printf("%s\n", rep.data);
        return rep.status ? 1 : 0;
    }
    if (!strcmp(cmd, "fault") && argc == 4) {
        char data[64];
        snprintf(data, sizeof data, "%s %s", argv[2], argv[3]);
        if (call("panel", FB_OP_PANEL_FAULT, data, &rep, 1500) != 0) return 1;
        printf("%s\n", rep.data);
        return rep.status ? 1 : 0;
    }
    if (!strcmp(cmd, "probe") && argc == 3) {
        /* Open /dev/house/<server> and PING it. Run under `on -T <type>` on
         * QNX to see what the kernel lets that type reach. */
        fb_conn c;
        fb_conn_init(&c, argv[2]);
        fb_body req;
        fb_body_init(&req, FB_OP_PING);
        int rc = fb_call(&c, &req, &rep, 1000);
        int e = errno;
        fb_conn_close(&c);
        if (rc == 0) { printf("probe %s: ok\n", argv[2]); return 0; }
        printf("probe %s: %s\n", argv[2], strerror(e));
        return e == EPERM ? 3 : 1;
    }
    if (!strcmp(cmd, "wait") && (argc == 4 || argc == 5))
        return cmd_wait(argv[2], argv[3], argc == 5 ? atoi(argv[4]) : 10000);

#ifdef FB_SIM_ROOM
    if ((!strcmp(cmd, "pull") || !strcmp(cmd, "insert")) && argc == 3) {
        const fuse_def *d = house_find(argv[2]);
        if (!d) { fprintf(stderr, "fbctl: no fuse %s\n", argv[2]); return 2; }
        return cmd_pin(d->sense_pin, !strcmp(cmd, "pull"), cmd);
    }
    if (!strcmp(cmd, "leak") && argc == 3 && (!strcmp(argv[2], "wet") || !strcmp(argv[2], "dry")))
        return cmd_pin(PIN_LEAK_SENSOR, !strcmp(argv[2], "dry"), "leak");
#endif

    usage();
    return 2;
}
