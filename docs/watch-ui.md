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

## Waking the screen

The screen times out after the **Screen timeout** in Settings (and apps never time out
sooner than 30 s, so reading a page is not interrupted). While dark, any of these lights
it again:

- **Tap the glass.**
- **Flick the wrist** as if glancing at the watch. This is judged from the accelerometer,
  not from a tap, and **Settings → Wake sensitivity** sets how large a wrist rotation has
  to be before it wakes — higher is more sensitive. Walking is ignored on purpose, but
  it is the least predictable way to wake: the button and a tap are exact, the wrist
  flick is a heuristic and occasionally misses or fires on a large arm movement.
- **A press of either physical button** — the power key on the top edge, or the BOOT
  button on the board edge.

A tap or wrist flick returns you to whatever was on screen when it went dark; it does not
jump back to the clock. The BOOT button wakes to the clock face.

## The button

One button, on the top edge. It is the watch's AXP2101 power key, not a normal GPIO.

| When | What happens |
|---|---|
| Screen off | Wakes the screen |
| Screen on, on the clock | Starts recording a voice memo |
| Recording | Stops the recording |
| Alarm ringing | Dismisses the alarm |
| Sleep mode | Ignored — the power key does not wake the watch in sleep mode |

The second button is the small **BOOT** button on the board edge (GPIO0). It wakes the
screen to the clock face, dismisses a ringing alarm, and is the only way out of sleep
mode.

Held while plugging in, the BOOT button puts the board into download mode, which is what
the flasher uses.

## Clock faces

Three, cycled by swiping left or right:

1. **Digital** — big time, date, steps, and a small dot at the top when notifications
   are waiting.
2. **Info** — time plus battery, Wi-Fi, Bluetooth and step details.
3. **Minimal** — time and date only, for battery life.

Pick the one you want as the default in **Settings → Watch face**. Swiping only changes it
for the moment; the choice in Settings is what the watch returns to.

## The launcher

Swipe up from the clock. Nine tiles, three by three. **Alerts** has left the grid: a swipe
down from any clock face opens it.

| App | What it does |
|---|---|
| **Sleep** | Last night's estimate from the wrist: time asleep, efficiency, the in-bed span, wake count and minutes awake, and a bar chart of the night. **Sleep now** enters sleep mode. |
| **Settings** | Wi-Fi (networks, off switch), the link to Hermes, Bluetooth and phone pairing, time zone; brightness, screen timeout, vibration and buzz strength, wake sensitivity, clock face and seconds on the face. |
| **Steps** | Today's count, the week's history, and the goal. |
| **Notes** | The voice recorder: record, list, upload. |
| **Calc** | Four-function calculator with a scrollable expression. |
| **Stopwatch** | Start/stop, lap, reset. |
| **Timer** | Set a countdown; it rings with haptics even if the screen sleeps. |
| **Power** | Battery percentage, voltage, charge state, temperature. |
| **About** | Firmware version, build time, MAC address, free memory, uptime. |

## Alerts and quick settings

Swipe down from any clock face. Above the notifications are two quick settings:

- **Vibrate** — turns the haptics on or off without opening anything; the chip greys out
  when vibrate is off.
- **Sleep** — enters sleep mode (see below).

Alerts are mirrored from your iPhone over Bluetooth, newest first. Swipe a row to dismiss
it. Tap to read the whole thing.

## Sleep tracking and sleep mode

Wear the watch to bed. The accelerometer records activity and one minute at a time is
scored asleep or awake with Cole–Kripke actigraphy; **Sleep** shows the last night. This
is a movement estimate, not medical-grade staging, and it only learns something on a night
the watch was worn all the way through.

**Sleep mode** is for the nightstand or for sleeping: the glass goes dark, taps and wrist
motion are ignored, and every vibration is muted except a ringing alarm — which still
fires and ends the night. Enter it from the **Sleep** quick setting or **Sleep → Sleep
now**; press the **BOOT** button on the board edge to leave it. It is not persisted: a
reboot is also a wake-up.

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

- **address**: `http://<your-computer-LAN-ip>:8766` — your computer's LAN address (example) and the Hermes Murmur port
- **token**: the string `hermes murmur token` prints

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
