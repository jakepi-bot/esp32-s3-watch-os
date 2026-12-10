/* Host test for the ANCS wire-format decoders.
 *
 * The interesting case is fragmentation: iOS splits the Data Source response at
 * arbitrary MTU boundaries, including mid-header, so every possible split of a
 * known-good stream is replayed and must decode identically.
 */
#include <stdio.h>
#include <string.h>
#include "ancs_parse.h"

static int failures;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            printf("FAIL %s:%d ", __FILE__, __LINE__);                      \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
        }                                                                   \
    } while (0)

static void test_event(void)
{
    /* added, important, mail, count 1, uid 0x11223344 */
    const uint8_t ns[] = {0x00, 0x02, 0x06, 0x01, 0x44, 0x33, 0x22, 0x11};
    ancs_event_t e;
    CHECK(ancs_parse_event(ns, sizeof(ns), &e), "event should parse");
    CHECK(e.event_id == ANCS_EVENT_ADDED, "event id %u", e.event_id);
    CHECK(e.event_flags == ANCS_FLAG_IMPORTANT, "flags %u", e.event_flags);
    CHECK(e.category_id == 6, "category %u", e.category_id);
    CHECK(e.uid == 0x11223344u, "uid 0x%08x", (unsigned)e.uid);
    CHECK(!ancs_parse_event(ns, 7, &e), "short event must be rejected");
    CHECK(!ancs_parse_event(ns, sizeof(ns), NULL), "null out must be rejected");
}

static void test_command(void)
{
    uint8_t buf[32];
    const uint8_t attrs[] = {ANCS_ATTR_APP_ID, ANCS_ATTR_TITLE, ANCS_ATTR_MESSAGE};
    const uint16_t maxlen[] = {16, 64, 128};
    size_t n = ancs_build_get_attrs(buf, sizeof(buf), 0xA1B2C3D4u, attrs, maxlen, 3);
    CHECK(n == 5 + 3 * 3, "command length %zu", n);
    const uint8_t want[] = {0x00, 0xD4, 0xC3, 0xB2, 0xA1, 0x00, 0x10, 0x00,
                            0x01, 0x40, 0x00, 0x03, 0x80, 0x00};
    CHECK(n == sizeof(want) && memcmp(buf, want, n) == 0, "command bytes differ");
    CHECK(ancs_build_get_attrs(buf, 4, 1, attrs, maxlen, 3) == 0, "small buffer must fail");
}

/* uid(4) id(1) len(2) value ... */
static size_t build_response(uint8_t *out, size_t cap)
{
    const char *app = "com.apple.MobileSMS";
    const char *title = "Anna";
    const char *msg = "Dinner at 6?";
    size_t o = 0;
    uint32_t uid = 0xDEADBEEF;
    if (cap < 4) {
        return 0;
    }
    memcpy(out, &uid, 4);
    o = 4;
    struct { uint8_t id; const char *v; } parts[] = {
        {ANCS_ATTR_APP_ID, app}, {ANCS_ATTR_TITLE, title}, {ANCS_ATTR_MESSAGE, msg},
    };
    for (int i = 0; i < 3; i++) {
        size_t l = strlen(parts[i].v);
        out[o++] = parts[i].id;
        out[o++] = (uint8_t)(l & 0xFF);
        out[o++] = (uint8_t)(l >> 8);
        memcpy(out + o, parts[i].v, l);
        o += l;
    }
    return o;
}

static bool decode_all(const uint8_t *d, size_t n, ancs_reasm_t *r)
{
    ancs_reasm_begin(r);
    ancs_reasm_feed(r, d, n);
    return ancs_reasm_complete(r);
}

static void test_reassembly(void)
{
    uint8_t resp[128];
    size_t n = build_response(resp, sizeof(resp));
    CHECK(n > 0, "response built");

    ancs_reasm_t r;
    CHECK(decode_all(resp, n, &r), "whole buffer should complete");
    CHECK(r.uid == 0xDEADBEEFu, "uid 0x%08x", (unsigned)r.uid);
    const char *app = ancs_reasm_attr(&r, ANCS_ATTR_APP_ID);
    const char *title = ancs_reasm_attr(&r, ANCS_ATTR_TITLE);
    const char *msg = ancs_reasm_attr(&r, ANCS_ATTR_MESSAGE);
    CHECK(app && strcmp(app, "com.apple.MobileSMS") == 0, "app '%s'", app ? app : "(null)");
    CHECK(title && strcmp(title, "Anna") == 0, "title '%s'", title ? title : "(null)");
    CHECK(msg && strcmp(msg, "Dinner at 6?") == 0, "msg '%s'", msg ? msg : "(null)");

    /* every split point, including mid uid, mid header and mid value */
    int bad = 0;
    for (size_t cut = 1; cut < n; cut++) {
        ancs_reasm_begin(&r);
        ancs_reasm_feed(&r, resp, cut);
        ancs_reasm_feed(&r, resp + cut, n - cut);
        const char *a = ancs_reasm_attr(&r, ANCS_ATTR_APP_ID);
        const char *t = ancs_reasm_attr(&r, ANCS_ATTR_TITLE);
        const char *m = ancs_reasm_attr(&r, ANCS_ATTR_MESSAGE);
        if (!a || !t || !m || strcmp(a, "com.apple.MobileSMS") || strcmp(t, "Anna") ||
            strcmp(m, "Dinner at 6?")) {
            if (bad < 3) {
                printf("FAIL split at %zu: app=%s title=%s msg=%s\n", cut,
                       a ? a : "(null)", t ? t : "(null)", m ? m : "(null)");
            }
            bad++;
        }
    }
    CHECK(bad == 0, "%d split points decoded wrong", bad);

    /* three-way fragments */
    bad = 0;
    for (size_t c1 = 1; c1 < n; c1 += 3) {
        for (size_t c2 = c1 + 1; c2 < n; c2 += 7) {
            ancs_reasm_begin(&r);
            ancs_reasm_feed(&r, resp, c1);
            ancs_reasm_feed(&r, resp + c1, c2 - c1);
            ancs_reasm_feed(&r, resp + c2, n - c2);
            const char *m = ancs_reasm_attr(&r, ANCS_ATTR_MESSAGE);
            if (!m || strcmp(m, "Dinner at 6?")) {
                bad++;
            }
        }
    }
    CHECK(bad == 0, "%d three-way fragmentations decoded wrong", bad);

    /* a value longer than the text buffer must truncate, not overflow */
    uint8_t big[300];
    memset(big, 'x', sizeof(big));
    ancs_reasm_begin(&r);
    uint8_t hdr[] = {0x01, 0x00, 0x00, 0x00, ANCS_ATTR_TITLE, 0x2C, 0x01};  /* 300 bytes */
    ancs_reasm_feed(&r, hdr, sizeof(hdr));
    ancs_reasm_feed(&r, big, sizeof(big));
    const char *t = ancs_reasm_attr(&r, ANCS_ATTR_TITLE);
    CHECK(t && strlen(t) == ANCS_TEXT_MAX - 1, "truncated to %zu", t ? strlen(t) : 0);
}

int main(void)
{
    test_event();
    test_command();
    test_reassembly();
    if (failures) {
        printf("%d FAILURES\n", failures);
        return 1;
    }
    printf("all ancs parser tests passed\n");
    return 0;
}
