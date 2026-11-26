/*
 * What every process behind a fuse shares: its priority, the start gate,
 * heartbeat answers, and the fault hooks the demo and tests use.
 */
#ifndef FBPROC_H
#define FBPROC_H

#include <stdbool.h>
#include <stdint.h>
#include "fb.h"
#include "house.h"
#include "../ipc/ipc.h"

/* Call first. Sets the priority from the house table and waits for the
 * supervisor's go-ahead (host build). Returns this process's fuse. */
const fuse_def *fbproc_init(const char *name);

/*
 * Call at the top of every handler. Answers PING and FAULT itself and
 * returns true when it did. A "hang" fault makes this block forever on
 * the next request, exactly like a resource manager stuck in a handler.
 */
bool fbproc_common(const fb_body *req, fb_body *rep);

int64_t fb_now_ms(void);
void    fb_sleep_ms(int ms);

/* Timestamped line to stdout (the supervisor sends it to the fuse's log). */
void fb_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
