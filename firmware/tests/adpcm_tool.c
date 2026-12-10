/* Host harness for rec_adpcm.c: proves the encoder's bitstream against ffmpeg's
 * reference decoder, and that our own decoder produces the same samples the
 * speaker will play. Built by tests/test_adpcm.py with plain gcc.
 *
 *   adpcm_tool enc <raw-s16le-in> <wav-out> <rate>
 *   adpcm_tool dec <wav-in>       <raw-s16le-out>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../main/rec_adpcm.h"

static unsigned char *slurp(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)n + 1);
    if (!b) {
        fclose(f);
        return NULL;
    }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = n;
    return b;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s enc|dec in out [rate]\n", argv[0]);
        return 2;
    }
    long n = 0;
    unsigned char *in = slurp(argv[2], &n);
    if (!in) {
        return 1;
    }
    FILE *out = fopen(argv[3], "wb");
    if (!out) {
        perror(argv[3]);
        return 1;
    }

    int rc = 0;
    if (strcmp(argv[1], "enc") == 0) {
        unsigned rate = argc > 4 ? (unsigned)strtoul(argv[4], NULL, 10) : 16000u;
        rec_adpcm_enc_t e;
        rec_adpcm_enc_init(&e);
        int samples = (int)(n / 2);
        /* worst case: every block emitted at once, so a generous buffer */
        size_t cap = (size_t)rec_adpcm_bytes_for((uint32_t)samples) + REC_ADPCM_BLOCK * 2;
        unsigned char *blocks = malloc(cap);
        int got = rec_adpcm_enc_feed(&e, (const int16_t *)in, samples, blocks, (int)cap);
        got += rec_adpcm_enc_flush(&e, blocks + got, (int)(cap - (size_t)got));

        unsigned char hdr[REC_ADPCM_WAV_HDR];
        rec_adpcm_wav_header(hdr, (uint32_t)got, e.samples, rate);
        fwrite(hdr, 1, sizeof(hdr), out);
        fwrite(blocks, 1, (size_t)got, out);
        fprintf(stderr, "enc: %d samples -> %d bytes of blocks, fact=%u\n",
                samples, got, (unsigned)e.samples);
        free(blocks);
    } else if (strcmp(argv[1], "dec") == 0) {
        if (n < REC_ADPCM_WAV_HDR) {
            fprintf(stderr, "short wav\n");
            rc = 1;
        } else {
            unsigned char *data = in + REC_ADPCM_WAV_HDR;
            long dlen = n - REC_ADPCM_WAV_HDR;
            rec_adpcm_dec_t d;
            rec_adpcm_dec_init(&d);
            int16_t *pcm = malloc((size_t)REC_ADPCM_SPB * sizeof(int16_t));
            for (long off = 0; off < dlen; off += REC_ADPCM_BLOCK) {
                long left = dlen - off;
                int blen = (int)(left < REC_ADPCM_BLOCK ? left : REC_ADPCM_BLOCK);
                int got = rec_adpcm_dec_block(&d, data + off, blen, pcm);
                fwrite(pcm, sizeof(int16_t), (size_t)got, out);
            }
            free(pcm);
        }
    } else {
        rc = 2;
    }
    fclose(out);
    free(in);
    return rc;
}
