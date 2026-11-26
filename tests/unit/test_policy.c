/* The security policy says what the house needs, and the parser reads it.
 * Runs from the repository root (make test). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/policy.h"
#include "house.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    size_t got = fread(s, 1, (size_t)n, f);
    s[got] = '\0';
    fclose(f);
    return s;
}

static void test_parser(void)
{
    policy p;
    CHECK(policy_parse(&p,
        "# comment ; with a semicolon\n"
        "type a_t; type b_t;\n"
        "allow a_t b_t:channel connect;   # trailing\n"
        "allow { c_t d_t } b_t:channel connect;\n"
        "allow a_t self:ability { nonroot priority:1-10 };\n"
        "allow e_t self:channel connect;\n"
        "allow_attach a_t /dev/x;\n") == 0);
    CHECK(policy_may_connect(&p, "a_t", "b_t"));
    CHECK(policy_may_connect(&p, "c_t", "b_t"));
    CHECK(policy_may_connect(&p, "d_t", "b_t"));
    CHECK(!policy_may_connect(&p, "b_t", "a_t"));     /* rules are one-way */
    CHECK(policy_may_connect(&p, "e_t", "e_t"));
    CHECK(!policy_may_connect(&p, "a_t", "ability"));
    CHECK(!policy_may_connect(&p, NULL, "b_t"));
    CHECK(p.nrules == 4);

    CHECK(policy_parse(&p, "allow a_t b_t:channel read;") == -1);
    CHECK(strstr(p.error, "connect") != NULL);
}

static void test_house_policy(void)
{
    policy p;
    if (policy_load(&p, "policy/fusebox.secpol") != 0) {
        fprintf(stderr, "FAIL cannot load policy: %s\n", p.error);
        failures++;
        return;
    }
    /* What the house needs. */
    CHECK(policy_may_connect(&p, "leak_t", "valve_t"));
    CHECK(policy_may_connect(&p, "voice_t", "lights_t"));
    CHECK(policy_may_connect(&p, "fbctl_t", "fusebox_t"));
    CHECK(policy_may_connect(&p, "fbctl_t", "voice_t"));
    for (int i = 0; i < HOUSE_FUSES; i++)
        CHECK(policy_may_connect(&p, "fusebox_t", house_fuses[i].type));

    /* What it must refuse. */
    const char *outsiders[] = { "weather_t", "zigbee_t", "voice_t", "lights_t", "fbctl_t" };
    for (size_t i = 0; i < sizeof outsiders / sizeof *outsiders; i++)
        CHECK(!policy_may_connect(&p, outsiders[i], "valve_t"));
    CHECK(!policy_may_connect(&p, "weather_t", "lights_t"));
    CHECK(!policy_may_connect(&p, "zigbee_t", "lights_t"));
    CHECK(!policy_may_connect(&p, "weather_t", "fusebox_t"));
    CHECK(!policy_may_connect(&p, "leak_t", "lights_t"));
    CHECK(!policy_may_connect(&p, "weather_t", "gpio_t"));
    CHECK(!policy_may_connect(&p, "voice_t", "gpio_t"));

    /* Every fuse in the house table is typed, placed and spawnable. */
    char *text = slurp("policy/fusebox.secpol");
    CHECK(text != NULL);
    for (int i = 0; text && i < HOUSE_FUSES; i++) {
        const fuse_def *d = &house_fuses[i];
        char want[128];
        snprintf(want, sizeof want, "type %s;", d->type);
        CHECK(strstr(text, want) != NULL);
        snprintf(want, sizeof want, "/dev/house/%s;", d->name);
        CHECK(strstr(text, want) != NULL);
        snprintf(want, sizeof want, " %s ", d->name);
        char derive[128];
        snprintf(derive, sizeof derive, "derive_type fusebox_t %s", d->name);
        CHECK(strstr(text, derive) != NULL);
        char prio[128];
        snprintf(prio, sizeof prio, "allow %s", d->type);
        CHECK(strstr(text, prio) != NULL);
    }
    free(text);
}

int main(void)
{
    test_parser();
    test_house_policy();
    printf("test_policy: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
