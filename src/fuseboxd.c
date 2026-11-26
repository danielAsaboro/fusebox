/*
 * fuseboxd: the panel. Reads the fuse sockets, starts the program behind
 * every fuse that is screwed in, checks each one's heartbeat on its own
 * thread, kills what crashes or hangs, restarts it with backoff, blows the
 * fuse when it keeps failing, and lights the lamp behind each fuse window.
 *
 * It runs above every fuse's priority, so it can always kill a spinner.
 * It never touches the house itself: the valve and the lamp belong to
 * their drivers, and the drivers only answer to the types secpol allows.
 */
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef FB_SECPOL
#include <secpol/secpol.h>
#endif

#include "fb.h"
#include "house.h"
#include "core/fuse.h"
#include "common/fbproc.h"
#include "hw/gpio.h"
#include "ipc/ipc.h"

extern char **environ;

#define TICK_MS        50
#define PING_EVERY_MS  300
#define PING_WAIT_MS   1000
#define STOP_GRACE_MS  1000
#define EVENTS         64

typedef struct slot {
    const fuse_def *def;
    fuse_sm         sm;
    pid_t           pid;
    bool            exited;
    int             exit_signal, exit_code;
    int64_t         stop_deadline;

    /* heartbeat thread state, under g_mu */
    pid_t           ping_pid;        /* the process the heartbeat is aimed at */
    bool            ping_ok;
    int             ping_errors;
    int64_t         unanswered_since;
} slot;

static slot            g_slots[HOUSE_FUSES];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static char            g_events[EVENTS][160];
static int             g_event_head, g_event_count;
static char            g_bindir[PATH_MAX];
static char            g_logdir[PATH_MAX];
static volatile sig_atomic_t g_quit;

/* ---------------------------------------------------------------- events */

static void event(const char *fuse, const char *what)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char line[160];
    snprintf(line, sizeof line, "%02d:%02d:%02d %s: %s",
             tm.tm_hour, tm.tm_min, tm.tm_sec, fuse, what);
    pthread_mutex_lock(&g_mu);
    snprintf(g_events[g_event_head], sizeof g_events[0], "%s", line);
    g_event_head = (g_event_head + 1) % EVENTS;
    if (g_event_count < EVENTS) g_event_count++;
    pthread_mutex_unlock(&g_mu);
    printf("%s\n", line);
    fflush(stdout);
}

/* ---------------------------------------------------------------- spawning */

#ifndef __QNXNTO__
static void type_file(pid_t pid, char *out, size_t n)
{
    snprintf(out, n, "%s/run/types/%d", fb_root(), (int)pid);
}
#endif

static pid_t spawn_fuse(const fuse_def *d)
{
    char prog[PATH_MAX], logpath[PATH_MAX];
    snprintf(prog, sizeof prog, "%s/%s", g_bindir, d->program);
    snprintf(logpath, sizeof logpath, "%s/%s.log", g_logdir, d->name);

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&fa, 1, logpath, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);

    /* Children start with default signal handling, whatever we changed. */
    sigset_t def;
    sigemptyset(&def);
    sigaddset(&def, SIGTERM);
    sigaddset(&def, SIGINT);
    sigaddset(&def, SIGPIPE);
    posix_spawnattr_setsigdefault(&attr, &def);
    short flags = POSIX_SPAWN_SETSIGDEF;

#ifdef __QNXNTO__
    /* Born at its own priority. Inheriting ours (above every fuse) would be
     * refused by secpol: no fuse type may run at the supervisor's level. */
    struct sched_param sp = { .sched_priority = d->priority };
    posix_spawnattr_setschedpolicy(&attr, SCHED_RR);
    posix_spawnattr_setschedparam(&attr, &sp);
    flags |= POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSCHEDPARAM;
#endif

#ifdef FB_SECPOL
    /* derive_type fusebox_t <name> <name>_t: the child is born in its own
     * type, with no window where it runs as the supervisor. */
    if (secpol_posix_spawnattr_settypeid(NULL, &attr, d->name, 0) != 0)
        event(d->name, "secpol type not set; check derive_type rules");
#endif

    char e_type[64];
    snprintf(e_type, sizeof e_type, "FB_TYPE=%s", d->type);

#ifndef __QNXNTO__
    /* Host: hold the child at a gate until its type file exists. */
    int gate[2];
    if (pipe(gate) != 0) { perror("pipe"); return -1; }
    posix_spawn_file_actions_adddup2(&fa, gate[0], 3);
    posix_spawn_file_actions_addclose(&fa, gate[1]);
    char e_gate[] = "FB_GATE_FD=3";
