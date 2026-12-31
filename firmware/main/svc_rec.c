/* Voice recorder: ES7210 (4-slot TDM) -> stereo WAV on the TF card, plus playback
 * and upload. All I2S/codec handling lives in svc_audio. */
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include "esp_pm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "bsp/esp-bsp.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sdmmc_cmd.h"

extern sdmmc_card_t *bsp_sdcard;   /* the BSP's mounted card, used for its host */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rec_adpcm.h"
#include "rec_multipart.h"
#include "settings.h"
#include "svc_audio.h"
#include "svc_conn.h"
#include "svc_rec.h"

static const char *TAG = "rec";

#define REC_RATE     WD_AUDIO_RATE
#define REC_CH       WD_AUDIO_TDM_CH      /* frames arrive with four TDM slots */
#define REC_FILE_CH  1   /* the upload contract wants mono PCM16; stereo only doubled the bytes */
#define REC_BITS     WD_AUDIO_BITS
#define CHUNK        2048

static bool s_storage;
/* Recording is IMA ADPCM now: a quarter of the bytes of PCM16 and still what
 * whisper wants (16 kHz, where the server resamples anyway). The encoder holds a
 * whole block of samples, so it lives in PSRAM rather than internal RAM. */
static rec_adpcm_enc_t *s_enc;
static uint32_t s_samples;
static bool s_mic;
static TaskHandle_t s_task;
static volatile bool s_active;
static volatile uint32_t s_seconds;
static FILE *s_file;
static uint32_t s_data_bytes;
static char s_cur_name[WD_REC_NAME_MAX];

/* Light sleep stops the I2S DMA and the card writes, and the recorder runs on
 * deadlines the PM framework cannot see. The lock lives here, not in the main loop,
 * because a stall there would also stop the code that would release it. */
static esp_pm_lock_handle_t s_rec_lock;

static void rec_lock(bool on)
{
    if (!s_rec_lock && esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "rec", &s_rec_lock) != ESP_OK) {
        ESP_LOGW(TAG, "no pm lock, recording is exposed to light sleep");
        return;
    }
    if (on) {
        esp_pm_lock_acquire(s_rec_lock);
    } else {
        esp_pm_lock_release(s_rec_lock);
    }
}

/* Events go to the card because a recording that dies takes the console with it. */
static void rec_event(const char *fmt, ...)
{
    FILE *f = fopen("/sdcard/rec.log", "a");
    if (!f) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
static char s_err[192];

/* Files already on the card are PCM16 from before the switch, so everything that
 * reads a recording parses the header instead of assuming an offset. */
typedef struct {
    uint32_t rate;
    uint16_t tag, channels, bits;
    uint32_t data_bytes, samples;
    long data_off;
} wav_info_t;

static bool wav_info_read(const char *path, wav_info_t *wi)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    memset(wi, 0, sizeof(*wi));
    uint8_t b[8];
    if (fread(b, 1, 12, f) != 12 || memcmp(b, "RIFF", 4) != 0 || memcmp(b + 8, "WAVE", 4) != 0) {
        fclose(f);
        return false;
    }
    bool ok = false;
    while (fread(b, 1, 8, f) == 8) {
        uint32_t len;
        memcpy(&len, b + 4, 4);
        if (memcmp(b, "fmt ", 4) == 0) {
            uint8_t fb[40];
            if (len > sizeof(fb)) {
                len = sizeof(fb);
            }
            if (fread(fb, 1, len, f) != len) {
                break;
            }
            memcpy(&wi->tag, fb + 0, 2);
            memcpy(&wi->channels, fb + 2, 2);
            memcpy(&wi->rate, fb + 4, 4);
            memcpy(&wi->bits, fb + 14, 2);
        } else if (memcmp(b, "fact", 4) == 0) {
            uint32_t n = 0;
            if (len >= 4 && fread(&n, 1, 4, f) != 4) {
                break;
            }
            wi->samples = n;
            if (len > 4) {
                fseek(f, (long)len - 4, SEEK_CUR);
            }
        } else if (memcmp(b, "data", 4) == 0) {
            wi->data_off = ftell(f);
            fseek(f, 0, SEEK_END);
            long end = ftell(f);
            wi->data_bytes = (uint32_t)(end - wi->data_off);
            if (len != 0 && len < wi->data_bytes) {
                wi->data_bytes = len;
            }
            ok = true;
            break;
        } else {
            fseek(f, (long)len + (long)(len & 1), SEEK_CUR);
        }
    }
    if (!wi->rate) {
        wi->rate = REC_RATE;
    }
    if (ok && wi->samples == 0) {
        wi->samples = wi->tag == REC_ADPCM_TAG
                          ? rec_adpcm_samples_for(wi->data_bytes)
                          : (wi->channels ? wi->data_bytes / ((uint32_t)wi->channels * 2) : 0);
    }
    fclose(f);
    return ok;
}

