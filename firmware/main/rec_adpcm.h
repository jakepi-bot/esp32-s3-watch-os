#pragma once
#include <stdint.h>
#include <stddef.h>

/* IMA ADPCM (the IMA/DVI4 variant WAV stores under format tag 0x0011), mono.
 *
 * Pure C with no ESP-IDF includes on purpose: tests/test_adpcm.py compiles this
 * same file with gcc, encodes audio, decodes it with ffmpeg and compares, so the
 * bitstream is proven against a reference decoder before any of it is flashed.
 *
 * Fixed block size, because WAV wants one block_align for the whole file:
 *   1024 bytes -> (1024 - 4) * 2 + 1 = 2041 samples per block = 127.6 ms @ 16 kHz
 *   4 bits/sample. A mono block is a 4-byte header (int16 predictor, uint8 step
 *   index, uint8 reserved) followed by nibbles, low nibble first.
 */

#define REC_ADPCM_BLOCK        1024
#define REC_ADPCM_HDR          (4)                          /* mono block header */
#define REC_ADPCM_SPB          ((REC_ADPCM_BLOCK - REC_ADPCM_HDR) * 2 + 1)
#define REC_ADPCM_TAG          (0x0011)

typedef struct {
    int16_t predictor;
    int     index;
    int16_t partial[REC_ADPCM_SPB];
    int     n_partial;
    uint32_t samples;
} rec_adpcm_enc_t;

typedef struct {
    int16_t predictor;
    int     index;
} rec_adpcm_dec_t;

void rec_adpcm_enc_init(rec_adpcm_enc_t *e);
void rec_adpcm_dec_init(rec_adpcm_dec_t *d);

/* Encode block len bytes into out; may emit zero, one or many blocks as the
 * internal partial block fills. Returns the number of bytes written to out. */
int rec_adpcm_enc_feed(rec_adpcm_enc_t *e, const int16_t *pcm, int n, uint8_t *out, int cap);
/* Pad the tail to a whole block and emit it. Returns bytes written (0 or BLOCK). */
int rec_adpcm_enc_flush(rec_adpcm_enc_t *e, uint8_t *out, int cap);

/* Decode one block into pcm (needs REC_ADPCM_SPB samples of room).
 * block_len may be shorter than REC_ADPCM_BLOCK for a truncated final block.
 * Returns the number of samples written. */
int rec_adpcm_dec_block(rec_adpcm_dec_t *d, const uint8_t *block, int block_len, int16_t *pcm);

/* Samples a data chunk of this size represents, and its encoded size in bytes. */
uint32_t rec_adpcm_samples_for(uint32_t data_bytes);
uint32_t rec_adpcm_bytes_for(uint32_t samples);

/* 60-byte WAV header for an IMA ADPCM mono file: RIFF + fmt(20) + fact + data. */
#define REC_ADPCM_WAV_HDR (60)
int rec_adpcm_wav_header(uint8_t *out, uint32_t data_bytes, uint32_t samples, uint32_t rate);

/* byte_rate implied by the block geometry, for display only. */
uint32_t rec_adpcm_byte_rate(uint32_t rate);
