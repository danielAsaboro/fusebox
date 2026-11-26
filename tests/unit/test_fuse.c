/* Unit tests for the fuse state machine: every rule about restarting,
 * hanging, blowing and reseating, with a fake clock and fake processes. */
#include <stdio.h>
#include <string.h>
#include "core/fuse.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static const fuse_params *P = &fuse_default_params;

/* A fake process behind the fuse. */
typedef struct { fuse_sm sm; fuse_obs o; int64_t t; } rig;

static fuse_action step(rig *r, bool inserted)
{
    fuse_action a = fuse_step(&r->sm, P, r->t, inserted, &r->o);
    r->o.exited = false;
    r->o.ping_ok = false;
    if (a == FA_SPAWN) { r->o.running = true; r->o.ping_errors = 0; r->o.ping_inflight_since = 0; }
    if (a == FA_KILL || a == FA_STOP) r->o.running = false;
    r->t += 50;
    return a;
}

/* Insert the fuse and bring the process up to OK. */
static void bring_up(rig *r)
{
    fuse_init(&r->sm);
    memset(&r->o, 0, sizeof r->o);
    r->t = 1000;
    CHECK(step(r, true) == FA_NONE);           /* debounce 1 */
    CHECK(step(r, true) == FA_NONE);           /* debounce 2 */
    CHECK(step(r, true) == FA_SPAWN);          /* debounced: in, start now */
    CHECK(r->sm.state == FS_STARTING);
    r->o.ping_ok = true;
    CHECK(step(r, true) == FA_NONE);
    CHECK(r->sm.state == FS_OK);
    CHECK(strcmp(r->sm.event, "running") == 0);
}

static void test_start_and_crash_restart(void)
{
    rig r; bring_up(&r);
    r.o.running = false; r.o.exited = true; r.o.exit_signal = 6;
    CHECK(step(&r, true) == FA_NONE);
    CHECK(r.sm.state == FS_RESTARTING);
    CHECK(strstr(r.sm.event, "signal 6") != NULL);
    CHECK(r.sm.restarts == 1);
    /* backoff 250 ms: not before */
    CHECK(step(&r, true) == FA_NONE);
    CHECK(step(&r, true) == FA_NONE);
    CHECK(step(&r, true) == FA_NONE);
    CHECK(step(&r, true) == FA_NONE);
    CHECK(step(&r, true) == FA_SPAWN);
    CHECK(r.sm.state == FS_STARTING);
}

static void test_hang_is_killed(void)
{
    rig r; bring_up(&r);
    r.o.ping_inflight_since = r.t;            /* heartbeat sent, no answer */
    for (int i = 0; i <= 30; i++) {           /* up to and including 1500 ms */
        CHECK(step(&r, true) == FA_NONE);
        CHECK(r.sm.state == FS_OK);
    }
    CHECK(step(&r, true) == FA_KILL);
    CHECK(r.sm.state == FS_RESTARTING);
    CHECK(strstr(r.sm.event, "hung") != NULL);
}

static void test_refusals_only_count_once_running(void)
{
    rig r; bring_up(&r);
    fuse_init(&r.sm); memset(&r.o, 0, sizeof r.o); r.t = 0;
    step(&r, true); step(&r, true);
    CHECK(step(&r, true) == FA_SPAWN);
    r.o.ping_errors = 5;                       /* not listening yet */
    CHECK(step(&r, true) == FA_NONE);
    CHECK(r.sm.state == FS_STARTING);
    r.o.ping_errors = 0; r.o.ping_ok = true;
    step(&r, true);
    CHECK(r.sm.state == FS_OK);
    r.o.ping_errors = 3;
    CHECK(step(&r, true) == FA_KILL);
    CHECK(strstr(r.sm.event, "refusing") != NULL);
}

static void test_start_grace(void)
{
    rig r; fuse_init(&r.sm); memset(&r.o, 0, sizeof r.o); r.t = 0;
    step(&r, true); step(&r, true);
    CHECK(step(&r, true) == FA_SPAWN);
    int killed = 0;
    for (int i = 0; i < 100 && !killed; i++) killed = step(&r, true) == FA_KILL;
    CHECK(killed);
    CHECK(strstr(r.sm.event, "never answered") != NULL);
}

