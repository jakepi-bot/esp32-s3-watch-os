# Architecture

ESP-IDF application on the ESP32-S3R8: one UI task, one service per job, and a hard rule
that nothing blocking happens in the LVGL task.

```
                      ┌──────────────────────────── main task (LVGL, 60 fps) ─┐
                      │ ui.c: faces, launcher, apps, gestures, corner audit   │
                      └───────▲───────────────▲──────────────▲────────────────┘
        lv_async_call / timers│               │              │
   ┌──────────────────────────┴───┐  ┌────────┴──────┐  ┌────┴──────────────┐
   │ svc_rec   record + upload    │  │ svc_steps     │  │ svc_alarm         │
   │ svc_audio I2S + codecs       │  │ svc_ancs BLE  │  │ svc_time RTC/NTP  │
   └──────────────┬───────────────┘  └───────┬───────┘  └────────┬──────────┘
                  │                          │                   │
   ┌──────────────┴──────────────────────────┴───────────────────┴──────────┐
   │ watch_drivers: AXP2101, PCF85063, QMI8658, FT6146, motor, panel        │
   └───────────────────────────────────────────────────────────────────────┘
```

## Boot order (`main.c`)

1. NVS, then `watch_drivers_init()` — I2C bus, PMU, RTC, IMU, motor.
2. `bsp_display_start()` — panel, touch, LVGL. Brightness comes back to the stored value.
3. Settings load from NVS, RTC clock is read into the time service.
4. SD card mount (lazy; recording mounts it on demand if this failed).
5. Services start: connectivity (Wi-Fi and BLE), steps, alarm, time sync.
6. The clock face appears. Everything else is built on demand when a view opens.

## Threads

| Task | Priority | Stack | Job |
|---|---|---|---|
| `main` (LVGL) | 1 | 6 KB | UI, gestures, app pages, rendering |
| `rec` | 5 | 4 KB | I2S capture → ADPCM → SD card |
| `recsync` | 4 | 12 KB | Multipart POST to Hermes |
| `wifi_scan` | 3 | 4 KB | Network scans, off the UI thread |
| `steps` | 3 | 4 KB | IMU reads, step detector, motion wake, sleep epoch feed |
| `sntp` | 3 | 4 KB | NTP when Wi-Fi is up |

ANCS runs on the NimBLE host task. Nothing that allocates or blocks for more than a few
milliseconds runs in the LVGL task: pages are built through `lv_async_call()` so that a
tap handler never builds a screen underneath itself.

## UI (`ui.c`)

One screen, several views. Every view is a full-screen container; `hide_all()` hides the
face, the launcher and the open app. Opening an app deletes the previous page
asynchronously — building the next page synchronously inside its own event left timers
pointing at deleted labels, which wedged the UI.

The panel is 410×502 with roughly 56 px rounded glass corners. Interactive content stays
inside an inset rectangle, and `ui audit` walks the live object tree checking that no
clickable or textual object sits inside a corner radius. `tests/run_tests.py corners`
drives the audit across every app; it is the reason "just move it 4 px" is a testable
claim rather than a screenshot argument.

## Audio and recording (`svc_audio.c`, `svc_rec.c`)

One I2S port, two channels:

- **Capture**: ES7210 over TDM, 4 slots, 16 kHz — dual microphones.
- **Playback**: ES8311, standard stereo, 16 kHz.

Each direction has its own `audio_codec_data_if_t`. Sharing one makes the codec library
reconfigure the other handle whenever the mic opens with four TDM slots, and the stereo
TX channel cannot do that. Playback's channel is initialised lazily, on first use, so a
recording never touches it.

Recording writes mono 16-bit PCM, compresses to IMA ADPCM (~8 KB/s, 16:1 vs float), and
saves `rec-YYYYMMDD-HHMMSS.wav` on the SD card. Upload streams the file as
`multipart/form-data` to `POST /notes/v1` with `X-Gadget-Token`; a health check against
`GET /health` proves the endpoint before the watch claims success. Files stay on the card
after upload, so a memo is never lost to a failed transfer.

## Steps (`svc_steps.c`)

The IMU is polled at 40 Hz. A step is an excursion above a dynamic threshold: the gravity
baseline is a 6.4 s moving average (1/256 at 40 Hz), the peak of each excursion is held
until the signal falls back, and a candidate only counts once a second candidate lands
inside a 0.35–1.2 s cadence band. Thresholds: 330 mg from rest, 240 mg once walking.

