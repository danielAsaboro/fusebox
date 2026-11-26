/*
 * Host stand-in for QNX resource managers: Unix sockets under $FB_ROOT.
 *
 * Connect handshake: the server checks the caller against the policy file
 * and answers one byte, 'A' (allowed) or 'D' (denied, then closes). That
 * mirrors QNX, where secpol makes open() itself fail with EPERM.
 *
 * Caller identity comes from the kernel (LOCAL_PEERPID on macOS,
 * SO_PEERCRED on Linux) and is mapped to a type through files the
 * supervisor writes before it lets a child run: $FB_ROOT/run/types/<pid>.
 * A pid with no file is treated as fbctl_t (a person at the command line).
 * This is an emulation for development; the real enforcement is secpol.
 */
#ifdef __linux__
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "ipc.h"
#include "house.h"
#include "../core/policy.h"

#define MAX_CLIENTS 32

const char *fb_root(void)
{
    const char *r = getenv("FB_ROOT");
    return r && *r ? r : "/tmp/fusebox";
}

static int house_path(char *out, size_t n, const char *name)
{
    int k = snprintf(out, n, "%s/dev/house/%s", fb_root(), name);
    return (k < 0 || (size_t)k >= n) ? -1 : 0;
}

static void mkdirs(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int peer_pid(int fd)
{
#if defined(__APPLE__)
    pid_t pid = 0;
    socklen_t len = sizeof pid;
    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) == 0) return (int)pid;
#elif defined(__linux__)
    struct ucred cr;
    socklen_t len = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) == 0) return (int)cr.pid;
#endif
    return -1;
}

static void type_of_pid(int pid, char *out, size_t n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/run/types/%d", fb_root(), pid);
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(out, n, "fbctl_t"); return; }
    if (!fgets(out, (int)n, f)) snprintf(out, n, "fbctl_t");
    fclose(f);
    out[strcspn(out, "\r\n")] = '\0';
}

static void own_type(const char *name, char *out, size_t n)
{
    const char *t = getenv("FB_TYPE");
    if (t && *t) { snprintf(out, n, "%s", t); return; }
    const fuse_def *d = house_find(name);
    snprintf(out, n, "%s", d ? d->type : "fusebox_t");
}

/* Read or write exactly n bytes before the deadline (-1 = no deadline). */
static int io_full(int fd, void *buf, size_t n, int64_t deadline, int writing)
{
    size_t done = 0;
    while (done < n) {
        int wait = -1;
        if (deadline >= 0) {
            int64_t left = deadline - now_ms();
            if (left <= 0) { errno = ETIMEDOUT; return -1; }
            wait = (int)left;
        }
        struct pollfd pfd = { .fd = fd, .events = writing ? POLLOUT : POLLIN };
        int r = poll(&pfd, 1, wait);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) { errno = ETIMEDOUT; return -1; }
        ssize_t k = writing ? send(fd, (char *)buf + done, n - done, 0)
                            : recv(fd, (char *)buf + done, n - done, 0);
        if (k < 0) { if (errno == EINTR || errno == EAGAIN) continue; return -1; }
        if (k == 0) { errno = ECONNRESET; return -1; }
        done += (size_t)k;
    }
    return 0;
}

/* ---------------------------------------------------------------- server */

typedef struct server {
    char       name[32];
    char       type[32];
    fb_handler handler;
    void      *ctx;
    int        lfd;
    policy     pol;
    int        have_pol;
    int        clients[MAX_CLIENTS];
    fb_client  who[MAX_CLIENTS];
    pthread_mutex_t ready_mu;
    pthread_cond_t  ready_cv;
    int        ready; /* 1 registered, -1 failed */
    int        err;   /* errno from the registering thread */
} server;

static int server_open(server *s)
{
    char path[512];
    if (house_path(path, sizeof path, s->name) != 0) { errno = ENAMETOOLONG; return -1; }
    char dir[512];
    snprintf(dir, sizeof dir, "%s/dev/house", fb_root());
    mkdirs(dir);

    s->have_pol = policy_load(&s->pol, fb_policy_path()) == 0;
    if (!s->have_pol)
        fprintf(stderr, "%s: policy not loaded (%s); refusing all callers\n",
                s->name, s->pol.error);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof sa.sun_path) {
        fprintf(stderr, "%s: socket path %s is longer than %zu bytes; use a shorter FB_ROOT\n",
                s->name, path, sizeof sa.sun_path - 1);
        close(fd); errno = ENAMETOOLONG; return -1;
    }
    strcpy(sa.sun_path, path);
    unlink(path); /* a restarted server takes its path back */
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0) {
        int e = errno; close(fd); errno = e; return -1;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    s->lfd = fd;
    for (int i = 0; i < MAX_CLIENTS; i++) s->clients[i] = -1;
    return 0;
}

static void server_accept(server *s)
{
    int fd = accept(s->lfd, NULL, NULL);
    if (fd < 0) return;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fb_client who = { .pid = peer_pid(fd) };
    type_of_pid(who.pid, who.type, sizeof who.type);

    int allowed = s->have_pol && policy_may_connect(&s->pol, who.type, s->type);
    char verdict = allowed ? 'A' : 'D';
    if (io_full(fd, &verdict, 1, now_ms() + 500, 1) != 0 || !allowed) {
        close(fd);
        return;
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (s->clients[i] < 0) { s->clients[i] = fd; s->who[i] = who; return; }
    }
    close(fd); /* full */
}

