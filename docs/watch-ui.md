# Using the watch

Everything below is done with a finger or the single button. There is no companion app.

## Gestures

| Gesture | Where | What it does |
|---|---|---|
| Swipe **left** | Clock | Next clock face |
| Swipe **right** | Clock | Previous clock face |
| Swipe **up** | Clock | Open the launcher |
| Swipe **down** | Clock | Open Alerts (notifications) |
| Swipe **down** | Launcher | Back to the clock |
| Swipe **down** | Any app | Back |
| Tap | Anywhere | Press the thing you tapped |

Swipes need some distance — roughly a fifth of the screen — so that a tap never gets
mistaken for a swipe.

## The button

One button, on the top edge. It is the watch's AXP2101 power key, not a normal GPIO.

| When | What happens |
|---|---|
| Screen off | Wakes the screen |
| Screen on, on the clock | Starts recording a voice memo |
| Recording | Stops the recording |
| Alarm ringing | Dismisses the alarm |
| Held while plugging in | The board starts in download mode, for flashing |

## Clock faces

Three, cycled by swiping left or right:

1. **Digital** — big time, date, steps, and a small dot at the top when notifications
   are waiting.
2. **Info** — time plus battery, Wi-Fi, Bluetooth and step details.
3. **Minimal** — time and date only, for battery life.

Pick the one you want as the default in **Settings → Watch face**. Swiping only changes it
for the moment; the choice in Settings is what the watch returns to.

## The launcher

Swipe up from the clock. Nine tiles, three by three:

| App | What it does |
|---|---|
| **Alerts** | Notifications mirrored from your iPhone over Bluetooth, newest first. Swipe a row to dismiss it. Tap to read the whole thing. |
| **Settings** | Wi-Fi, the link to Hermes, Bluetooth, time zone, brightness, clock face, and a restart option. |
| **Steps** | Today's count, the week's history, and the goal. |
| **Notes** | The voice recorder: record, list, upload. |
| **Calc** | Four-function calculator with a scrollable expression. |
| **Stopwatch** | Start/stop, lap, reset. |
| **Timer** | Set a countdown; it rings with haptics even if the screen sleeps. |
| **Power** | Battery percentage, voltage, charge state, temperature. |
| **About** | Firmware version, build time, MAC address, free memory, uptime. |

## Recording a memo

1. Press the top button while the clock is showing, or open **Notes** and tap **Record**.
2. The status line says `recording`. Speak. The watch keeps recording while the screen
   is on; a memo is capped so the card never fills.
3. Press the button again, or tap **Stop**.

The memo is written to the SD card immediately. It uploads when the watch has Wi-Fi and
a configured link — either the moment you stop recording, or from **Notes → Sync** when
you are back in range. `uploaded 2 of 3` is the progress; `nothing to upload` means
everything is already delivered.

**Settings → Hermes notes** is where the upload address and token go:

- **address**: `http://192.168.1.50:8766` — your computer's LAN address (example) and the plugin's port
- **token**: the string `hermes watch token` prints

## Notifications (iPhone)

1. **Settings → Bluetooth**. The watch advertises as a BLE device.
2. On the iPhone: *Settings → Bluetooth*, pick the watch, accept the pairing request.
3. If the watch was paired before: **Settings → Pair phone** re-opens pairing.
4. In the phone's notification settings for the watch, allow notifications.

iOS delivers notifications over ANCS — the watch never sees your mail, only the
notifications the phone chooses to forward. Dismissing on the watch dismisses on the
phone. Reconnects are automatic once paired; if the watch has been off for a long time,
open **Settings → Bluetooth** and tap **Reconnect**.

## Wi-Fi

**Settings → Wi-Fi**: pick a network, type the password on the on-screen keyboard.
2.4 GHz only — the ESP32-S3 has no 5 GHz radio. The watch remembers the network and
rejoins on its own. **Settings → Wi-Fi** also has an off switch, which saves battery
when you are not syncing.

Wi-Fi and Bluetooth share one radio. While the watch is scanning for networks it pauses
advertising, so notifications can lag by a few seconds during a scan; that is expected.

## Power and charging

- The battery is the MX1.25 cell that ships with the board. Charge over USB-C.
- **Power** shows the percentage, the cell voltage and whether it is charging.
- Brightness is the single biggest battery lever: **Settings → Brightness**.
- With Bluetooth on and default brightness, expect around a day and a half. Turning
  Bluetooth off, or using the minimal face, roughly doubles it.
- The watch keeps time across a battery pull — the RTC has its own cell.
