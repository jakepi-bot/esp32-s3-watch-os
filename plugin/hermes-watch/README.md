# hermes-watch

Hermes plugin for the [Watch OS](../..) firmware: receives voice memos from the
ESP32-S3 AMOLED watch, transcribes them with Hermes's speech-to-text, summarises them with
your model, and files a markdown note in your Obsidian vault.

```bash
hermes plugins install jakepi-bot/esp32-s3-watch-os/plugin/hermes-watch --enable
hermes watch status
hermes watch token
```

Every setting has a default taken from your Hermes install (vault location, speech-to-text
model, summary model), so nothing needs configuring before the first memo. Full
documentation: **[docs/plugin.md](../../docs/plugin.md)**.

Tests: `python3 tests/test_plugin.py` — no network, no keys, no hardware.
