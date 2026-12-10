#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Owns the whole I2S + codec path for this board.
 *
 * The factory firmware records at 24 kHz from the ES7210 over **TDM with four
 * slots** (playback stays STD/stereo). That mixed bus is why a plain std-mode
 * capture device reads nothing: the ADC never presents data in that frame layout.
 */
/* 16 kHz, not 24: the ingest service resamples every upload to 16 kHz before
 * whisper sees it, so anything above that was bytes spent transmitting audio
 * nobody reads. */
#define WD_AUDIO_RATE     16000
#define WD_AUDIO_BITS     16
#define WD_AUDIO_TDM_CH   4
#define WD_AUDIO_OUT_CH   2

bool wd_audio_init(void);
bool wd_audio_ready(void);

bool wd_audio_mic_open(void);
void wd_audio_mic_close(void);
int  wd_audio_read(void *buf, int bytes);

bool wd_audio_spk_open(void);
/* Files recorded before the rate change are 24 kHz; playback opens the speaker at
 * the rate in the file's own header so they do not come out fast. */
bool wd_audio_spk_open_at(uint32_t rate);
void wd_audio_spk_close(void);
int  wd_audio_write(const void *buf, int bytes);
