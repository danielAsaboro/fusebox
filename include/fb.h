/*
 * Fusebox: shared protocol between the supervisor, drivers, integrations
 * and fbctl. Every process in the house talks with one fixed-size message.
 *
 * On QNX the message travels as the body of an _IO_MSG to a resource
 * manager at /dev/house/<name>. On the host build it travels over a Unix
 * socket at $FB_ROOT/dev/house/<name>. The body is identical on both.
 */
#ifndef FB_H
#define FB_H

#include <stdint.h>
#include <stddef.h>

#define FB_DATA_MAX 3072

enum fb_op {
    FB_OP_PING = 1,      /* supervisor heartbeat; reply status 0 */
    FB_OP_STATUS,        /* reply data = one line of JSON describing the process */
    FB_OP_FAULT,         /* test hook: data = "crash" | "hang" | "spin" */

    /* fb-valve (driver) */
    FB_OP_READ_LEAK = 20,/* reply arg = 1 when the floor is wet */
    FB_OP_SET_VALVE,     /* arg = 1: shut the water off, 0: open it */

    /* fb-leak (rule) */
    FB_OP_REOPEN = 25,   /* a person turns the water back on; refused while wet */

    /* fb-lights (driver) */
    FB_OP_SET_LAMP = 30, /* arg = 0 | 1 */

    /* fb-voice */
    FB_OP_SAY = 40,      /* data = a spoken phrase; reply data = what was done */

    /* fuseboxd panel */
    FB_OP_PANEL_STATUS = 60, /* reply data = JSON: every fuse */
    FB_OP_PANEL_EVENTS,      /* reply data = recent events, one per line */
    FB_OP_PANEL_FAULT,       /* data = "<fuse> <mode>"; forwarded as FB_OP_FAULT */
    FB_OP_PANEL_QUERY,       /* data = "<fuse>"; forwarded as FB_OP_STATUS */
    FB_OP_PANEL_REOPEN,      /* forwarded to the leak rule as FB_OP_REOPEN */
};

typedef struct fb_body {
    uint32_t magic;          /* FB_MAGIC */
    uint16_t op;
    uint16_t flags;
    int32_t  arg;
    int32_t  status;         /* 0 on success, else an errno value */
    uint32_t len;            /* bytes used in data, not counting the NUL */
    char     data[FB_DATA_MAX];
} fb_body;

#define FB_MAGIC 0x46424f58u /* "FBOX" */

static inline void fb_body_init(fb_body *b, uint16_t op)
{
    for (size_t i = 0; i < sizeof *b; i++) ((char *)b)[i] = 0;
    b->magic = FB_MAGIC;
    b->op = op;
}

/* Copy text into a body, always NUL-terminated, truncating if needed. */
void fb_body_text(fb_body *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#endif
