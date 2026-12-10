#include "rec_multipart.h"
#include <stdio.h>

int rec_mp_head(char *out, size_t n, const char *boundary, const char *device_id,
                const char *recorded_at, unsigned duration_seconds, const char *filename)
{
    if (!out || n == 0 || !boundary || !device_id || !recorded_at || !filename) {
        return -1;
    }
    int w = snprintf(out, n,
        "--%s\r\nContent-Disposition: form-data; name=\"device_id\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"recorded_at\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"duration_seconds\"\r\n\r\n%u\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"audio\"; filename=\"%s\"\r\n"
        "Content-Type: audio/wav\r\n\r\n",
        boundary, device_id,
        boundary, recorded_at,
        boundary, duration_seconds,
        boundary, filename);
    if (w < 0 || (size_t)w >= n) {
        return -1;
    }
    return w;
}

int rec_mp_tail(char *out, size_t n, const char *boundary)
{
    if (!out || n == 0 || !boundary) {
        return -1;
    }
    int w = snprintf(out, n, "\r\n--%s--\r\n", boundary);
    if (w < 0 || (size_t)w >= n) {
        return -1;
    }
    return w;
}

long rec_mp_total(int head_len, long audio_bytes, int tail_len)
{
    return (long)head_len + audio_bytes + (long)tail_len;
}
