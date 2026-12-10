#include <stdio.h>
#include <string.h>
#include "ancs_parse.h"

bool ancs_parse_event(const uint8_t *data, size_t len, ancs_event_t *out)
{
    if (!data || len < 8 || !out) {
        return false;
    }
    out->event_id = data[0];
    out->event_flags = data[1];
    out->category_id = data[2];
    out->category_count = data[3];
    out->uid = (uint32_t)data[4] | ((uint32_t)data[5] << 8) |
               ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
    return out->event_id <= ANCS_EVENT_REMOVED;
}

size_t ancs_build_get_attrs(uint8_t *buf, size_t cap, uint32_t uid,
                            const uint8_t *attrs, const uint16_t *maxlens, size_t n)
{
    size_t need = 5 + n * 3;
    if (!buf || cap < need || !attrs || !maxlens || n == 0) {
        return 0;
    }
    buf[0] = 0x00;                     /* CommandID: Get Notification Attributes */
    buf[1] = (uint8_t)(uid & 0xFF);
    buf[2] = (uint8_t)((uid >> 8) & 0xFF);
    buf[3] = (uint8_t)((uid >> 16) & 0xFF);
    buf[4] = (uint8_t)((uid >> 24) & 0xFF);
    size_t o = 5;
    for (size_t i = 0; i < n; i++) {
        buf[o++] = attrs[i];
        buf[o++] = (uint8_t)(maxlens[i] & 0xFF);
        buf[o++] = (uint8_t)((maxlens[i] >> 8) & 0xFF);
    }
    return o;
}

void ancs_reasm_reset(ancs_reasm_t *r)
{
    if (r) {
        memset(r, 0, sizeof(*r));
    }
}

void ancs_reasm_begin(ancs_reasm_t *r)
{
    ancs_reasm_reset(r);
}

static void push_done(ancs_reasm_t *r)
{
    if (r->done_count >= ANCS_ATTR_SLOTS) {
        return;
    }
    r->done[r->done_count].id = r->attr_id;
    snprintf(r->done[r->done_count].text, ANCS_TEXT_MAX, "%s", r->text);
    r->done_count++;
    r->text[0] = '\0';
    r->fill = 0;
}

bool ancs_reasm_feed(ancs_reasm_t *r, const uint8_t *data, size_t len)
{
    if (!r || !data) {
        return false;
    }
    bool finished = false;
    size_t i = 0;

    while (i < len) {
        if (!r->have_uid) {
            r->hdr_need = 4;
            while (r->hdr_have < 4 && i < len) {
                r->hdr[r->hdr_have++] = data[i++];
            }
            if (r->hdr_have < 4) {
                return finished;             /* uid split across packets */
            }
            r->uid = (uint32_t)r->hdr[0] | ((uint32_t)r->hdr[1] << 8) |
                     ((uint32_t)r->hdr[2] << 16) | ((uint32_t)r->hdr[3] << 24);
            r->have_uid = true;
            r->hdr_have = 0;
            r->done_count = 0;
            continue;
        }

        if (!r->in_value) {
            /* attribute header: id(1) len(2) */
            r->hdr_need = 3;
            while (r->hdr_have < 3 && i < len) {
                r->hdr[r->hdr_have++] = data[i++];
            }
            if (r->hdr_have < 3) {
                return finished;
            }
            r->attr_id = r->hdr[0];
            r->remain = (uint16_t)(r->hdr[1] | (r->hdr[2] << 8));
            r->hdr_have = 0;
            r->fill = 0;
            r->text[0] = '\0';
            r->in_value = true;
            if (r->remain == 0) {
                push_done(r);
                r->in_value = false;
                finished = true;
            }
            continue;
        }

        size_t take = r->remain < (len - i) ? r->remain : (len - i);
        size_t room = ANCS_TEXT_MAX - 1 - r->fill;
        size_t copy = take < room ? take : room;
        if (copy) {
            memcpy(r->text + r->fill, data + i, copy);
            r->fill += (uint16_t)copy;
            r->text[r->fill] = '\0';
        }
        i += take;
        r->remain -= (uint16_t)take;
        if (r->remain == 0) {
            push_done(r);
            r->in_value = false;
            finished = true;
        }
    }
    return finished;
}

bool ancs_reasm_complete(const ancs_reasm_t *r)
{
    return r && r->have_uid && !r->in_value && r->hdr_have == 0;
}

const char *ancs_reasm_attr(const ancs_reasm_t *r, uint8_t attr_id)
{
    if (!r) {
        return NULL;
    }
    for (int i = 0; i < r->done_count; i++) {
        if (r->done[i].id == attr_id) {
            return r->done[i].text;
        }
    }
    return NULL;
}

const char *ancs_category_name(uint8_t c)
{
    static const char *names[] = {
        "Other", "Incoming call", "Missed call", "Voicemail", "Social",
        "Calendar", "Mail", "News", "Health", "Finance", "Location", "Media",
    };
    return c < sizeof(names) / sizeof(names[0]) ? names[c] : "Alert";
}