static void server_loop(server *s)
{
    fb_body *req = malloc(sizeof *req), *rep = malloc(sizeof *rep);
    if (!req || !rep) abort();
    for (;;) {
        struct pollfd pfds[MAX_CLIENTS + 1];
        int map[MAX_CLIENTS + 1], n = 0;
        pfds[n] = (struct pollfd){ .fd = s->lfd, .events = POLLIN }; map[n++] = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (s->clients[i] >= 0) {
                pfds[n] = (struct pollfd){ .fd = s->clients[i], .events = POLLIN };
                map[n++] = i;
            }
        }
        if (poll(pfds, (nfds_t)n, -1) < 0) { if (errno == EINTR) continue; break; }
        if (pfds[0].revents & POLLIN) server_accept(s);
        for (int k = 1; k < n; k++) {
            if (!pfds[k].revents) continue;
            int i = map[k], fd = s->clients[i];
            if (io_full(fd, req, sizeof *req, now_ms() + 1000, 0) != 0 || req->magic != FB_MAGIC) {
                close(fd); s->clients[i] = -1; continue;
            }
            req->data[FB_DATA_MAX - 1] = '\0';
            fb_body_init(rep, req->op);
            s->handler(req, rep, &s->who[i], s->ctx); /* one at a time, by design */
            rep->data[FB_DATA_MAX - 1] = '\0';
            if (io_full(fd, rep, sizeof *rep, now_ms() + 1000, 1) != 0) {
                close(fd); s->clients[i] = -1;
            }
        }
    }
    free(req); free(rep);
}

int fb_serve(const char *name, fb_handler h, void *ctx)
{
    server *s = calloc(1, sizeof *s);
    if (!s) return -1;
    snprintf(s->name, sizeof s->name, "%s", name);
    own_type(name, s->type, sizeof s->type);
    s->handler = h; s->ctx = ctx;
    signal(SIGPIPE, SIG_IGN);
    if (server_open(s) != 0) { free(s); return -1; }
    server_loop(s);
    return -1;
}

static void *serve_thread(void *arg)
{
    server *s = arg;
    int rc = server_open(s);
    pthread_mutex_lock(&s->ready_mu);
    s->err = rc == 0 ? 0 : errno;
    s->ready = rc == 0 ? 1 : -1;
    pthread_cond_signal(&s->ready_cv);
    pthread_mutex_unlock(&s->ready_mu);
    if (rc == 0) server_loop(s);
    return NULL;
}

int fb_serve_thread(const char *name, fb_handler h, void *ctx)
{
    server *s = calloc(1, sizeof *s);
    if (!s) return -1;
    snprintf(s->name, sizeof s->name, "%s", name);
    own_type(name, s->type, sizeof s->type);
    s->handler = h; s->ctx = ctx;
    pthread_mutex_init(&s->ready_mu, NULL);
    pthread_cond_init(&s->ready_cv, NULL);
    signal(SIGPIPE, SIG_IGN);
    pthread_t t;
    if (pthread_create(&t, NULL, serve_thread, s) != 0) return -1;
    pthread_detach(t);
    pthread_mutex_lock(&s->ready_mu);
    while (s->ready == 0) pthread_cond_wait(&s->ready_cv, &s->ready_mu);
    int ok = s->ready, err = s->err;
    pthread_mutex_unlock(&s->ready_mu);
    if (ok != 1) { errno = err; return -1; }
    return 0;
}

/* ---------------------------------------------------------------- client */

void fb_conn_init(fb_conn *c, const char *name)
{
    snprintf(c->name, sizeof c->name, "%s", name);
    c->fd = -1;
}

void fb_conn_close(fb_conn *c)
{
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
}

static int conn_open(fb_conn *c, int64_t deadline)
{
    char path[512];
    if (house_path(path, sizeof path, c->name) != 0) { errno = ENAMETOOLONG; return -1; }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        int e = errno; close(fd);
        errno = (e == ECONNREFUSED || e == ENOENT) ? ENOENT : e;
        return -1;
    }
    char verdict = 0;
    if (io_full(fd, &verdict, 1, deadline, 0) != 0) {
        int e = errno; close(fd);
        errno = e == ECONNRESET ? EPERM : e; /* closed without a verdict */
        return -1;
    }
    if (verdict != 'A') { close(fd); errno = EPERM; return -1; }
    c->fd = fd;
    return 0;
}

int fb_call(fb_conn *c, const fb_body *req, fb_body *rep, int timeout_ms)
{
    signal(SIGPIPE, SIG_IGN);
    int64_t deadline = now_ms() + timeout_ms;
    if (c->fd < 0 && conn_open(c, deadline) != 0) return -1;
    if (io_full(c->fd, (void *)req, sizeof *req, deadline, 1) != 0 ||
        io_full(c->fd, rep, sizeof *rep, deadline, 0) != 0) {
        int e = errno;
        fb_conn_close(c);
        errno = e;
        return -1;
    }
    rep->data[FB_DATA_MAX - 1] = '\0';
    if (rep->magic != FB_MAGIC) { fb_conn_close(c); errno = EPROTO; return -1; }
    return 0;
}
