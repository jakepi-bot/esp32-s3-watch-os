#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pure ANCS (Apple Notification Center Service) decoding.
 *
 * Deliberately free of NimBLE and FreeRTOS so the wire format can be exercised
 * with synthetic byte streams on a build host: the BLE plumbing is thin, this
 * logic is where the bugs live.
 */

/* --- Notification Source event (8 bytes) --- */
typedef struct {
    uint8_t  event_id;      /* 0 added, 1 modified, 2 removed */
    uint8_t  event_flags;   /* bit0 silent, bit1 important, bit2 pre-existing */
    uint8_t  category_id;
    uint8_t  category_count;
    uint32_t uid;
} ancs_event_t;

#define ANCS_EVENT_ADDED    0
#define ANCS_EVENT_MODIFIED 1
#define ANCS_EVENT_REMOVED  2

#define ANCS_FLAG_SILENT       0x01
#define ANCS_FLAG_IMPORTANT    0x02
#define ANCS_FLAG_PRE_EXISTING 0x04

bool ancs_parse_event(const uint8_t *data, size_t len, ancs_event_t *out);

/* --- attribute ids --- */
#define ANCS_ATTR_APP_ID   0
#define ANCS_ATTR_TITLE    1
#define ANCS_ATTR_SUBTITLE 2
#define ANCS_ATTR_MESSAGE  3

/* Get Notification Attributes: cmd(1) uid(4) then (id, maxlen16) per attribute. */
size_t ancs_build_get_attrs(uint8_t *buf, size_t cap, uint32_t uid,
                            const uint8_t *attrs, const uint16_t *maxlens, size_t n);

/* --- Data Source reassembly ---
 * Response layout: uid(4) then repeats of id(1) len(2) value(len ...). Packets are
 * MTU sized, so every header and value can straddle a notification boundary. */
#define ANCS_TEXT_MAX   128
#define ANCS_ATTR_SLOTS 6

typedef struct {
    uint32_t uid;
    bool     have_uid;
    bool     in_value;
    uint8_t  attr_id;
    uint16_t remain;            /* bytes still expected for the current value */
    uint16_t fill;
    char     text[ANCS_TEXT_MAX];
    char     tmp[ANCS_TEXT_MAX];

    uint8_t  hdr[4];            /* partial header bytes */
    uint8_t  hdr_need;
    uint8_t  hdr_have;

    struct {
        uint8_t id;
        char    text[ANCS_TEXT_MAX];
    } done[ANCS_ATTR_SLOTS];
    uint8_t done_count;
} ancs_reasm_t;

void ancs_reasm_begin(ancs_reasm_t *r);
void ancs_reasm_reset(ancs_reasm_t *r);
/* Feed one Data Source notification. Returns true when this packet finished a value. */
bool ancs_reasm_feed(ancs_reasm_t *r, const uint8_t *data, size_t len);
bool ancs_reasm_complete(const ancs_reasm_t *r);   /* every value closed out */
const char *ancs_reasm_attr(const ancs_reasm_t *r, uint8_t attr_id);

const char *ancs_category_name(uint8_t category_id);
