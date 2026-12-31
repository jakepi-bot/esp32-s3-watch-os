# Troubleshooting

## Flashing

**The browser flasher says "No compatible device found".**
Chrome or Edge on a desktop only — Firefox, Safari and every mobile browser lack Web
Serial. The watch must be plugged in *before* you press Install, and nothing else may hold
the port. If the port still does not appear, hold **BOOT** while plugging in.

**`Failed to connect to ESP32-S3: No serial data received`.**
Usually the port was busy (a serial monitor, `idf.py monitor`, another flasher) or the
cable is charge-only. Close everything holding the port and try again with `-b 460800`.

**`Permission denied: '/dev/ttyACM0'` on Linux.**
`sudo usermod -aG dialout $USER`, then log out and back in. If the port still disappears
after plugging in, `sudo systemctl stop ModemManager`.

**Windows shows no COM port.**
Install the CP210x/CH34x driver for the board revision and replug. Check Device Manager →
*Ports (COM & LPT)* for the exact number.

**A flash "succeeds" but the old firmware still runs.**
The write went to the wrong port, or the process died before verification. Flashing is only
successful when the tool prints `Hash of data verified`. Re-run and watch for it.

## The watch

**It boots to a blank or frozen screen.**
Hold the power key for ten seconds to power-cycle. If it comes back to the same state,
reflash. A partially written image is the usual cause.

**Touch feels offset vertically.**
Touch and panel coordinates are swapped by the BSP in one place; if you built from source
and changed the panel rotation, that transform has to change with it. Reflash the released
image to confirm it is not a hardware fault.

**Wi-Fi will not connect.**
2.4 GHz only — the ESP32-S3 has no 5 GHz radio. Check the SSID and password on the
keyboard (the password field is masked). The last disconnect reason is shown in
Settings: *Wrong password*, *No AP found*, *Auth expired* and *Handshake timeout* each
point at a different fix.

**Bluetooth keeps dropping.**
Wi-Fi and Bluetooth share one radio. A scan pauses advertising for a few seconds; a weak
2.4 GHz link (poor channel, microwave, many APs) makes that worse. Try a quieter channel on
the router, or turn Wi-Fi off when you are not syncing.

**iPhone notifications never arrive.**
Paired but nothing mirrored is almost always iPhone-side notification settings for the
watch, not the firmware. Also confirm the phone is not in a Focus mode that suppresses
notifications for the apps in question — iOS does not forward what it does not show.

## Voice memos

**`no Hermes endpoint set` on the Notes screen.**
Settings → Hermes notes: the address must be `http://<computer-LAN-ip>:8766`. `localhost`
never works — the watch is a different machine.

**`unauthorized` (or the note never appears) on upload.**
The token on the watch does not match Hermes Murmur's. Print it with `hermes murmur token` and
retype it. If you ran `hermes murmur rotate-token`, the watch must be updated too.

**`connection refused`.**
Nothing is listening. `hermes murmur status` — if it says *not listening*, start it with
`hermes murmur serve` or restart the gateway. A firewall on the computer may also block
port 8766; allow it on the LAN only.

**The memo uploads but no journal entry appears.**
Check `hermes murmur status` for pending clips and the journal folder. If the folder is not
the vault you expected, set it with `hermes config set plugins.hermes-murmur.vault_dir ...`.
Clips that failed are listed in status and can be retried with `hermes murmur process` after
fixing the model, key or path. Journal entries are built on the schedule (`hermes murmur
journal` builds whatever is due now).

**Speech-to-text returns nothing.**
Local whisper needs the model file downloaded on first use; a cloud provider needs its key
in `~/.hermes/.env`. `hermes murmur test some.wav` runs one file through transcription
and prints the error verbatim.

## Step counting

**It counts steps while I sit at a desk.**
Sharp knocks can pass a single threshold. The detector requires a second step inside a
0.35–1.2 s cadence window, which rejects isolated bumps — but two jolts in a row, about
half a second apart, will count as steps. There is no way to distinguish those from a slow
walk with one accelerometer.

**It under-counts on a long walk.**
Expected. The detector is tuned on a continuous 25-step walk and lands within about 10%
of a hand count there; long walks drift, and a stroll with frequent stops reads low.

## Battery

**It dies in under a day.**
Brightness first (Settings → Brightness), then Bluetooth. A screen timeout of 15 seconds
instead of 30 helps more than it sounds like it should. If the cell is the one that shipped
with the board and is a year old, capacity loss is the likeliest cause.

**Battery percentage jumps around.**
The AXP2101 reports coarse steps and the model is updated at the same cadence as the UI.
Voltage in the Power app is the more honest number.