static uint32_t wav_seconds(const wav_info_t *wi)
{
    return wi->rate ? wi->samples / wi->rate : 0;
}

static void stamp_name(char *out, size_t n)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    if (tm.tm_year < 120) {
        static int seq;
        snprintf(out, n, "rec-%04d.wav", ++seq);
        return;
    }
    snprintf(out, n, "rec-%04d%02d%02d-%02d%02d%02d.wav",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}

/* Four TDM slots in, one stereo pair out: mic 1 left, mic 2 right. Not averaged -
 * summing two mics can cancel on voice. */
static int tdm_to_stereo(int16_t *pcm, int frames)
{
    for (int i = 0; i < frames; i++) {
        int16_t l = pcm[i * REC_CH];
        int16_t r = pcm[i * REC_CH + 1];
        pcm[i * 2] = l;
        pcm[i * 2 + 1] = r;
    }
    return frames * 4;
}

/* The BSP mounts with SDMMC_HOST_DEFAULT() and leaves dma_aligned_buffer NULL, so
 * every card read allocates a temporary MALLOC_CAP_DMA buffer. By the time the
 * recorder lists a directory, LVGL's draw buffers and Wi-Fi hold that memory and the
 * read fails with "allocate_dma_buf: not enough mem, err=0x101" - an empty list and
 * no way to record. Hand the host one fixed buffer while internal RAM is still free. */
#define REC_SD_DMA_BUF (4 * 1024)

esp_err_t wd_rec_storage_init(void)
{
    if (s_storage) {
        return ESP_OK;
    }
    esp_err_t err = bsp_sdcard_mount();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sd mount failed: %s", esp_err_to_name(err));
        snprintf(s_err, sizeof(s_err), "sd card not mountable");
        return err;
    }
    mkdir(WD_REC_DIR, 0770);
    if (bsp_sdcard && !bsp_sdcard->host.dma_aligned_buffer) {
        void *dma = heap_caps_malloc(REC_SD_DMA_BUF, MALLOC_CAP_DMA);
        if (dma) {
            bsp_sdcard->host.dma_aligned_buffer = dma;
            ESP_LOGI(TAG, "card dma buffer installed (%d bytes)", REC_SD_DMA_BUF);
        } else {
            ESP_LOGW(TAG, "no internal RAM for the card dma buffer");
        }
    }
    s_storage = true;
    ESP_LOGI(TAG, "sd mounted at %s", BSP_SD_MOUNT_POINT);
    return ESP_OK;
}

bool wd_rec_storage_ready(void) { return s_storage; }
bool wd_rec_mic_ready(void) { return s_mic; }
const char *wd_rec_last_error(void) { return s_err; }