#endif

    /* Environment: ours, plus the fuse's own type (and the host gate). */
    int n = 0;
    while (environ[n]) n++;
    char **env = calloc((size_t)n + 4, sizeof *env);
    int k = 0;
    for (int i = 0; i < n; i++)
        if (strncmp(environ[i], "FB_TYPE=", 8) && strncmp(environ[i], "FB_GATE_FD=", 11))
            env[k++] = environ[i];
    env[k++] = e_type;
#ifndef __QNXNTO__
    env[k++] = e_gate;
#endif
    env[k] = NULL;

    posix_spawnattr_setflags(&attr, flags);
    char *argv[] = { (char *)d->program, NULL };
    pid_t pid = -1;
    int rc = posix_spawn(&pid, prog, &fa, &attr, argv, env);
    free(env);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);

#ifndef __QNXNTO__
    close(gate[0]);
    if (rc == 0) {
        char path[PATH_MAX];
        type_file(pid, path, sizeof path);
        FILE *f = fopen(path, "w");
        if (f) { fprintf(f, "%s\n", d->type); fclose(f); }
        (void)!write(gate[1], "g", 1);
    }
    close(gate[1]);
#endif

    if (rc != 0) {
        char why[128];
        snprintf(why, sizeof why, "cannot start %s: %s", prog, strerror(rc));
        event(d->name, why);
        return -1;
    }
    return pid;
}

/* ---------------------------------------------------------------- heartbeats */

