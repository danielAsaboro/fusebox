/* house.conf: the shipped file matches the built-in house, and bad files
 * are refused with a reason. Runs from the repository root (make test). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "house.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int parse(const char *text, char *err)
{
    fuse_def out[HOUSE_MAX];
    return house_parse(text, out, err);
}

int main(void)
{
    char err[128];
    FILE *f = fopen("house.conf", "r");
    CHECK(f != NULL);
    static char text[8192];
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f) fclose(f);
    text[n] = '\0';

    fuse_def conf[HOUSE_MAX];
    int count = house_parse(text, conf, err);
    CHECK(count == HOUSE_FUSES);                 /* built-in table: FB_HOUSE unset */
    for (int i = 0; i < count && i < HOUSE_FUSES; i++) {
        const fuse_def *b = &house_fuses[i];
        CHECK(!strcmp(conf[i].name, b->name) && !strcmp(conf[i].label, b->label));
        CHECK(!strcmp(conf[i].program, b->program) && !strcmp(conf[i].type, b->type));
        CHECK(conf[i].kind == b->kind && conf[i].priority == b->priority);
        CHECK(conf[i].sense_pin == b->sense_pin && conf[i].led_pin == b->led_pin);
    }

    CHECK(parse("a A fb-a a_t driver 20 5 17\n", err) == 1);
    CHECK(parse("# only a comment\n\n", err) == -1 && strstr(err, "no fuses"));
    CHECK(parse("a A fb-a a_t driver 20 5\n", err) == -1 && strstr(err, "8 fields"));
    CHECK(parse("a A fb-a a_t gadget 20 5 17\n", err) == -1 && strstr(err, "kind"));
    CHECK(parse("a A fb-a a_t driver 50 5 17\n", err) == -1 && strstr(err, "priority"));
    CHECK(parse("a A fb-a a_t driver 0 5 17\n", err) == -1 && strstr(err, "priority"));
    CHECK(parse("a A fb-a a driver 20 5 17\n", err) == -1 && strstr(err, "_t"));
    CHECK(parse("a A fb-a a_t driver 20 5 17\na B fb-b b_t driver 20 6 18\n", err) == -1 && strstr(err, "twice"));
    CHECK(parse("a A fb-a a_t driver 20 5 17\nb B fb-b b_t driver 20 5 18\n", err) == -1 && strstr(err, "pins"));
    CHECK(parse("a A fb-a a_t driver 20 16 17\n", err) == -1 && strstr(err, "pins")); /* the leak probe */
    CHECK(parse("a A fb-a a_t driver 20 5 40\n", err) == -1 && strstr(err, "pins"));

    printf("test_house: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