static void rec_task(void *arg)
{
    (void)arg;
    int16_t *buf = malloc(CHUNK);
    uint8_t *blocks = malloc(REC_ADPCM_BLOCK * 4);
    /* the first frames after the codec opens carry a transient that hits full
     * scale; drop roughly 200 ms so the file does not start with a pop */
    int warmup = 6;
    ESP_LOGI(TAG, "recording to %s", s_cur_name);
    rec_event("start %s", s_cur_name);
    while (s_active) {
        int got = wd_audio_read(buf, CHUNK);
        if (warmup > 0) {
            warmup--;
            continue;
        }
        if (got <= 0) {
            static int logged;
            if (logged++ < 3) {
                ESP_LOGW(TAG, "read returned %d", got);
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        int frames = got / (REC_CH * 2);
        got = tdm_to_stereo(buf, frames);
        /* downmix L/R to mono in place: reading the pair before writing smp[i]
         * keeps this safe, the source index 2i is always ahead of the destination */
        {
            int16_t *smp = (int16_t *)buf;
            for (int i = 0; i < frames; i++) {
                int16_t l = smp[2 * i], r = smp[2 * i + 1];
                smp[i] = (int16_t)(((int)l + (int)r) / 2);
            }
            got = frames * 2;
        }
        s_samples += (uint32_t)frames;
        s_seconds = s_samples / REC_RATE;
        if (s_file && s_enc && blocks) {
            int w = rec_adpcm_enc_feed(s_enc, (int16_t *)buf, frames, blocks,
                                       REC_ADPCM_BLOCK * 4);
            if (w > 0) {
                if (fwrite(blocks, 1, (size_t)w, s_file) != (size_t)w) {
                    ESP_LOGE(TAG, "write failed");
                    break;
                }
                s_data_bytes += (uint32_t)w;
            }
        }
    }
    /* the loop can only end early on a write failure: a user stop clears s_active */
    bool early = s_active;
    free(blocks);
    free(buf);
    if (early) {
        rec_event("abort %s s=%u bytes=%u (sd write failed)",
                  s_cur_name, (unsigned)s_seconds, (unsigned)s_data_bytes);
    }
    s_active = false;
    s_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t wd_rec_start(void)
{
    if (s_active) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_storage) {
        esp_err_t e = wd_rec_storage_init();
        if (e != ESP_OK) {
            return e;
        }
    }
    if (!wd_audio_mic_open()) {
        snprintf(s_err, sizeof(s_err), "microphone unavailable");
        return ESP_FAIL;
    }
    s_mic = true;

    stamp_name(s_cur_name, sizeof(s_cur_name));
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, s_cur_name);
    s_file = fopen(path, "wb");
    if (!s_file) {
        snprintf(s_err, sizeof(s_err), "cannot create %.60s", s_cur_name);
        return ESP_FAIL;
    }
    s_enc = heap_caps_malloc(sizeof(rec_adpcm_enc_t), MALLOC_CAP_SPIRAM);
    if (!s_enc) {
        fclose(s_file);
        s_file = NULL;
        snprintf(s_err, sizeof(s_err), "no memory for the encoder");
        return ESP_ERR_NO_MEM;
    }
    rec_adpcm_enc_init(s_enc);

    uint8_t hdr[REC_ADPCM_WAV_HDR] = {0};
    rec_adpcm_wav_header(hdr, 0, 0, REC_RATE);
    fwrite(hdr, 1, sizeof(hdr), s_file);

    s_data_bytes = 0;
    s_samples = 0;
    s_seconds = 0;
    s_active = true;
    rec_lock(true);
    if (xTaskCreate(rec_task, "rec", 4096, NULL, 5, &s_task) != pdPASS) {
        rec_lock(false);
        s_active = false;
        fclose(s_file);
        s_file = NULL;
        return ESP_ERR_NO_MEM;
    }
    /* A previous failure or a mic level report used to linger here and be printed as
     * an error by the next listing, which made a clean recording look broken. */
    s_err[0] = 0;
    return ESP_OK;
}

esp_err_t wd_rec_stop(void)
{
    if (!s_active && !s_file) {
        return ESP_ERR_INVALID_STATE;
    }
    s_active = false;
    for (int i = 0; i < 100 && s_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (s_file && s_enc) {
        uint8_t tail[REC_ADPCM_BLOCK];
        int w = rec_adpcm_enc_flush(s_enc, tail, sizeof(tail));
        if (w > 0) {
            fwrite(tail, 1, (size_t)w, s_file);
            s_data_bytes += (uint32_t)w;
        }
    }
    if (s_file) {
        uint8_t hdr[REC_ADPCM_WAV_HDR];
        /* fact carries the true sample count; the last block is padded to a whole
         * block, so deriving the length from bytes would overstate it */
        rec_adpcm_wav_header(hdr, s_data_bytes, s_samples, REC_RATE);
        fseek(s_file, 0, SEEK_SET);
        fwrite(hdr, 1, sizeof(hdr), s_file);
        fclose(s_file);
        s_file = NULL;
    }
    free(s_enc);
    s_enc = NULL;
    wd_audio_mic_close();
    s_mic = false;
    /* The microphone needs a moment before it produces samples, so a very short
     * press used to file a 44-byte stub that the server then rejected as not audio.
     * Discard anything under a fifth of a second instead of keeping the stub. */
    bool too_short = s_samples < (uint32_t)REC_RATE / 5u;
    if (too_short && s_cur_name[0]) {
        char path[200];
        snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, s_cur_name);
        remove(path);
        snprintf(s_err, sizeof(s_err), "too short - hold the button");
        s_cur_name[0] = 0;
    }
    ESP_LOGI(TAG, "stopped: %u s, %u samples, %u bytes adpcm%s", (unsigned)s_seconds,
             (unsigned)s_samples, (unsigned)s_data_bytes,
             too_short ? " (discarded, too short)" : "");
    /* Paired with the "start" line rec_task writes, so a file with a start and no
     * stop is a crash rather than a stop nobody noticed. */
    rec_event("stop %s s=%u bytes=%u%s", s_cur_name, (unsigned)s_seconds,
              (unsigned)s_data_bytes, too_short ? " (discarded)" : "");
    rec_lock(false);
    return too_short ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

bool wd_rec_active(void) { return s_active; }
uint32_t wd_rec_seconds(void) { return s_seconds; }

bool wd_rec_mic_selftest(int seconds)
{
    if (!wd_audio_mic_open()) {
        snprintf(s_err, sizeof(s_err), "microphone unavailable");
        return false;
    }
    s_mic = true;
    int16_t *buf = malloc(CHUNK);
    uint32_t total = 0, peak = 0;
    double sumsq = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)seconds * 1000000;
    while (esp_timer_get_time() < deadline) {
        int got = wd_audio_read(buf, CHUNK);
        if (got <= 0) {
            static int logged;
            if (logged++ < 3) {
                ESP_LOGW(TAG, "read returned %d", got);
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        int frames = got / (REC_CH * 2);
        for (int i = 0; i < frames; i++) {
            for (int c = 0; c < 2; c++) {
                int v = buf[i * REC_CH + c];
                int a = v < 0 ? -v : v;
                if ((uint32_t)a > peak) {
                    peak = (uint32_t)a;
                }
                sumsq += (double)v * v;
            }
        }
        total += (uint32_t)(frames * 2);
    }
    free(buf);
    double rms = total ? sqrt(sumsq / total) : 0;
    printf("mic %u samples peak %u (%.1f%% of full scale) rms %.1f\n",
           (unsigned)total, (unsigned)peak, peak * 100.0 / 32768.0, rms);
    ESP_LOGI(TAG, "mic: %u samples, peak=%u (%.1f%% fs), rms=%.1f",
             (unsigned)total, (unsigned)peak, peak * 100.0 / 32768.0, rms);
    wd_audio_mic_close();
    s_mic = false;
    snprintf(s_err, sizeof(s_err), "peak %u rms %.0f", (unsigned)peak, rms);
    return total > 0;
}

static bool has_suffix(const char *s, const char *sfx)
{
    size_t a = strlen(s), b = strlen(sfx);
    return a > b && strcasecmp(s + a - b, sfx) == 0;
}

int wd_rec_list(wd_rec_t *out, int max)
{
    if (!s_storage) {
        return 0;
    }
    DIR *d = opendir(WD_REC_DIR);
    if (!d) {
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < max) {
        if (e->d_name[0] == '.' || !has_suffix(e->d_name, ".wav")) {
            continue;
        }
        char path[160];
        snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        snprintf(out[n].name, sizeof(out[n].name), "%s", e->d_name);
        out[n].bytes = (uint32_t)st.st_size;
        wav_info_t wi;
        out[n].seconds = wav_info_read(path, &wi) ? wav_seconds(&wi) : 0;
        char sent[168];
        snprintf(sent, sizeof(sent), "%s.sent", path);
        out[n].sent = (access(sent, F_OK) == 0);
        n++;
    }
    closedir(d);
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (strcmp(out[j].name, out[i].name) > 0) {
                wd_rec_t t = out[i];
                out[i] = out[j];
                out[j] = t;
            }
        }
    }
    return n;
}

bool wd_rec_stats(const char *name, uint32_t *peak, double *rms,
                  uint32_t *samples, uint32_t *seconds)
{
    char path[200];
    snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, name);
    wav_info_t wi;
    if (!wav_info_read(path, &wi)) {
        snprintf(s_err, sizeof(s_err), "cannot read %.40s", name);
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(s_err, sizeof(s_err), "cannot open %.40s", name);
        return false;
    }
    fseek(f, wi.data_off, SEEK_SET);

    uint32_t pk = 0, n = 0;
    double sumsq = 0;
    int16_t *pcm = malloc(REC_ADPCM_SPB * sizeof(int16_t));
    uint8_t *block = malloc(REC_ADPCM_BLOCK);
    if (!pcm || !block) {
        free(pcm);
        free(block);
        fclose(f);
        return false;
    }
    if (wi.tag == REC_ADPCM_TAG) {
        rec_adpcm_dec_t dec;
        rec_adpcm_dec_init(&dec);
        long left = (long)wi.data_bytes;
        while (left > 0) {
            int want = left < REC_ADPCM_BLOCK ? (int)left : REC_ADPCM_BLOCK;
            size_t got = fread(block, 1, (size_t)want, f);
            if (got == 0) {
                break;
            }
            int k = rec_adpcm_dec_block(&dec, block, (int)got, pcm);
            for (int i = 0; i < k; i++) {
                int v = pcm[i];
                int a = v < 0 ? -v : v;
                if ((uint32_t)a > pk) {
                    pk = (uint32_t)a;
                }
                sumsq += (double)v * v;
                n++;
            }
            left -= (long)got;
        }
    } else {
        int16_t buf[512];
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
            int k = (int)(got / 2);
            for (int i = 0; i < k; i++) {
                int v = buf[i];
                int a = v < 0 ? -v : v;
                if ((uint32_t)a > pk) {
                    pk = (uint32_t)a;
                }
                sumsq += (double)v * v;
                n++;
            }
        }
    }
    free(pcm);
    free(block);
    fclose(f);

    *peak = pk;
    *rms = n ? sqrt(sumsq / n) : 0;
    *samples = n;
    *seconds = wi.rate ? n / wi.rate : 0;
    snprintf(s_err, sizeof(s_err), "peak %u rms %.1f", (unsigned)pk, *rms);
    return n > 0;
}

