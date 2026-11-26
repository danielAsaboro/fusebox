#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "ipc.h"

void fb_body_text(fb_body *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->data, sizeof b->data, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof b->data) n = (int)sizeof b->data - 1;
    b->len = (uint32_t)n;
}

const char *fb_policy_path(void)
{
    const char *p = getenv("FB_POLICY");
    return p && *p ? p : "policy/fusebox.secpol";
}
