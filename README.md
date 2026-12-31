# Watch OS

Firmware that turns the **[Waveshare ESP32-S3-Touch-AMOLED-2.06](https://www.waveshare.com/esp32-s3-touch-amoled-2.06.htm)**
watch into a working smartwatch: an always-there clock, iPhone notifications on your
wrist, a step counter, and a press-to-record voice memo button that files your notes
into Obsidian through [Hermes Agent](https://hermes-agent.nousresearch.com).

You do not need to write code to use this. Buy the watch, flash it in your browser,
install the Hermes Murmur voice server, type a token into the watch. That is the whole setup.

![The analog clock face](docs/screenshots/analog.png)

```
     press the top button          the watch uploads           Hermes transcribes it
     ────────────────────►        over Wi-Fi / USB   ────►     and writes the note
     "call the dentist at 9"                                Memos/2026-12-10 1549 - dentist.md
```

## What you need

| | |
|---|---|
| **The watch** | [ESP32-S3-Touch-AMOLED-2.06](https://www.waveshare.com/esp32-s3-touch-amoled-2.06.htm), with the MX1.25 battery option |
| **A computer** | macOS, Windows or Linux, with Chrome or Edge for the browser flasher |
| **A USB-C data cable** | charge-only cables do not work |
| **Hermes Agent** | for the memo side only. Everything else works without it |

## 1. Flash the watch

Plug the watch in, then open the flasher:

**→ https://jakepi-bot.github.io/esp32-s3-watch-os/**

Press **Install** and pick the serial port that appeared. Chrome or Edge only —
Firefox and Safari cannot talk to the board. The first flash replaces the factory
firmware; the whole write takes about 30 seconds.

If you would rather use a terminal, or your browser cannot see the watch, the same
image flashes with `esptool` on
[all three operating systems](docs/flashing.md#command-line-flashing). That page also
covers building the firmware from source and going back to the factory firmware.

## 2. Install Hermes Murmur (the voice server)

[Hermes Murmur](https://github.com/jakepi-bot/hermes-murmur) receives the recordings
and builds your Obsidian voice journal.

```bash
hermes plugins install jakepi-bot/hermes-murmur --enable
hermes murmur status
```

`hermes murmur status` shows the endpoint, pending clips, and configured models.
Hermes Murmur picks up your Obsidian vault from Hermes automatically; to change the
vault folder, models or journal schedule:

```bash
hermes murmur setup
```

Then put the endpoint and token on the watch: **Settings → Hermes notes**, URL
`http://<your-computer>:8766/notes/v1`, and the value from `hermes murmur token`.
Details, including running the endpoint as a background service, are in
[docs/plugin.md](docs/plugin.md).

> Upgrading from the older bundled `hermes-watch` plugin? Remove it first:
> `hermes plugins remove hermes-watch`. Hermes Murmur uses the same port (8766) and
> the same `POST /notes/v1` contract, so the watch needs no firmware change.

## 3. Using the watch

| Gesture | What it does |
|---|---|
| Swipe **left / right** on the clock | Next / previous clock face |
| Swipe **up** | Open the app launcher |
| Swipe **down** on the clock | Notification list with quick settings (Vibrate, Sleep) |
| Swipe **down** inside an app | Back |
| Flick the wrist | Wake the screen (sensitivity in Settings) |
| **Top button**, short press | Wake the screen |
| **Top button** while the screen is on | Start / stop a voice memo |
| **BOOT button** (board edge) | Wake to the clock face; leave sleep mode |

The launcher has nine apps: **Sleep**, **Settings**, **Steps**, **Notes**, **Calc**,
**Stopwatch**, **Timer**, **Power**, **About**. Settings covers Wi-Fi, the link to Hermes
(**Hermes notes**), Bluetooth and phone pairing, brightness, screen timeout, vibration and
buzz strength, wake sensitivity, the clock face and the time zone.

**Sleep** shows the last night from the wrist — time asleep, efficiency, wake count and a
chart — and **Sleep mode** (from Sleep or the quick setting) turns the glass off and
mutes everything but the alarm; the BOOT button is the way out.

A memo records while the screen stays on, then waits. It uploads on the next Wi-Fi
connection or while the watch is on USB power — you do not have to keep it tethered.
The watch keeps the recordings on its SD card, so nothing is lost if it is out of
range; `hermes murmur process` re-runs anything that did not finish.

Full walkthrough with every screen: [docs/watch-ui.md](docs/watch-ui.md).

## What works, and what is still rough

Honest list, because you are about to wear it:

- **iOS notifications** work over Bluetooth (ANCS). Android has no equivalent
  notification mirroring in this firmware yet.
- **Step counting** lands within about 10% of a hand count on the walk it was tuned
  on; long walks drift. It is tuned for continuous walking, not for strolling.
- **Wrist flick to wake** is a heuristic over the accelerometer: it is tuned to ignore
  walking, which makes it miss a flick now and then, and a big arm gesture can still
  wake it. Tap or the button is always exact. Turn it more or less eager with
  **Settings → Wake sensitivity**.
- **Sleep tracking** is actigraphy (Cole–Kripke over one-minute activity epochs), not
  sleep staging; treat the numbers as a trend.
- **No OTA.** Updating means plugging in and flashing again.
- **Battery**: see [docs/power.md](docs/power.md) for the measured numbers and how to
  reproduce them on your own unit.
- **Voice memos** need Wi-Fi (2.4 GHz) and a reachable Hermes machine.

## Documentation

| | |
|---|---|
| [Flashing](docs/flashing.md) | Browser flasher, esptool on macOS / Windows / Linux, building from source, restoring the factory firmware |
| [Hermes Murmur (voice server)](docs/plugin.md) | Install, configuration, models, running as a service, what the journal looks like |
| [Watch UI](docs/watch-ui.md) | Every screen and gesture, buttons, recording and uploading |
| [Architecture](docs/architecture.md) | How the firmware is put together: tasks, services, memory, Bluetooth, audio, power |
| [Hardware](docs/hardware.md) | Board, chips, pin map, panel geometry, what the BSP does not give you |
| [Troubleshooting](docs/troubleshooting.md) | Watch will not flash, will not join Wi-Fi, memos never arrive |
| [Power](docs/power.md) | What drains the battery, why the PMU cannot report current, how to measure it |

The firmware source is in [`firmware/`](firmware), the browser flasher in
[`webflasher/`](webflasher), and the voice server is
[Hermes Murmur](https://github.com/jakepi-bot/hermes-murmur).

## License

MIT — see [LICENSE](LICENSE). The Waveshare board, the ESP-IDF and the Waveshare BSP are
covered by their own licenses. Hermes Agent is a separate project.
