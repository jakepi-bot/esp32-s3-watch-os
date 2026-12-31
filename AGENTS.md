# AGENTS.md — esp32-s3-watch-os

Firmware turning the Waveshare ESP32-S3-Touch-AMOLED-2.06 watch into a
smartwatch: LVGL clock faces, iPhone notifications over ANCS, step counter,
sleep/wrist wake, and press-to-record voice memos uploaded to Hermes Murmur and
filed into Obsidian.

**Repo class: Public.** ESP-IDF (ESP32-S3), LVGL; browser flasher in
`webflasher/` published to GitHub Pages.

## Commands

```bash
# Install ESP-IDF for ESP32-S3, then in a fresh shell with IDF exported:
. $IDF_PATH/export.sh          # if PYTHONPATH leaks another venv, unset it first
idf.py set-target esp32s3      # once per clean build dir
idf.py build
idf.py -p /dev/ttyACM0 flash monitor

# Merged single image for the web flasher (offsets/output per docs/flashing.md)
esptool.py --chip esp32s3 merge_bin -o webflasher/watch-os-merged.bin   --flash_mode dio --flash_freq 80m --flash_size 32MB   0x0 bootloader/bootloader.bin 0x8000 partition_table/partition-table.bin   0xf000 ota_data_initial.bin 0x20000 <app>.bin
```

There is no hosted unit-test suite in this repo; device behaviour is verified
on a bench watch (see `docs/`), not by `idf.py build`.

## Project structure

- `firmware/` — ESP-IDF project (`main/` apps + services, `components/`,
  `managed_components/`, `sdkconfig*`, `partitions.csv`)
- `firmware/README.md` — firmware-specific notes
- `webflasher/` — browser flasher site + `manifest.json` (version) + merged bin
- `docs/` — `flashing.md`, `architecture.md`, `watch-ui.md`, `plugin.md`,
  `power.md`, `hardware.md`, `troubleshooting.md`, screenshots
- `plugin/hermes-watch` was retired; voice uploads go to **Hermes Murmur**
  (`POST /notes/v1`, port 8766, `X-Gadget-Token`)

## Testing / verification

- Build succeeds cleanly with the repo's `sdkconfig`; flashing on device and
  exercising the UI, notifications, sleep tracking, upload and pairing flows
  must be done on hardware.
- Before publishing a webflasher change: flash from the live Pages site and
  confirm manifest version + merged bin sha256 match the repo (Pages root is
  `webflasher/`, so URLs are `/manifest.json` and `/watch-os-merged.bin`).
- `.github/workflows/pages.yml` deploys Pages on pushes to `main` that touch
  the webflasher (or any push); check the run succeeds after pushing.

## Conventions

- C/SDL/LVGL style follows existing `main/` files; keep services split
  (`svc_*`, `app_*`) and avoid blocking the UI task.
- Version: bump the release version string / `webflasher/manifest.json`,
  rebuild the merged image, tag `vX.Y.Z`, GitHub release attaching
  `webflasher/watch-os-merged.bin`.
- Device upload contract stays compatible with Hermes Murmur and TicListen:
  multipart WAV (`audio`), `device_id`, `recorded_at`, `duration_seconds`,
  `kind`, header `X-Gadget-Token`.
- Never bake Wi-Fi credentials or tokens in firmware — settings live in NVS,
  entered on the watch (or via the settings UI); merged-image flash erases NVS
  so the user re-enters them.

## Git workflow

- `main` is the source of truth; run `git status --short` and
  `git log @{u}..HEAD`; never force-push; release identity
  `jakepi-bot <jakepi-bot@users.noreply.github.com>`.

## Boundaries

- ✅ Always: build after firmware changes; rebuild `webflasher/watch-os-merged.bin`
  from the exact commit you tag; verify the Pages deploy after pushing;
  keep README/docs screenshots accurate.
- ⚠️ Ask first: changing partitioning/flash layout, sdkconfig defaults,
  watch UI gestures, notification/ANCS handling, or dropping the Murmur
  upload contract.
- 🚫 Never: commit real Wi-Fi SSIDs/passwords, device tokens, personal
  hostnames/IPs, private keys, or `firmware/build/` outputs; never reintroduce
  the retired bundled server plugin.

## Gotchas

- A merged image flashed at 0x0 wipes NVS — Wi-Fi and the Murmur token must be
  re-entered.
- `esptool.py merge_bin` needs bootloader/partition/boot_app0 images from the
  same build; don't reuse stale images after changing partitions.
- ESP-IDF's dependency check can trip over an unrelated active Python
  environment via `PYTHONPATH`; run with a clean environment.
- `docs/flashing.md` documents per-OS ports and a stock-firmware backup first.
