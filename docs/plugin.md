# The Hermes plugin

`plugin/hermes-watch` receives the watch's voice memos, transcribes them with the
speech-to-text your Hermes already has, asks your model for a short summary, and files
a markdown note in an Obsidian folder you choose.

## Install

```bash
hermes plugins install jakepi-bot/esp32-s3-watch-os/plugin/hermes-watch --enable
hermes watch status
```

If your Hermes cannot install from a subdirectory, clone and drop it in place:

```bash
git clone https://github.com/jakepi-bot/esp32-s3-watch-os.git ~/src/watch-os
cp -r ~/src/watch-os/plugin/hermes-watch ~/.hermes/plugins/
hermes plugins enable hermes-watch
```

Either way, restart the gateway if it was already running (`hermes gateway restart`).

## Setup

Everything has a working default, so setup is optional. Three things are worth knowing:

```bash
hermes watch status      # endpoint, memos folder, models in use
hermes watch token       # the token to type into the watch
hermes watch setup       # change the folder and the models
```

The default memo folder is your Obsidian vault if one is found (`~/obsidian`,
`~/Obsidian`, `~/Documents/Obsidian`), otherwise `~/Memos`. Memos land in a `Memos`
subfolder of it, with audio in `Memos/attachments/`.

On the watch: **Settings → Hermes notes**, then enter the machine's address and the token. The
address is `http://<your-computer>:8766` — use the LAN address, not `localhost`, because
the watch is a different device on the network.

If your Hermes install runs with plugin isolation in `host` mode, `hermes watch ...` is
not wired into the CLI; ask the agent instead ("set up my watch memos") — the plugin
exposes `watch_status`, `watch_memos`, `watch_token` and `watch_configure` tools for
exactly this.

## Configuration

All keys live under `plugins.hermes-watch.` in `config.yaml`:

```bash
hermes config set plugins.hermes-watch.obsidian_dir ~/obsidian/Memos
hermes config set plugins.hermes-watch.summary_model gpt-5-mini
```

| Key | Default | What it does |
|---|---|---|
| `obsidian_dir` | your vault + `/Memos` | Where the notes are written |
| `attachment_subdir` | `attachments` | Subfolder for the WAV files, relative to `obsidian_dir` |
| `stt_model` | *(Hermes default)* | Speech-to-text model. Empty means "whatever this Hermes uses", e.g. `stt.local.model` |
| `stt_language` | *auto* | Force a language, e.g. `en` |
| `summary_model` | *(active model)* | Model for the summary. Empty uses the model Hermes is running |
| `summary_style` | `bullets` | `bullets`, `prose` or `actions` |
| `summary_words` | `90` | Soft cap on the summary length |
| `port` | `8766` | Port the watch uploads to |
| `host` | `0.0.0.0` | Bind address. Set `127.0.0.1` only if you proxy through something |
| `auto_start` | `true` | Start the endpoint with the first session |
| `keep_audio` | `true` | Move the WAV into the vault next to the note |

### About model names

Speech-to-text uses Hermes's own transcription path, so `stt_model` is a *provider*
model name (`base`, `small`, `whisper-1`, `whisper-large-v3`, …) and the provider is
whatever your install already resolves. Leave it empty and you inherit that.

The summary goes through `ctx.llm`, which runs on your active provider with your
credentials. A `summary_model` override only takes effect if you granted this plugin the
model-override capability; if it is refused, the plugin says so in the note's log and
falls back to the active model rather than failing.

If your Hermes has no speech-to-text at all, point the plugin at an OpenAI-compatible
endpoint instead:

```bash
export WATCH_STT_URL=https://api.openai.com/v1/audio/transcriptions
export WATCH_STT_API_KEY=sk-...        # in ~/.hermes/.env, not in config.yaml
```

## What a note looks like

```markdown
---
created: 2026-12-10 15:49
source: watch (watch-a1b2c3)
duration: 20s
tags: [memo, voice]
---

# Dentist and stamps

- Call the dentist tomorrow at 9
- Buy stamps at the post office

![[attachments/2026-12-10 1549 watch-9f2c11.wav]]

## Transcript

Remind me to call the dentist tomorrow at nine and buy stamps.
```

The transcript is the model's output verbatim; the summary is the one place the LLM
paraphrases. Numbers, names and dates are kept as spoken — the prompt asks for that
explicitly.

## Running the endpoint as a service

The endpoint starts with your first Hermes session, which stops when Hermes does. To
have it always listening, run it under your init system:

```bash
hermes watch service systemd   > ~/.config/systemd/user/watch-memos.service
systemctl --user daemon-reload
systemctl --user enable --now watch-memos
```

`hermes watch service launchd` and `hermes watch service windows` print the equivalents.
Only one process can serve the port: if Hermes is already listening, a second `serve`
exits quietly and leaves the first one working.

## Commands

| Command | What it does |
|---|---|
| `hermes watch status` | Listening?, port, queue depth, folder, models |
| `hermes watch token` | Print the device token |
| `hermes watch rotate-token` | New token; update the watch afterwards |
| `hermes watch setup` | Interactive: folder, STT model, summary model |
| `hermes watch serve` | Foreground server (for systemd/launchd/Task Scheduler) |
| `hermes watch test FILE.wav` | Push a file through the whole pipeline |
| `hermes watch reprocess` | Retry memos that failed after you fix a model or path |

## Security and privacy

- The **device token** is generated on first start, stored `0600` in the plugin's data
  directory, and compared in constant time. Rotate it with `hermes watch rotate-token`.
- The endpoint accepts only `POST /notes/v1` with a RIFF/WAVE body under 16 MB. Anything
  else is refused before it touches the disk.
- **Audio goes to your configured speech-to-text provider.** With local faster-whisper
  that is your machine. With a cloud provider that is that provider — the same
  trade-off as sending a voice message in chat.
- The summary prompt carries the transcript, not your Hermes memory or session.
- Nothing is uploaded anywhere else. The notes are plain files in your vault.

## Tests

```bash
python3 tests/test_plugin.py     # or: pytest tests/test_plugin.py
```

Four tests, no network: token and WAV guards over real HTTP, a full memo-to-note run with
the transcriber stubbed, a failure that must still file the audio, and settings defaults
when there is no config at all. `tests/live_check.py` is the maintainer's manual check
against a real speech file and a real STT backend.