static void *heartbeat(void *arg)
{
    slot *s = arg;
    fb_conn conn;
    fb_conn_init(&conn, s->def->name);
    pid_t aimed = 0;

    while (!g_quit) {
        fb_sleep_ms(PING_EVERY_MS);
        pthread_mutex_lock(&g_mu);
        pid_t pid = s->pid;
        bool live = pid > 0 && (s->sm.state == FS_STARTING || s->sm.state == FS_OK);
        if (pid != aimed) {
            /* A new process: forget everything about the old one. */
            s->ping_pid = pid;
            s->ping_ok = false;
            s->ping_errors = 0;
            s->unanswered_since = 0;
        }
        if (live && !s->unanswered_since) s->unanswered_since = fb_now_ms();
        pthread_mutex_unlock(&g_mu);
        if (pid != aimed) { fb_conn_close(&conn); aimed = pid; }
        if (!live) continue;

        fb_body req, rep;
        fb_body_init(&req, FB_OP_PING);
        int rc = fb_call(&conn, &req, &rep, PING_WAIT_MS);
        int err = errno;

        pthread_mutex_lock(&g_mu);
        if (s->ping_pid == pid) {
            if (rc == 0 && rep.status == 0) {
                s->ping_ok = true;
                s->ping_errors = 0;
                s->unanswered_since = 0;
            } else if (rc != 0 && err != ETIMEDOUT) {
                /* Refused outright: not listening (yet), or gone. */
                s->ping_errors++;
                s->unanswered_since = 0;
            }
            /* A timeout leaves unanswered_since running: that is a hang. */
        }
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

/* ---------------------------------------------------------------- main loop */

static void reap(void)
{
    for (;;) {
        int st;
        pid_t pid = waitpid(-1, &st, WNOHANG);
        if (pid <= 0) return;
#ifndef __QNXNTO__
        char path[PATH_MAX];
        type_file(pid, path, sizeof path);
        unlink(path);
#endif
        pthread_mutex_lock(&g_mu);
        for (int i = 0; i < HOUSE_FUSES; i++) {
            slot *s = &g_slots[i];
            if (s->pid != pid) continue;
            s->pid = 0;
            s->exited = true;
            s->exit_signal = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
            s->exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 0;
        }
        pthread_mutex_unlock(&g_mu);
    }
}

static void tick(int64_t now)
{
    reap();
    for (int i = 0; i < HOUSE_FUSES; i++) {
        slot *s = &g_slots[i];
        int sense = gpio_read(s->def->sense_pin);
        /* The fuse closes its socket to ground. If the GPIO server itself is
         * down (it is a process too), the reading fails: keep the last known
         * state rather than mistaking a dead driver for six pulled fuses. */
        bool inserted = sense < 0 ? s->sm.inserted : sense == 0;

        pthread_mutex_lock(&g_mu);
        fuse_obs o = {
            .running = s->pid > 0,
            .exited = s->exited,
            .exit_signal = s->exit_signal,
            .exit_code = s->exit_code,
            .ping_ok = s->ping_ok && s->ping_pid == s->pid,
            .ping_errors = s->ping_pid == s->pid ? s->ping_errors : 0,
            .ping_inflight_since = s->ping_pid == s->pid ? s->unanswered_since : 0,
        };
        s->exited = false;
        s->ping_ok = false;
        fuse_action a = fuse_step(&s->sm, &fuse_default_params, now, inserted, &o);
        char ev[sizeof s->sm.event];
        snprintf(ev, sizeof ev, "%s", s->sm.event);
        pid_t pid = s->pid;
        pthread_mutex_unlock(&g_mu);

        if (ev[0]) event(s->def->name, ev);

        switch (a) {
        case FA_SPAWN: {
            pid_t np = spawn_fuse(s->def);
            pthread_mutex_lock(&g_mu);
            s->pid = np > 0 ? np : 0;
            if (np <= 0) s->exited = true; /* counts as a failure next tick */
            pthread_mutex_unlock(&g_mu);
            break;
        }
        case FA_KILL:
            if (pid > 0) kill(pid, SIGKILL);
            break;
        case FA_STOP:
            if (pid > 0) {
                kill(pid, SIGTERM);
                s->stop_deadline = now + STOP_GRACE_MS;
            }
            break;
        case FA_NONE:
            break;
        }

        /* A pulled fuse whose program ignores SIGTERM gets SIGKILL. */
        if (s->sm.state == FS_OUT && pid > 0 && s->stop_deadline && now > s->stop_deadline) {
            kill(pid, SIGKILL);
            s->stop_deadline = 0;
        }

        gpio_write(s->def->led_pin, fuse_led(&s->sm, now));
    }
}

/* ---------------------------------------------------------------- the panel */

static int forward(const char *fuse, uint16_t op, const char *data, fb_body *rep)
{
    const fuse_def *d = house_find(fuse);
    if (!d) { errno = ENOENT; return -1; }
    fb_conn c;
    fb_conn_init(&c, d->name);
    fb_body req;
    fb_body_init(&req, op);
    if (data) fb_body_text(&req, "%s", data);
    int rc = fb_call(&c, &req, rep, 500);
    int e = errno;
    fb_conn_close(&c);
    errno = e;
    return rc;
}

static void panel(const fb_body *req, fb_body *rep, const fb_client *who, void *ctx)
{
    (void)who; (void)ctx;
    switch (req->op) {
    case FB_OP_PING:
        return;

    case FB_OP_PANEL_STATUS: {
        char *p = rep->data, *end = rep->data + sizeof rep->data;
        int64_t now = fb_now_ms();
        p += snprintf(p, (size_t)(end - p), "{\"fuses\":[");
        pthread_mutex_lock(&g_mu);
        for (int i = 0; i < HOUSE_FUSES && p < end; i++) {
            slot *s = &g_slots[i];
            const char *kind = s->def->kind == FUSE_DRIVER ? "driver"
                             : s->def->kind == FUSE_RULE ? "rule" : "integration";
            p += snprintf(p, (size_t)(end - p),
                "%s{\"name\":\"%s\",\"label\":\"%s\",\"kind\":\"%s\",\"type\":\"%s\","
                "\"priority\":%d,\"state\":\"%s\",\"inserted\":%s,\"pid\":%d,"
                "\"restarts\":%d,\"led\":%s}",
                i ? "," : "", s->def->name, s->def->label, kind, s->def->type,
                s->def->priority, fuse_state_name(s->sm.state),
                s->sm.inserted ? "true" : "false", (int)s->pid, s->sm.restarts,
                fuse_led(&s->sm, now) ? "true" : "false");
        }
        pthread_mutex_unlock(&g_mu);
        if (p < end) {
            int wet = gpio_read(PIN_LEAK_SENSOR) == 0;
            int pump = gpio_read(PIN_PUMP_RELAY) == 1;
            int lamp = gpio_read(PIN_LAMP_RELAY) == 1;
            p += snprintf(p, (size_t)(end - p),
                "],\"room\":{\"wet\":%s,\"pump\":%s,\"lamp\":%s}}",
                wet ? "true" : "false", pump ? "true" : "false", lamp ? "true" : "false");
        }
        rep->len = (uint32_t)strnlen(rep->data, sizeof rep->data);
        return;
    }

    case FB_OP_PANEL_EVENTS: {
        char *p = rep->data, *end = rep->data + sizeof rep->data;
        pthread_mutex_lock(&g_mu);
        int start = (g_event_head - g_event_count + EVENTS) % EVENTS;
        for (int i = 0; i < g_event_count && p < end - 1; i++)
            p += snprintf(p, (size_t)(end - p), "%s\n", g_events[(start + i) % EVENTS]);
        pthread_mutex_unlock(&g_mu);
        rep->len = (uint32_t)strnlen(rep->data, sizeof rep->data);
        return;
    }

    case FB_OP_PANEL_FAULT:
    case FB_OP_PANEL_QUERY: {
        char fuse[32] = "", mode[16] = "";
        sscanf(req->data, "%31s %15s", fuse, mode);
        fb_body r;
        bool fault = req->op == FB_OP_PANEL_FAULT;
        if (forward(fuse, fault ? FB_OP_FAULT : FB_OP_STATUS, fault ? mode : NULL, &r) != 0) {
            rep->status = errno;
            fb_body_text(rep, "%s: %s", fuse, strerror(errno));
            return;
        }
        rep->status = r.status;
        fb_body_text(rep, "%s", r.data);
        if (fault && r.status == 0) {
            char what[64];
            snprintf(what, sizeof what, "test fault injected: %s", mode);
            event(fuse, what);
        }
        return;
    }

    default:
        rep->status = ENOSYS;
    }
}

/* ---------------------------------------------------------------- startup */

static void on_signal(int sig) { (void)sig; g_quit = 1; }

static void usage(void)
{
    fprintf(stderr,
        "usage: fuseboxd [--keep-room] [--bin DIR] [--log DIR]\n"
        "  --keep-room  host only: keep $FB_ROOT/sim/pins instead of resetting it\n");
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int keep_room = 0;
    char self[PATH_MAX];
    if (!realpath(argv[0], self)) snprintf(self, sizeof self, "%s", argv[0]);
    snprintf(g_bindir, sizeof g_bindir, "%s", dirname(self));
    g_logdir[0] = '\0';

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--keep-room")) keep_room = 1;
        else if (!strcmp(argv[i], "--bin") && i + 1 < argc) snprintf(g_bindir, sizeof g_bindir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) snprintf(g_logdir, sizeof g_logdir, "%s", argv[++i]);
        else { usage(); return 2; }
    }

#ifdef __QNXNTO__
    if (!g_logdir[0]) snprintf(g_logdir, sizeof g_logdir, "/tmp/fusebox");
    mkdir(g_logdir, 0755);
#ifdef FB_SIM_ROOM
    if (!keep_room && gpio_sim_reset() != 0) { perror("fuseboxd: room"); return 1; }
#endif
    struct sched_param sp = { .sched_priority = SUPERVISOR_PRIORITY };
    int prc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
    if (prc != 0) fprintf(stderr, "fuseboxd: priority %d refused: %s\n", SUPERVISOR_PRIORITY, strerror(prc));
#else
    char dir[PATH_MAX];
    mkdir(fb_root(), 0755);
    snprintf(dir, sizeof dir, "%s/run", fb_root()); mkdir(dir, 0755);
    snprintf(dir, sizeof dir, "%s/run/types", fb_root()); mkdir(dir, 0755);
    if (!g_logdir[0]) snprintf(g_logdir, sizeof g_logdir, "%s/log", fb_root());
    mkdir(g_logdir, 0755);
    if (!keep_room && gpio_sim_reset() != 0) { perror("fuseboxd: room"); return 1; }
    {
        /* The policy stand-in identifies callers by pid; register ourselves. */
        char path[PATH_MAX];
        type_file(getpid(), path, sizeof path);
        FILE *f = fopen(path, "w");
        if (!f) { perror("fuseboxd: type file"); return 1; }
        fprintf(f, "fusebox_t\n");
        fclose(f);
    }
    if (!getenv("FB_POLICY")) {
        /* Default to the policy next to the binaries' source tree. */
        char pol[PATH_MAX];
        snprintf(pol, sizeof pol, "%s/../policy/fusebox.secpol", g_bindir);
        char real[PATH_MAX];
        if (realpath(pol, real)) setenv("FB_POLICY", real, 1);
    }
#endif
    (void)keep_room;

    if (gpio_open() != 0) { perror("fuseboxd: gpio"); return 1; }
    for (int i = 0; i < HOUSE_FUSES; i++) {
        gpio_input(house_fuses[i].sense_pin, 1);
        gpio_output(house_fuses[i].led_pin);
    }

    struct sigaction sa = { .sa_handler = on_signal };
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (fb_serve_thread("panel", panel, NULL) != 0) { perror("fuseboxd: panel"); return 1; }

    for (int i = 0; i < HOUSE_FUSES; i++) {
        g_slots[i].def = &house_fuses[i];
        fuse_init(&g_slots[i].sm);
        pthread_t t;
        pthread_create(&t, NULL, heartbeat, &g_slots[i]);
        pthread_detach(t);
    }
    event("panel", "up");

    while (!g_quit) {
        tick(fb_now_ms());
        fb_sleep_ms(TICK_MS);
    }

    event("panel", "shutting down");
    for (int i = 0; i < HOUSE_FUSES; i++)
        if (g_slots[i].pid > 0) kill(g_slots[i].pid, SIGTERM);
    fb_sleep_ms(300);
    for (int i = 0; i < HOUSE_FUSES; i++)
        if (g_slots[i].pid > 0) kill(g_slots[i].pid, SIGKILL);
    reap();
    return 0;
}