bool wd_rec_mark_sent(const char *name)
{
    char path[200];
    snprintf(path, sizeof(path), "%s/%s.sent", WD_REC_DIR, name);
    FILE *f = fopen(path, "w");
    if (!f) {
        return false;
    }
    fclose(f);
    return true;
}

bool wd_rec_delete(const char *name)
{
    char path[200];
    snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, name);
    bool ok = (remove(path) == 0);
    snprintf(path, sizeof(path), "%s/%s.sent", WD_REC_DIR, name);
    remove(path);
    return ok;
}

bool wd_rec_play(const char *name)
{
    /* the card is mounted lazily; uploading straight after a boot must still work */
    if (!s_storage) {
        esp_err_t e = wd_rec_storage_init();
        if (e != ESP_OK) {
            snprintf(s_err, sizeof(s_err), "storage: %s", esp_err_to_name(e));
            return WD_UP_FAILED;
        }
    }
    char path[200];
    snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(s_err, sizeof(s_err), "cannot open");
        return false;
    }
    fclose(f);

    wav_info_t wi;
    if (!wav_info_read(path, &wi)) {
        snprintf(s_err, sizeof(s_err), "not a wav I understand");
        return false;
    }
    if (!wd_audio_spk_open_at(wi.rate)) {
        snprintf(s_err, sizeof(s_err), "speaker unavailable");
        return false;
    }
    f = fopen(path, "rb");
    if (!f) {
        snprintf(s_err, sizeof(s_err), "cannot open");
        return false;
    }
    fseek(f, wi.data_off, SEEK_SET);

    if (wi.tag == REC_ADPCM_TAG) {
        rec_adpcm_dec_t dec;
        rec_adpcm_dec_init(&dec);
        uint8_t *block = malloc(REC_ADPCM_BLOCK);
        int16_t *pcm = malloc(REC_ADPCM_SPB * sizeof(int16_t));
        long left = (long)wi.data_bytes;
        uint32_t played = 0;
        while (block && pcm && left > 0) {
            int want = left < REC_ADPCM_BLOCK ? (int)left : REC_ADPCM_BLOCK;
            size_t got = fread(block, 1, (size_t)want, f);
            if (got == 0) {
                break;
            }
            int n = rec_adpcm_dec_block(&dec, block, (int)got, pcm);
            /* the last block is padded to a whole block, so stop at the real count */
            if (played + (uint32_t)n > wi.samples) {
                n = (int)(wi.samples - played);
            }
            if (n > 0) {
                wd_audio_write(pcm, n * (int)sizeof(int16_t));
                played += (uint32_t)n;
            }
            left -= (long)got;
        }
        free(block);
        free(pcm);
    } else {
        uint8_t *buf = malloc(2048);
        size_t got;
        while ((got = fread(buf, 1, 2048, f)) > 0) {
            wd_audio_write(buf, (int)got);
        }
        free(buf);
    }
    wd_audio_spk_close();
    fclose(f);
    return true;
}

