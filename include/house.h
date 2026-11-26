/*
 * The house: which fuses exist, which program sits behind each one, which
 * security type it runs as, how urgent it is, and which pins it uses.
 * One table, read by the supervisor, the drivers, fbctl and the tests.
 */
#ifndef HOUSE_H
#define HOUSE_H

/* BCM GPIO numbers on the Pi 5 40-pin header. */
enum {
    PIN_LEAK_SENSOR = 16, /* input, pulled up; low = water on the probe */
    PIN_VALVE_RELAY = 20, /* output; high = shut-off valve closed (water off) */
    PIN_LAMP_RELAY  = 12, /* output; high = lamp on */
};

typedef enum {
    FUSE_DRIVER,       /* owns hardware */
    FUSE_RULE,         /* house logic that must keep running */
    FUSE_INTEGRATION,  /* nice to have: voice, radios, cloud */
} fuse_kind;

typedef struct fuse_def {
    const char *name;     /* also the /dev/house/<name> path */
    const char *label;    /* printed on the fuse */
    const char *program;  /* executable started behind the fuse */
    const char *type;     /* secpol type, e.g. "leak_t" */
    fuse_kind   kind;
    int         priority; /* QNX thread priority (1..63 for non-root) */
    int         sense_pin;/* fuse socket continuity; low = fuse screwed in */
    int         led_pin;  /* lamp behind the fuse window */
} fuse_def;

#define HOUSE_MAX 8

/* The fuses, from $FB_HOUSE (house.conf) or the built-in table, loaded on
 * first use. A bad house.conf stops the process with a message. */
extern fuse_def house_fuses[HOUSE_MAX];
int house_size(void);
#define HOUSE_FUSES house_size()

/* Parse house.conf text into out[]. Returns the fuse count, or -1 with err set. */
int house_parse(const char *text, fuse_def *out, char err[128]);

const fuse_def *house_find(const char *name);
const fuse_def *house_find_type(const char *type);

/* Supervisor's own priority: above every fuse so it can always kill a spinner. */
#define SUPERVISOR_PRIORITY 50

#endif
