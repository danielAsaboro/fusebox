/*
 * QNX 8.0 transport: every fusebox server is a resource manager at
 * /dev/house/<name>; a call is MsgSend() of an _IO_MSG on the descriptor
 * open() returned, bounded by TimerTimeout().
 *
 * Security: built with FB_SECPOL, servers register through
 * secpol_resmgr_attach(), so the policy decides who may own each path and
 * who may open it. No check runs here; the kernel refuses the open().
 *
 * Note on timeouts: resmgr channels are created with _NTO_CHF_UNBLOCK, so
 * a client whose TimerTimeout fires while REPLY-blocked is only released
 * once the server handles the unblock pulse. A hung server never does.
 * fuseboxd therefore never relies on the timeout alone: each fuse has its
 * own heartbeat thread, and the main loop kills a server whose heartbeat
 * has been outstanding too long, which releases every caller with an error.
 */
#include <errno.h>
#include <stdbool.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#ifdef FB_SECPOL
#include <secpol/secpol.h>
#endif

#include "ipc.h"

#define FB_IOMGR (_IOMGR_PRIVATE_BASE + 0x46)

typedef struct fb_qmsg {
    struct _io_msg hdr;
    fb_body        body;
} fb_qmsg;

const char *fb_root(void) { return ""; }

typedef struct qserver {
    char                   path[64];
    fb_handler             handler;
    void                  *ctx;
    dispatch_t            *dpp;
    resmgr_connect_funcs_t cfuncs;
    resmgr_io_funcs_t      iofuncs;
    iofunc_attr_t          attr;
    fb_body                rep;
    fb_qmsg                in;
} qserver;

/* resmgr handlers get no user pointer; one server per process is all we use. */
static qserver *g_server;

static int io_msg(resmgr_context_t *ctp, io_msg_t *msg, RESMGR_OCB_T *ocb)
{
    (void)ocb;
    qserver *s = g_server;
    if (msg->i.mgrid != FB_IOMGR) return ENOSYS;

    memset(&s->in, 0, sizeof s->in);
    if (MsgRead(ctp->rcvid, &s->in, sizeof s->in, 0) < (ssize_t)sizeof s->in.hdr)
        return EBADMSG;
    if (s->in.body.magic != FB_MAGIC) return EBADMSG;
    s->in.body.data[FB_DATA_MAX - 1] = '\0';

    fb_client who = { .pid = ctp->info.pid };
    fb_body_init(&s->rep, s->in.body.op);
    s->handler(&s->in.body, &s->rep, &who, s->ctx); /* one at a time, by design */
    s->rep.data[FB_DATA_MAX - 1] = '\0';

    MsgReply(ctp->rcvid, EOK, &s->rep, sizeof s->rep);
    return _RESMGR_NOREPLY;
}

static int server_open(qserver *s, const char *name)
{
    snprintf(s->path, sizeof s->path, "/dev/house/%s", name);
    /* Every fuse serves at its own configured priority, whoever calls.
     * Without _NTO_CHF_FIXED_PRIORITY the kernel would lift a fuse's server
     * thread to the caller's priority (the supervisor's, above every fuse),
     * and secpol rightly refuses that: no fuse type may run that high. */
    int chid = ChannelCreate(_NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK | _NTO_CHF_FIXED_PRIORITY);
    if (chid == -1) return -1;
    s->dpp = dispatch_create_channel(chid, 0);
    if (!s->dpp) return -1;

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = sizeof(fb_qmsg);

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &s->cfuncs, _RESMGR_IO_NFUNCS, &s->iofuncs);
    s->iofuncs.msg = io_msg;
    iofunc_attr_init(&s->attr, S_IFNAM | 0666, NULL, NULL);

    g_server = s;
    int id;
#ifdef FB_SECPOL
    bool perms_set = false; /* true when the policy set the path's owner and mode */
    id = secpol_resmgr_attach(NULL, s->dpp, &rattr, s->path, _FTYPE_ANY, 0,
                              &s->cfuncs, &s->iofuncs, &s->attr, &perms_set);
#else
    id = resmgr_attach(s->dpp, &rattr, s->path, _FTYPE_ANY, 0,
                       &s->cfuncs, &s->iofuncs, &s->attr);
#endif
    return id == -1 ? -1 : 0;
}

static void server_loop(qserver *s)
{
    dispatch_context_t *ctp = dispatch_context_alloc(s->dpp);
    if (!ctp) return;
    for (;;) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (!got) { if (errno == EINTR) continue; break; }
        ctp = got;
        dispatch_handler(ctp);
    }
}

int fb_serve(const char *name, fb_handler h, void *ctx)
{
    qserver *s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->handler = h; s->ctx = ctx;
    if (server_open(s, name) != 0) return -1;
    server_loop(s);
    return -1;
}

static void *serve_thread(void *arg)
{
    server_loop(arg);
    return NULL;
}

int fb_serve_thread(const char *name, fb_handler h, void *ctx)
{
    qserver *s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->handler = h; s->ctx = ctx;
    if (server_open(s, name) != 0) return -1; /* registered before we return */
    pthread_t t;
    if (pthread_create(&t, NULL, serve_thread, s) != 0) return -1;
    pthread_detach(t);
    return 0;
}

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

int fb_call(fb_conn *c, const fb_body *req, fb_body *rep, int timeout_ms)
{
    if (c->fd < 0) {
        char path[64];
        snprintf(path, sizeof path, "/dev/house/%s", c->name);
        c->fd = open(path, O_RDWR); /* secpol refuses this with EPERM */
        if (c->fd < 0) return -1;
    }

    fb_qmsg m;
    memset(&m.hdr, 0, sizeof m.hdr);
    m.hdr.type = _IO_MSG;
    m.hdr.combine_len = sizeof m.hdr;
    m.hdr.mgrid = FB_IOMGR;
    m.body = *req;

    uint64_t ns = (uint64_t)timeout_ms * 1000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    if (MsgSend(c->fd, &m, sizeof m, rep, sizeof *rep) == -1) {
        int e = errno;
        fb_conn_close(c); /* the server may have restarted; reopen next time */
        errno = e;
        return -1;
    }
    rep->data[FB_DATA_MAX - 1] = '\0';
    if (rep->magic != FB_MAGIC) { errno = EPROTO; return -1; }
    return 0;
}
