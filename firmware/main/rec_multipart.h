#pragma once
#include <stddef.h>

/* The multipart body the watch sends to the ingest service (watch-inbox, POST
 * /notes/v1). Deliberately free of any ESP-IDF dependency so the exact bytes can be
 * built and checked on the host: the device's request format is otherwise only ever
 * verified by watching a real upload succeed or fail over a flaky radio.
 *
 * The byte layout is fixed by watch-inbox/docs/CONTRACT.md. tests/test_multipart.py
 * compiles this file with the host compiler and compares the output byte for byte. */

/* Long enough to be unique in practice, short enough for the 31-byte advertising
 * budget of nothing in particular - it never goes on the air, only in the body. */
#define REC_MP_BOUNDARY "----watchboundary7f3a"

/* Sent as the device_id field. One shared literal so the host test asserts the same
 * value the firmware actually sends instead of a copy that can drift. */
#define WATCH_DEVICE_ID "watch-amoled"

/* Preamble: the three text fields, then the audio part's headers. Returns the number
 * of bytes written, or -1 if it does not fit in n. */
int rec_mp_head(char *out, size_t n, const char *boundary, const char *device_id,
                const char *recorded_at, unsigned duration_seconds, const char *filename);

/* Closing delimiter, after the audio bytes. Returns bytes written, or -1. */
int rec_mp_tail(char *out, size_t n, const char *boundary);

/* Content-Length for the whole body. */
long rec_mp_total(int head_len, long audio_bytes, int tail_len);
