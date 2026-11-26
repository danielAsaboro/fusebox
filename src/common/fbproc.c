#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "fbproc.h"

static const fuse_def *g_self;
static pthread_mutex_t g_gate = PTHREAD_MUTEX_INITIALIZER; /* held forever once hung */

int64_t fb_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void fb_sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

void fb_log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    printf("%02d:%02d:%02d %s: %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec,
           g_self ? g_self->name : "?", line);
    fflush(stdout);
}

static void set_priority(int prio)
{
#ifdef __QNXNTO__
    /* Real-time round-robin at the fuse's priority. Threads created later
     * inherit it, so the server thread runs at the same urgency. */
    struct sched_param sp = { .sched_priority = prio };
    int rc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
    if (rc != 0) fb_log("priority %d refused: %s", prio, strerror(rc));
#else
    /* Host: only a hint. Urgent fuses keep nice 0, the rest step aside. */
    if (prio < 30) setpriority(PRIO_PROCESS, 0, 10);
#endif
}

const fuse_def *fbproc_init(const char *name)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    g_self = house_find(name);
    if (!g_self) { fprintf(stderr, "unknown fuse %s\n", name); exit(2); }
    set_priority(g_self->priority);

#ifndef __QNXNTO__
    /* Host: wait until the supervisor has recorded our type, so the policy
     * stand-in knows who we are from our very first call. */
    const char *gate = getenv("FB_GATE_FD");
    if (gate) {
        int fd = atoi(gate);
        char b;
        while (read(fd, &b, 1) < 0 && errno == EINTR) {}
        close(fd);
        unsetenv("FB_GATE_FD");
    }
#endif
    return g_self;
}

/* ---------------------------------------------------------------- faults */

static void *spin(void *arg)
{
    (void)arg;
    volatile uint64_t x = 0;
    for (;;) x++;
    return NULL;
}

static void *fault_thread(void *arg)
{
    char mode[16];
    snprintf(mode, sizeof mode, "%s", (const char *)arg);
    free(arg);
    fb_sleep_ms(50); /* let the reply that accepted the fault go out first */

    if (strcmp(mode, "crash") == 0) {
        fb_log("fault: crashing");
        abort();
    }
    fb_log("fault: %s", mode);
    pthread_mutex_lock(&g_gate);  /* every later request now waits forever */
    if (strcmp(mode, "spin") == 0) {
        /* Burn every core at this fuse's priority. Under QNX's priority
         * scheduler, the valve and the leak rule still run above it. */
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        if (n < 1 || n > 16) n = 4;
        for (long i = 1; i < n; i++) {
            pthread_t t;
            pthread_create(&t, NULL, spin, NULL);
        }
        spin(NULL);
    }
    for (;;) pause();
    return NULL;
}

bool fbproc_common(const fb_body *req, fb_body *rep)
{
    pthread_mutex_lock(&g_gate);
    pthread_mutex_unlock(&g_gate);

    if (req->op == FB_OP_PING) {
        rep->status = 0;
        return true;
    }
    if (req->op == FB_OP_FAULT) {
        const char *m = req->data;
        if (strcmp(m, "crash") && strcmp(m, "hang") && strcmp(m, "spin")) {
            rep->status = EINVAL;
            fb_body_text(rep, "fault must be crash, hang or spin");
            return true;
        }
        char *copy = strdup(m);
        pthread_t t;
        if (!copy || pthread_create(&t, NULL, fault_thread, copy) != 0) {
            free(copy);
            rep->status = EAGAIN;
            return true;
        }
        pthread_detach(t);
        fb_body_text(rep, "%s scheduled", m);
        return true;
    }
    return false;
}
