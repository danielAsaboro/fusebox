/*
 * The only way fusebox processes talk: a request/reply call to a named
 * server at /dev/house/<name>.
 *
 *   QNX  (ipc_qnx.c):  each server is a resource manager; a call is
 *        MsgSend() of an _IO_MSG on an open() file descriptor, bounded by
 *        TimerTimeout(). secpol decides who may open what.
 *   host (ipc_host.c): each server is a Unix socket under $FB_ROOT; a call
 *        is a framed write and read with poll() timeouts. The policy file
 *        is enforced by the server on connect, standing in for secpol.
 *
 * Servers handle one request at a time, like a single-threaded resource
 * manager: a handler that hangs leaves every caller waiting. That is the
 * failure the supervisor exists to catch, so the stand-in keeps it.
 */
#ifndef FB_IPC_H
#define FB_IPC_H

#include "fb.h"

typedef struct fb_client {
    int  pid;
    char type[32]; /* secpol type of the caller; host build only */
} fb_client;

/* Fill rep (already initialised to rep->op = req->op). Return value unused. */
typedef void (*fb_handler)(const fb_body *req, fb_body *rep,
                           const fb_client *who, void *ctx);

/* Register /dev/house/<name> and serve forever on the calling thread. */
int fb_serve(const char *name, fb_handler h, void *ctx);

/* Same, on a new thread. Returns once the path is registered. */
int fb_serve_thread(const char *name, fb_handler h, void *ctx);

typedef struct fb_conn {
    char name[32];
    int  fd;
} fb_conn;

void fb_conn_init(fb_conn *c, const char *name);
void fb_conn_close(fb_conn *c);

/*
 * Send req, wait up to timeout_ms for the reply. Returns 0, or -1 with
 * errno: EPERM (policy refused), ENOENT (no such server), ETIMEDOUT, or
 * another transport error. A failed call drops the connection; the next
 * call reconnects, which is how clients ride over a restarted server.
 */
int fb_call(fb_conn *c, const fb_body *req, fb_body *rep, int timeout_ms);

/* Root of the namespace: "/" on QNX, $FB_ROOT (default /tmp/fusebox) on host. */
const char *fb_root(void);

/* Path of the security policy text, for the host stand-in. */
const char *fb_policy_path(void);

#endif
