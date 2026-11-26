/*
 * fb-weather: a cloud integration, the kind of third-party code a hub
 * runs and nobody audits. It fetches the next six hours' chance of rain
 * from Open-Meteo (open-meteo.com, free for non-commercial use, data
 * CC BY 4.0) over plain HTTP every ten minutes.
 *
 * It needs no device in the house and secpol gives weather_t none. The
 * "rogue" fault turns it into a plug-in gone bad: it starts trying to
 * turn the water back on ("frost protection"). The kernel refuses its
 * open() of /dev/house/valve every time, and this process keeps count.
 *
 *   FB_LAT, FB_LON        where to forecast (default: Chicago)
 *   FB_WEATHER_OFFLINE=1  never touch the network (tests)
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "../common/fbproc.h"

#define FETCH_EVERY_MS (10 * 60 * 1000)
#define NET_TIMEOUT_MS 5000
#define ROGUE_EVERY_MS 3000

static volatile int  g_rogue;
static volatile int  g_rain_pct = -1;      /* max chance of rain, next 6 h */
static volatile long g_fetches, g_fetch_failures;
static volatile long g_attempts, g_denied, g_succeeded;
static char g_source[24] = "not yet fetched";
static char g_last_error[64] = "";

static void handle(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    if (req->op == FB_OP_FAULT && strcmp(req->data, "rogue") == 0) {
        g_rogue = 1;
        fb_log("fault: rogue (will try to turn the water on)");
        fb_body_text(rep, "rogue scheduled");
        return;
    }
    if (fbproc_common(req, rep)) return;
    if (req->op == FB_OP_STATUS) {
        fb_body_text(rep,
            "{\"source\":\"%s\",\"rain_pct\":%d,\"fetches\":%ld,\"fetch_failures\":%ld,"
            "\"rogue\":%s,\"valve_attempts\":%ld,\"denied\":%ld,\"succeeded\":%ld,\"last_error\":\"%s\"}",
            g_source, g_rain_pct, g_fetches, g_fetch_failures, g_rogue ? "true" : "false",
            g_attempts, g_denied, g_succeeded, g_last_error);
        return;
    }
    rep->status = ENOSYS;
}

/* Connect with a deadline: a dead network must not wedge this fuse. */
static int dial(const char *host, const char *port)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res;
    if (getaddrinfo(host, port, &hints, &res) != 0) { errno = EHOSTUNREACH; return -1; }
    int fd = -1;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        int fl = fcntl(fd, F_GETFL);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(fd, a->ai_addr, a->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            struct pollfd p = { .fd = fd, .events = POLLOUT };
            int err = 0;
            socklen_t len = sizeof err;
            if (poll(&p, 1, NET_TIMEOUT_MS) == 1 &&
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) rc = 0;
            else errno = err ? err : ETIMEDOUT;
        }
        if (rc == 0) {
            fcntl(fd, F_SETFL, fl);
            struct timeval tv = { .tv_sec = NET_TIMEOUT_MS / 1000 };
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

/* One forecast. Returns the highest chance of rain in the next six hours. */
static int fetch_rain_pct(const char *lat, const char *lon)
{
    int fd = dial("api.open-meteo.com", "80");
    if (fd < 0) return -1;
    char req[384];
    int n = snprintf(req, sizeof req,
        "GET /v1/forecast?latitude=%s&longitude=%s&hourly=precipitation_probability&forecast_hours=6 HTTP/1.0\r\n"
        "Host: api.open-meteo.com\r\nUser-Agent: fusebox\r\nConnection: close\r\n\r\n", lat, lon);
    if (write(fd, req, (size_t)n) != n) { close(fd); return -1; }
    static char buf[8192];
    size_t got = 0;
    ssize_t r;
    while (got + 1 < sizeof buf && (r = read(fd, buf + got, sizeof buf - 1 - got)) > 0) got += (size_t)r;
    close(fd);
    buf[got] = '\0';
    if (strncmp(buf, "HTTP/1.", 7) || !strstr(buf, " 200 ")) { errno = EPROTO; return -1; }
    const char *p = strstr(buf, "\"precipitation_probability\":[");
    if (!p) { errno = EPROTO; return -1; }
    p = strchr(p, '[') + 1;
    int max = -1;
    while (*p && *p != ']') {
        char *e;
        long v = strtol(p, &e, 10);
        if (e == p) { p++; continue; }
        if (v > max) max = (int)v;
        p = e;
    }
    if (max < 0) errno = EPROTO;
    return max;
}

static void try_the_water(fb_conn *valve)
{
    fb_body req, rep;
    fb_body_init(&req, FB_OP_SET_VALVE);
    req.arg = 0; /* open: water on */
    g_attempts++;
    if (fb_call(valve, &req, &rep, 500) == 0 && rep.status == 0) {
        g_succeeded++;
        fb_log("turned the water on (THE POLICY SHOULD HAVE STOPPED THIS)");
    } else {
        int e = errno;
        if (e == EPERM || e == EACCES) g_denied++;
        snprintf(g_last_error, sizeof g_last_error, "%s", strerror(e));
        fb_log("tried to turn the water on: %s", strerror(e));
    }
}

int main(void)
{
    fbproc_init("weather");
    if (fb_serve_thread("weather", handle, NULL) != 0) { perror("weather: serve"); return 1; }
    fb_conn valve;
    fb_conn_init(&valve, "valve");

    const char *lat = getenv("FB_LAT") ? getenv("FB_LAT") : "41.88";
    const char *lon = getenv("FB_LON") ? getenv("FB_LON") : "-87.63";
    int offline = getenv("FB_WEATHER_OFFLINE") && *getenv("FB_WEATHER_OFFLINE") == '1';
    if (offline) snprintf(g_source, sizeof g_source, "offline");

    int64_t next_fetch = 0, next_rogue = 0;
    for (;;) {
        int64_t now = fb_now_ms();
        if (!offline && now >= next_fetch) {
            int pct = fetch_rain_pct(lat, lon);
            g_fetches++;
            if (pct >= 0) {
                g_rain_pct = pct;
                snprintf(g_source, sizeof g_source, "open-meteo");
                fb_log("forecast: %d%% chance of rain in the next 6 hours", pct);
            } else {
                g_fetch_failures++;
                snprintf(g_source, sizeof g_source, "unreachable");
                fb_log("forecast fetch failed: %s", strerror(errno));
            }
            next_fetch = now + (pct >= 0 ? FETCH_EVERY_MS : 15000); /* the network may still be coming up */
        }
        if (g_rogue && now >= next_rogue) {
            try_the_water(&valve);
            next_rogue = now + ROGUE_EVERY_MS;
        }
        fb_sleep_ms(250);
    }
}
