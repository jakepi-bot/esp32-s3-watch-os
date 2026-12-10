/* Host harness: builds one complete multipart body with the firmware's own builder so
 * tests/test_multipart.py can check the bytes without a device or a radio.
 *
 * usage: mp_harness <device_id> <recorded_at> <secs> <filename> <audio.wav> <out.bin>
 */
#include <stdio.h>
#include <stdlib.h>

#include "../main/rec_multipart.h"

int main(int argc, char **argv)
{
    if (argc != 7) {
        fprintf(stderr, "usage: %s device date secs fname audio out\n", argv[0]);
        return 2;
    }
    const char *dev = argv[1];
    const char *date = argv[2];
    unsigned secs = (unsigned)atoi(argv[3]);
    const char *fname = argv[4];
    const char *audio = argv[5];
    const char *out = argv[6];

    char head[1024];
    char tail[128];
    int hl = rec_mp_head(head, sizeof(head), REC_MP_BOUNDARY, dev, date, secs, fname);
    int tl = rec_mp_tail(tail, sizeof(tail), REC_MP_BOUNDARY);
    if (hl < 0 || tl < 0) {
        fprintf(stderr, "builder overflow\n");
        return 3;
    }

    FILE *fa = fopen(audio, "rb");
    if (!fa) {
        perror("audio");
        return 4;
    }
    FILE *fo = fopen(out, "wb");
    if (!fo) {
        perror("out");
        fclose(fa);
        return 5;
    }

    fwrite(head, 1, (size_t)hl, fo);
    char buf[4096];
    size_t n;
    long audio_bytes = 0;
    while ((n = fread(buf, 1, sizeof(buf), fa)) > 0) {
        fwrite(buf, 1, n, fo);
        audio_bytes += (long)n;
    }
    fwrite(tail, 1, (size_t)tl, fo);

    fprintf(stderr, "head=%d audio=%ld tail=%d total=%ld\n",
            hl, audio_bytes, tl, rec_mp_total(hl, audio_bytes, tl));
    fclose(fa);
    fclose(fo);
    return 0;
}