static void test_blows_then_reseat_resets(void)
{
    rig r; bring_up(&r);
    for (int n = 1; n <= 5; n++) {
        r.o.running = false; r.o.exited = true; r.o.exit_signal = 11;
        step(&r, true);
        if (n < 5) {
            CHECK(r.sm.state == FS_RESTARTING);
            int spawned = 0;
            for (int i = 0; i < 200 && !spawned; i++) spawned = step(&r, true) == FA_SPAWN;
            CHECK(spawned);
            r.o.ping_ok = true; step(&r, true);
            CHECK(r.sm.state == FS_OK);
        }
    }
    CHECK(r.sm.state == FS_BLOWN);
    CHECK(strstr(r.sm.event, "blown") != NULL);
    for (int i = 0; i < 200; i++) CHECK(step(&r, true) != FA_SPAWN); /* stays dark */

    /* Unscrew, then screw back in: a fresh start. */
    step(&r, false); step(&r, false); step(&r, false);
    CHECK(r.sm.state == FS_OUT);
    CHECK(r.sm.failures == 0);
    step(&r, true); step(&r, true);
    CHECK(step(&r, true) == FA_SPAWN);
}

static void test_failures_outside_window_dont_blow(void)
{
    rig r; bring_up(&r);
    for (int n = 0; n < 8; n++) {
        r.o.running = false; r.o.exited = true;
        step(&r, true);
        CHECK(r.sm.state == FS_RESTARTING);
        r.t += P->blow_window_ms + 1;          /* each failure in a new window */
        CHECK(step(&r, true) == FA_SPAWN);
        r.o.ping_ok = true; step(&r, true);
    }
    CHECK(r.sm.state == FS_OK);
}

static void test_pull_stops_running_process(void)
{
    rig r; bring_up(&r);
    CHECK(step(&r, false) == FA_NONE);
    CHECK(step(&r, false) == FA_NONE);
    CHECK(step(&r, false) == FA_STOP);
    CHECK(r.sm.state == FS_OUT);
    CHECK(strcmp(r.sm.event, "fuse pulled") == 0);
    CHECK(step(&r, false) == FA_NONE);
}

static void test_flapping_contact_is_ignored(void)
{
    rig r; bring_up(&r);
    for (int i = 0; i < 40; i++) {
        CHECK(step(&r, i % 2 == 0) == FA_NONE);
        CHECK(r.sm.state == FS_OK);
    }
}

static void test_backoff_doubles_and_caps(void)
{
    CHECK(fuse_backoff_ms(P, 1) == 250);
    CHECK(fuse_backoff_ms(P, 2) == 500);
    CHECK(fuse_backoff_ms(P, 3) == 1000);
    CHECK(fuse_backoff_ms(P, 5) == 4000);
    CHECK(fuse_backoff_ms(P, 50) == 4000);
}

static void test_led_patterns(void)
{
    fuse_sm sm; fuse_init(&sm);
    CHECK(!fuse_led(&sm, 0) && !fuse_led(&sm, 500));
    sm.state = FS_OK;
    CHECK(fuse_led(&sm, 0) && fuse_led(&sm, 777));
    sm.state = FS_RESTARTING;
    CHECK(fuse_led(&sm, 0) != fuse_led(&sm, 120));
    sm.state = FS_BLOWN;
    CHECK(fuse_led(&sm, 1000) && !fuse_led(&sm, 1500));
}

int main(void)
{
    test_start_and_crash_restart();
    test_hang_is_killed();
    test_refusals_only_count_once_running();
    test_start_grace();
    test_blows_then_reseat_resets();
    test_failures_outside_window_dont_blow();
    test_pull_stops_running_process();
    test_flapping_contact_is_ignored();
    test_backoff_doubles_and_caps();
    test_led_patterns();
    printf("test_fuse: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
