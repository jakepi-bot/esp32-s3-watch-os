# watch-os regression tests

Driven over the serial console, against a watch plugged into a host you can ssh to.
The tests assert on state the firmware reports or on what that host's Bluetooth adapter
sees on the air - never on a screenshot being "about right".

```bash
export WATCH_SSH_HOST=pi@192.0.2.10     # whatever machine the watch is plugged into
python3 tests/run_tests.py              # everything (~3 min)
python3 tests/run_tests.py layout bt    # by name substring
```

The host needs the watch on `/dev/ttyACM0` and `pyserial`. Copy the helper over once:

```bash
scp firmware/tests/watch_cmd.py pi@192.0.2.10:~/
```

Set `WATCH_CMD` if you keep it somewhere else; `WATCH_PORT` overrides the device and
`WATCH_SSH_PASSWORD` is only used if the remote needs sudo.

## What each test covers

| test | asserts |
|---|---|
| `layout` | settings page: no two labels overlap, nothing outside the panel, no text inside the corner radius |
| `corners` | every app keeps its content inside the rounded glass corners |
| `timezone` | the tz value sits beside the "Time zone" label, not on top of it |
| `header` | scrolled rows are clipped by the list and hidden by the header bar |
| `tap` | every clickable object is at least 44x44 px (HIG 44pt / Material 48dp) |
| `scroll` | toggling a switch rebuilds the page without resetting the scroll position |
| `face` | mounting the analog face three times still renders it (stale-hand regression) |
| `bt` | the Pi's own adapter sees `Watch-XXXX` advertising |
| `wifi` | a join that cannot succeed ends as `failed` with a readable reason |

## Firmware hooks they rely on

These exist in the console so the UI can be driven and measured without touching
the glass:

- `ui <page> dump` — walk the active view and print each object's rect, text,
  clickable flag, z-index and sibling count, then `SCROLL <y>`.
- `ui settings scroll <y>` — position the list before dumping.
- `ui face <n>` — mount a face by index (remount is the analog-face regression).
- `ui pass <ssid>` / `ui link <ssid>` — open the password / link-status page.
- `cfg bt on|off` — the same path the Bluetooth switch uses, including the rebuild.
- `bt state|on|off|pair`, `wifi status` — radio state.
- `shot [rows]` — hex dump of the framebuffer (used by `../shot.sh`).

## Environment

- `PI_PWD` is read from `~/.hermes/.env` at runtime and fed to `sudo -S` on
  stdin. Nothing is stored in the repo.
- The `bt` test stops `bluetoothd` for the duration of the scan: with it running,
  `hcitool lescan` fails with `Set scan parameters failed: Input/output error`.
- The panel is 410x502 with a ~56 px corner radius; `run_tests.py` encodes those
  numbers, so a different panel needs them updated.

## Notes for whoever adds a test

- The app view only stays open while a console session is attached, so open the
  page and dump/shot in the *same* command (`ui settings dump`), not two.
- The first console connection after a flash is often swallowed; `dump_cmd`
  retries once.
- `lv_obj_update_layout()` is required before reading geometry, and scroll ranges
  are zero until it runs.
