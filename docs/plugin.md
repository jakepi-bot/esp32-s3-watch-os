# The voice server — Hermes Murmur

The watch no longer bundles its own server plugin. Recordings are received by
**[Hermes Murmur](https://github.com/jakepi-bot/hermes-murmur)**, a Hermes plugin that
transcribes them with the speech-to-text your Hermes already has and writes an
Obsidian voice journal (daily entries, then weekly/monthly/yearly rollups).

The upload contract on the watch side is unchanged: `POST /notes/v1`, multipart WAV,
`X-Gadget-Token` header, port `8766`.

## Install

```bash
hermes plugins install jakepi-bot/hermes-murmur --enable
hermes murmur status
```

Restart the gateway if it was already running (`hermes gateway restart`).

## Migration from the old bundled plugin

The old `hermes-watch` plugin that used to live in this repo's `plugin/hermes-watch/`
is retired — it used the same port (8766) and would clash with Hermes Murmur.

```bash
hermes plugins remove hermes-watch
hermes plugins install jakepi-bot/hermes-murmur --enable
hermes murmur status
```

Then point the watch (Settings → Hermes notes) at
`http://<your-computer>:8766/notes/v1` with the token from `hermes murmur token`.
The old tag in git history still has the retired plugin if you need a reference.

## Setup

Everything has a working default derived from your Hermes install:

```bash
hermes murmur setup      # interactive: vault folder, models, schedules
hermes murmur status     # endpoint, pending clips, journal counts
hermes murmur token      # the token to type into the watch
```

On the watch: **Settings → Hermes notes**, address `http://<your-computer>:8766`
(use the LAN address, not `localhost`), then the token.

## Configuration

All keys live under `plugins.hermes-murmur.` in `config.yaml`:

```bash
hermes config set plugins.hermes-murmur.vault_dir ~/obsidian/Voice Journal
```

| Key | Default | What it does |
|---|---|---|
| `vault_dir` | your Obsidian vault + `Voice Journal` | Journal root folder |
| `stt_model` | *(Hermes default)* | Speech-to-text model |
| `journal_model` | *(active model)* | Model that writes journal entries |
| `timezone` | host local | IANA timezone for day/week/month boundaries |
| `daily_time` | `23:30` | When the day closes (HH:MM local) |
| `weekly_day` | `sun` | Day the week closes |
| `weekly_time` | `23:45` | Time the week closes |
| `auto_summaries` | `true` | Write weekly/monthly/yearly rollups |
| `keep_audio_days` | `3` | Days to keep WAV files (transcripts are kept) |
| `voice_tone` | empty | Optional style sample for the first-person voice |
| `port` | `8766` | Upload port |
| `host` | `0.0.0.0` | Bind address |
| `stt_language` | empty | Optional language hint |

## Upload contract (unchanged)

```http
POST /notes/v1
Content-Type: multipart/form-data
X-Gadget-Token: <token>

audio             recording.wav (16 kHz mono RIFF/WAVE, up to 16 MB)
device_id         e.g. ticlisten or watch-a1b2c3
recorded_at       ISO-8601, device clock
duration_seconds  integer seconds
kind              optional, ignored
```

Responses: `202`, `401` bad token, `415` not a WAV, `413` too large.
`GET /health` returns `{"status":"ok","pending":N,...}`.

## Running the endpoint as a service

```bash
hermes murmur service systemd > ~/.config/systemd/user/hermes-murmur.service
systemctl --user daemon-reload
systemctl --user enable --now hermes-murmur
```

`hermes murmur service launchd` and `hermes murmur service windows` print the
equivalents.

## Commands

| Command | What it does |
|---|---|
| `hermes murmur status` | Listening?, port, pending clips, settings |
| `hermes murmur token` | Print the device token |
| `hermes murmur rotate-token` | New token; update the watch afterwards |
| `hermes murmur setup` | Interactive setup |
| `hermes murmur serve` | Foreground server (for systemd/launchd/Task Scheduler) |
| `hermes murmur process` | Transcribe clips waiting in the inbox |
| `hermes murmur journal` | Build whatever is due now |
| `hermes murmur journal --date D` | Regenerate one local date and its rollups |
| `hermes murmur journal --rebuild` | Regenerate all dailies and rollups |
| `hermes murmur test FILE.wav` | Push one WAV through transcription |

## Security and privacy

- The **device token** is generated on first start, stored `0600` in the plugin's data
  directory, and compared in constant time.
- The endpoint accepts only `POST /notes/v1` with a RIFF/WAVE body under 16 MB.
- **Audio goes to your configured speech-to-text provider.** With local faster-whisper
  that is your machine; with a cloud provider that is that provider.
- Nothing is uploaded anywhere else. The journal is plain files in your vault.

## Tests

The Hermes Murmur repo has its own test suite (`python3 -m unittest discover -s tests`);
see [hermes-murmur](https://github.com/jakepi-bot/hermes-murmur).
