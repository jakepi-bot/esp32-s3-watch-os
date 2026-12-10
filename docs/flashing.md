# Flashing the watch

Three ways, easiest first. All of them need the watch on a **USB data cable** — a
charge-only cable powers the board but carries no data.

- [Browser flasher](#browser-flasher) — no installs, Chrome or Edge
- [Command line](#command-line-flashing) — `esptool` on macOS, Windows and Linux
- [Building from source](#building-from-source) — your own build, plus the merged image

## Browser flasher

1. Open **https://jakepi-bot.github.io/esp32-s3-watch-os/** in Chrome or Edge on a desktop.
2. Plug the watch in. A serial port appears: `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem*`
   on macOS, `COM3`-style on Windows.
3. Press **Install**, pick the port, confirm the erase.

The page writes one merged image at offset 0 — bootloader, partition table and
application in a single pass. It takes about 30 seconds at 921600 baud.

If the port does not appear, hold **BOOT** while plugging the board in and try again.
Close any serial monitor first; only one program can hold the port.

## Command line flashing

Install esptool once:

```bash
python3 -m pip install 'esptool>=4.7'
```

Download the release image from
[Releases](https://github.com/jakepi-bot/esp32-s3-watch-os/releases) — `watch-os-merged.bin` —
and write it. The commands are the same everywhere except the port name:

**macOS**

```bash
esptool.py --chip esp32s3 -p /dev/cu.usbmodem101 -b 921600 \
  write_flash 0x0 watch-os-merged.bin
```

**Linux**

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 \
  write_flash 0x0 watch-os-merged.bin
```

On Linux, if the port is refused, add yourself to the serial group once:
`sudo usermod -aG dialout $USER`, then log out and back in. On the same machine the
ModemManager daemon can also grab the port; `sudo systemctl stop ModemManager` fixes it
for the duration of the flash.

**Windows**

```powershell
esptool.py --chip esp32s3 -p COM5 -b 921600 write_flash 0x0 watch-os-merged.bin
```

Check the port in Device Manager under *Ports (COM & LPT)*. If there is no such entry,
install the CP210x or CH34x driver for your board revision and replug.

`-b 921600` is a flash-time speed only; drop to `-b 460800` if the write fails part way.
The merged image is written at `0x0`; do not split it into parts.

## Building from source

You need **ESP-IDF v5.5.x** (the LTS line; v6 changes APIs this firmware uses) and
roughly 2 GB of disk for the toolchain.

```bash
git clone https://github.com/jakepi-bot/esp32-s3-watch-os
cd esp32-s3-watch-os/firmware
. $HOME/esp-idf/export.sh          # Windows: %USERPROFILE%\esp\esp-idf\export.bat
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

The Waveshare BSP, LVGL and the panel driver are fetched by the component manager on the
first build (`dependencies.lock` pins the versions).

To reproduce the single-image flasher from your own build:

```bash
cd build
esptool.py --chip esp32s3 merge_bin -o watch-os-merged.bin \
  --flash_mode dio --flash_freq 80m --flash_size 32MB \
  0x0    bootloader/bootloader.bin \
  0x8000 partition_table/partition-table.bin \
  0xf000 ota_data_initial.bin \
  0x20000 watch_os.bin
```

The offsets match `partitions.csv`; the flash settings match `sdkconfig`.

## Going back to the factory firmware

The stock image is the one Waveshare ships with the board. Dump it **before** your first
flash if you think you will want it, because the watch has no way to download it back:

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 \
  read_flash 0x0 0x2000000 watch-stock-backup.bin
```

Note the stub flasher is required for a full 32 MB read — `--no-stub` silently stops at
16 MB. To restore, write the backup the same way you would write the merged image:

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 write_flash 0x0 watch-stock-backup.bin
```