That structure exists because of measurements, not theory — a 400 ms baseline rode the
step instead of removing gravity, and single-sample crossing missed most steps. Daily and
7-day history live in NVS.

The same task drives two more things from the same samples: **motion wake** (see Power)
and the **sleep tracker** (`svc_sleep.c`), which accumulates activity into one-minute
epochs and scores them with Cole–Kripke actigraphy. The task samples at 40 Hz while the
screen is lit and 20 Hz while it is dark; the sample is only processed when the sensor
value changed, so a 21 Hz sensor polled at 40 Hz does not double-count.

## Notifications (`svc_ancs.c`)

NimBLE peripheral with the ANCS client: the watch is a peripheral to iOS and a client of
the ANCS service on the same connection. Secure connections, bonded peers, and persistent
advertising with backoff (500 ms interval after two minutes unlinked) to keep the radio
quiet. Incoming notifications are parsed, stored, and shown in Alerts; dismissing on the
watch issues the ANCS action so the phone clears it too.

## Connectivity (`svc_conn.c`)

Wi-Fi and BLE share the radio, so the service choreographs them: BLE advertising pauses
during scans and joins, `ESP_COEX_PREFER_WIFI` is set while Wi-Fi is active, and the
station restarts only after five minutes offline so a failure stays visible instead of
flapping. The last disconnect reason is kept and shown in Settings.

## Power (`main.c`, `pwr_log.c`)

- `esp_pm_configure()` with dynamic frequency scaling 80–240 MHz and **automatic light
  sleep**; the main loop runs at 150 ms with the screen lit and 500 ms dark, the IMU
  sampling drops to 20 Hz dark, and the BLE link parameters follow the panel
  (`svc_ancs.c` asks for a long interval and latency while the screen is dark, short
  while it is lit).
- Bluetooth modem sleep is **on** (`BT_CTRL_MODEM_SLEEP`, mode 1, main-XTAL low-power
  clock) — off, the controller held `APB_FREQ_MAX` for as long as it was initialised.
- Screen-off is real: LVGL's refresh timer pauses, the touch indev timers pause, and
  `SLPIN (0x10)` goes to the panel; waking sends `SLPOUT (0x11)` and ramps brightness.
- Wake sources: touch, the power key, the BOOT button, and **motion wake** — the
  touch-INT and BOOT pins are latched by falling-edge GPIO interrupts so a short tap is
  never missed. Motion wake follows InfiniTime's raise detector: the last 200 ms window
  must be gravity alone (low variance on all axes) and the gravity vector must have
  turned at least the configured angle since the last quiet window. Walking never leaves
  a quiet window, so no step-counter gate is involved. Settings → Wake sensitivity sets
  the angle in degrees.
- Sleep mode (`svc_night.c`) ignores touch and motion, mutes the motor, and leaves the
  chain awake only for the alarm; BOOT is the only exit.
- Slow advertising after two minutes unlinked removes the largest idle current draw.
- `pwr_log.c` keeps the per-minute battery trace (voltage, screen, radio, sleep duty) that
  `power`, `pwrlog` and `pwrsum` read over the console — the battery is measured by
  voltage slope, because the PMU has no current ADC.

## Memory

| Region | Use |
|---|---|
| Internal SRAM | UI, services, I2S DMA descriptors, radio buffers |
| PSRAM (8 MB octal) | LVGL draw buffers, SD card buffers, diagnostic buffers |
| Flash 32 MB | 16 MB factory app slot, 16 MB SPIFFS storage |

Internal RAM is the scarce resource: the I2S DMA pool is internal-only, and a static 4 KB
debug array was enough to make every recording fail with `i2s_alloc_dma_desc`. Diagnostic
buffers are allocated in PSRAM on demand and freed when switched off.

## Partitions

| Name | Offset | Size | Use |
|---|---|---|---|
| nvs | 0x9000 | 24 KB | settings, step history, bonds |
| otadata | 0xf000 | 8 KB | boot selection |
| phy_init | 0x11000 | 4 KB | RF calibration |
| factory | 0x20000 | 16 MB | application |
| storage | 0x1020000 | 16 MB | SPIFFS |

## The console

`console.c` gives the bench a way to drive the watch with no fingers: `ui <app>`,
`ui dump`, `ui audit`, `wifi ...`, `bt ...`, `steps ...`, `rec ...`, `pwr`, `notify ...`.
It is compiled in on purpose — every regression test in `tests/` uses it, and it is the
only way to assert on state instead of on a photograph. It is reachable over USB serial
only.