/* GET <origin>/health so the settings page can prove the endpoint is reachable
 * before a recording depends on it. */
int wd_rec_ping(void)
{
    if (!g_settings.hermes_url[0]) {
        snprintf(s_err, sizeof(s_err), "no endpoint set");
        return -1;
    }
    if (!wd_conn_wifi_ensure(15000)) {
        snprintf(s_err, sizeof(s_err), "not on wi-fi");
        return -2;
    }
    char health[128];
    snprintf(health, sizeof(health), "%s", g_settings.hermes_url);
    char *slash = strstr(health + 8, "/");
    if (slash) {
        *slash = '\0';
    }
    strncat(health, "/health", sizeof(health) - strlen(health) - 1);

    esp_http_client_config_t cfg = {.url = health, .method = HTTP_METHOD_GET, .timeout_ms = 5000};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return -3;
    }
    int code = -3;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        esp_http_client_fetch_headers(c);
        code = esp_http_client_get_status_code(c);
        esp_http_client_close(c);
    }
    esp_http_client_cleanup(c);
    ESP_LOGI(TAG, "health %s -> %d", health, code);
    snprintf(s_err, sizeof(s_err), "health %d", code);
    return code;
}

wd_up_result_t wd_rec_upload(const char *name)
{
    if (!g_settings.hermes_url[0]) {
        snprintf(s_err, sizeof(s_err), "no Hermes endpoint set");
        return WD_UP_NO_ENDPOINT;
    }
    if (!wd_conn_wifi_ensure(15000)) {
        snprintf(s_err, sizeof(s_err), "not on wi-fi");
        return WD_UP_NO_WIFI;
    }
    /* the card is mounted lazily; uploading straight after a boot must still work */
    if (!s_storage) {
        esp_err_t e = wd_rec_storage_init();
        if (e != ESP_OK) {
            snprintf(s_err, sizeof(s_err), "storage: %s", esp_err_to_name(e));
            return WD_UP_FAILED;
        }
    }
    char path[200];
    snprintf(path, sizeof(path), "%s/%s", WD_REC_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(s_err, sizeof(s_err), "cannot open %.40s", name);
        return WD_UP_FAILED;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    char token[96] = {0};
    settings_get_hermes_token(token, sizeof(token));

    const char *boundary = REC_MP_BOUNDARY;
    char head[512];
    char date[32];
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", &tm);
    wav_info_t wi;
    uint32_t secs = wav_info_read(path, &wi) ? wav_seconds(&wi) : 0;

    /* Built by rec_multipart.c so the same bytes can be checked on the host. */
    int hl = rec_mp_head(head, sizeof(head), boundary, WATCH_DEVICE_ID, date,
                         (unsigned)secs, name);
    char tail[64];
    int tl = rec_mp_tail(tail, sizeof(tail), boundary);
    if (hl < 0 || tl < 0) {
        fclose(f);
        snprintf(s_err, sizeof(s_err), "cannot build the request");
        return WD_UP_FAILED;
    }
    int total = (int)rec_mp_total(hl, size, tl);

    wd_conn_wifi_note_use();   /* keep the idle watchdog off this transfer */
    esp_http_client_config_t cfg = {
        .url = g_settings.hermes_url,
        .method = HTTP_METHOD_POST,
        /* a 1.1 MB recording on a weak link takes well over 20 s */
        .timeout_ms = 90000,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        fclose(f);
        memset(token, 0, sizeof(token));
        snprintf(s_err, sizeof(s_err), "http init failed");
        return WD_UP_FAILED;
    }
    char ctype[96];
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", boundary);
    esp_http_client_set_header(c, "Content-Type", ctype);
    if (token[0]) {
        esp_http_client_set_header(c, "X-Gadget-Token", token);
    }
    /* no set_post_field here: it resets Content-Type to the form-urlencoded default
     * and the server then rejects the request as "expected multipart/form-data".
     * esp_http_client_open(c, total) already declares the body length. */

    wd_up_result_t res = WD_UP_FAILED;
    /* Assemble the multipart body in RAM before connecting. Reading the WAV from
     * the SD card while the radio transmits stalls (sdmmc_read_blocks errors) and
     * left the request half sent with the server waiting for the rest. */
    char *body = NULL;
    if (total > 0 && total <= (6 << 20)) {
        body = malloc((size_t)total);
        if (body) {
            memcpy(body, head, (size_t)hl);
            size_t rd = fread(body + hl, 1, (size_t)size, f);
            if (rd != (size_t)size) {
                ESP_LOGW(TAG, "short read: %u of %ld bytes", (unsigned)rd, size);
                free(body);
                body = NULL;
            } else {
                memcpy(body + hl + size, tail, (size_t)tl);
            }
        }
    }

    if (esp_http_client_open(c, total) == ESP_OK) {
        bool ok = false;
        size_t sent = 0;
        if (body) {
            ok = true;
            while (sent < (size_t)total) {
                size_t chunk = (size_t)total - sent;
                if (chunk > 4096) {
                    chunk = 4096;
                }
                if (esp_http_client_write(c, body + sent, (int)chunk) != (int)chunk) {
                    ok = false;
                    break;
                }
                sent += chunk;
            }
        } else {
            ok = true;
            size_t got;
            uint8_t *buf = malloc(2048);
            if (!buf) {
                ok = false;
            }
            while (ok && (got = fread(buf, 1, 2048, f)) > 0) {
                if (esp_http_client_write(c, (char *)buf, (int)got) != (int)got) {
                    ok = false;
                    break;
                }
                sent += got;
            }
            free(buf);
        }
        ESP_LOGI(TAG, "upload %s: body %u of %d bytes", name, (unsigned)sent, total);
        if (ok) {
            esp_http_client_fetch_headers(c);
            int code = esp_http_client_get_status_code(c);
            ESP_LOGI(TAG, "upload %s -> %d", name, code);
            if (code == 200 || code == 201 || code == 202) {
                wd_rec_mark_sent(name);
                res = WD_UP_OK;
            } else {
                snprintf(s_err, sizeof(s_err), "server said %d", code);
            }
        } else {
            snprintf(s_err, sizeof(s_err), "connection dropped after %u bytes", (unsigned)sent);
        }
        esp_http_client_close(c);
    } else {
        snprintf(s_err, sizeof(s_err), "cannot reach %.110s", g_settings.hermes_url);
    }
    free(body);
    esp_http_client_cleanup(c);
    fclose(f);
    memset(token, 0, sizeof(token));
    return res;
}
