#include <string.h>
#include "rec_adpcm.h"

/* Standard IMA step table and index delta table. Both the encoder and the
 * decoder below use these, and they are the same tables ffmpeg's adpcm_ima_wav
 * uses, so a stream written here decodes to what we predict. */
static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

static const int8_t INDEX_ADJ[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8,
};

void rec_adpcm_enc_init(rec_adpcm_enc_t *e)
{
    memset(e, 0, sizeof(*e));
}

void rec_adpcm_dec_init(rec_adpcm_dec_t *d)
{
    d->predictor = 0;
    d->index = 0;
}

static int16_t clamp16(int v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

/* Quantise one sample to a nibble and advance the state exactly the way the
 * decoder will. Diverging here is what makes ADPCM drift and hiss, because the
 * encoder's predictor is the decoder's predictor. */
static uint8_t enc_nibble(int16_t *predictor, int *index, int16_t sample)
{
    int step = STEP[*index];
    int diff = (int)sample - (int)*predictor;
    int code = 0;
    if (diff < 0) {
        code = 8;
        diff = -diff;
    }
    int mag = step >> 3;
    if (diff >= step) {
        code |= 4;
        diff -= step;
        mag += step;
    }
    if (diff >= (step >> 1)) {
        code |= 2;
        diff -= step >> 1;
        mag += step >> 1;
    }
    if (diff >= (step >> 2)) {
        code |= 1;
        mag += step >> 2;
    }
    *predictor = clamp16(code & 8 ? *predictor - mag : *predictor + mag);
    *index += INDEX_ADJ[code & 7];
    if (*index < 0) {
        *index = 0;
    } else if (*index > 88) {
        *index = 88;
    }
    return (uint8_t)code;
}

int rec_adpcm_dec_block(rec_adpcm_dec_t *d, const uint8_t *block, int block_len, int16_t *pcm)
{
    if (block_len < REC_ADPCM_HDR) {
        return 0;
    }
    d->predictor = (int16_t)((uint16_t)block[0] | ((uint16_t)block[1] << 8));
    d->index = block[2];
    if (d->index > 88) {
        d->index = 88;
    }
    int n = 0;
    pcm[n++] = d->predictor;
    for (int i = REC_ADPCM_HDR; i < block_len; i++) {
        uint8_t byte = block[i];
        for (int half = 0; half < 2; half++) {
            int code = half ? (byte >> 4) : (byte & 0x0F);
            int step = STEP[d->index];
            int mag = step >> 3;
            if (code & 4) {
                mag += step;
            }
            if (code & 2) {
                mag += step >> 1;
            }
            if (code & 1) {
                mag += step >> 2;
            }
            d->predictor = clamp16(code & 8 ? d->predictor - mag : d->predictor + mag);
            d->index += INDEX_ADJ[code & 7];
            if (d->index < 0) {
                d->index = 0;
            } else if (d->index > 88) {
                d->index = 88;
            }
            pcm[n++] = d->predictor;
        }
    }
    return n;
}

static int emit_block(rec_adpcm_enc_t *e, const int16_t *samples, int count,
                      uint8_t *out, int cap)
{
    if (cap < REC_ADPCM_BLOCK) {
        return 0;
    }
    uint8_t *b = out;
    /* header carries the encoder state *before* the block, so a decoder starting
     * mid-file lands on the same predictor */
    int16_t start = count ? samples[0] : e->predictor;
    b[0] = (uint8_t)((uint16_t)start & 0xFF);
    b[1] = (uint8_t)(((uint16_t)start >> 8) & 0xFF);
    b[2] = (uint8_t)e->index;
    b[3] = 0;

    int16_t pred = start;
    /* the header already holds sample 0, so it is not re-encoded: the nibbles
     * carry samples 1..count-1 and then repeat the last one as padding */
    int idx = 1;
    for (int i = REC_ADPCM_HDR; i < REC_ADPCM_BLOCK; i++) {
        int16_t s0 = idx < count ? samples[idx] : pred;
        int16_t s1 = idx + 1 < count ? samples[idx + 1] : pred;
        idx += 2;
        uint8_t lo = enc_nibble(&pred, &e->index, s0);
        uint8_t hi = enc_nibble(&pred, &e->index, s1);
        b[i] = (uint8_t)((hi << 4) | (lo & 0x0F));
    }
    e->predictor = pred;
    return REC_ADPCM_BLOCK;
}

int rec_adpcm_enc_feed(rec_adpcm_enc_t *e, const int16_t *pcm, int n, uint8_t *out, int cap)
{
    int written = 0;
    int i = 0;
    while (i < n) {
        int room = REC_ADPCM_SPB - e->n_partial;
        int take = (n - i < room) ? (n - i) : room;
        memcpy(&e->partial[e->n_partial], &pcm[i], (size_t)take * sizeof(int16_t));
        e->n_partial += take;
        i += take;
        if (e->n_partial == REC_ADPCM_SPB) {
            /* out of room: leave the full block buffered, flush() will emit it.
             * Dropping a sample here would desynchronise the whole file. */
            if (cap - written < REC_ADPCM_BLOCK) {
                return written;
            }
            written += emit_block(e, e->partial, REC_ADPCM_SPB, out + written, cap - written);
            e->samples += REC_ADPCM_SPB;
            e->n_partial = 0;
        }
    }
    return written;
}

int rec_adpcm_enc_flush(rec_adpcm_enc_t *e, uint8_t *out, int cap)
{
    if (e->n_partial == 0 || cap < REC_ADPCM_BLOCK) {
        return 0;
    }
    /* hold the last sample rather than dropping to zero: a hard step to silence
     * is a click, and the decoder tracks the encoder either way */
    int16_t last = e->partial[e->n_partial - 1];
    for (int i = e->n_partial; i < REC_ADPCM_SPB; i++) {
        e->partial[i] = last;
    }
    int got = emit_block(e, e->partial, REC_ADPCM_SPB, out, cap);
    if (got) {
        e->samples += (uint32_t)e->n_partial;
        e->n_partial = 0;
    }
    return got;
}

uint32_t rec_adpcm_samples_for(uint32_t data_bytes)
{
    uint32_t blocks = (data_bytes + REC_ADPCM_BLOCK - 1) / REC_ADPCM_BLOCK;
    return blocks * REC_ADPCM_SPB;
}

uint32_t rec_adpcm_bytes_for(uint32_t samples)
{
    uint32_t blocks = (samples + REC_ADPCM_SPB - 1) / REC_ADPCM_SPB;
    return blocks * REC_ADPCM_BLOCK;
}

uint32_t rec_adpcm_byte_rate(uint32_t rate)
{
    return (uint32_t)((uint64_t)rate * REC_ADPCM_BLOCK / REC_ADPCM_SPB);
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int rec_adpcm_wav_header(uint8_t *out, uint32_t data_bytes, uint32_t samples, uint32_t rate)
{
    memset(out, 0, REC_ADPCM_WAV_HDR);
    memcpy(out + 0, "RIFF", 4);
    put32(out + 4, REC_ADPCM_WAV_HDR - 8 + data_bytes);
    memcpy(out + 8, "WAVEfmt ", 8);
    put32(out + 16, 20);                       /* fmt chunk length */
    put16(out + 20, REC_ADPCM_TAG);
    put16(out + 22, 1);                        /* mono */
    put32(out + 24, rate);
    put32(out + 28, rec_adpcm_byte_rate(rate));
    put16(out + 32, REC_ADPCM_BLOCK);
    put16(out + 34, 4);                        /* bits per sample */
    put16(out + 36, 2);                        /* cbSize */
    put16(out + 38, REC_ADPCM_SPB);
    memcpy(out + 40, "fact", 4);
    put32(out + 44, 4);
    put32(out + 48, samples);                  /* true sample count, last block padded */
    memcpy(out + 52, "data", 4);
    put32(out + 56, data_bytes);
    return REC_ADPCM_WAV_HDR;
}
