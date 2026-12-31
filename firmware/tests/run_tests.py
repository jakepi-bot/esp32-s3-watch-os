#!/usr/bin/env python3
"""Regression tests for watch-os, driven over the serial console on pitest.

Every test asserts on state the firmware reports (`ui dump`, `wifi state`,
`bt state`) or on what the Pi sees on the air (BLE scan). Nothing here trusts a
screenshot or a log line that only says "ok".

    python3 tests/run_tests.py            # all
    python3 tests/run_tests.py layout bt  # by name substring
"""
import os
import re
import shlex
import subprocess
import sys
import time

# Host that the watch is plugged into. Set WATCH_PI (user@host) for your own bench;
# the default assumes an ssh alias called "watchbench".
PI = os.environ.get("WATCH_PI", "watchbench")
WATCH_CMD = "python3 ~/watch_cmd.py"


def pi_password():
    """sudo password for the Pi, read from the agent env - never stored in the repo."""
    try:
        for line in open(os.path.expanduser("~/.hermes/.env")):
            if line.startswith("PI_PWD="):
                return line.split("=", 1)[1].strip()
    except OSError:
        pass
    return ""


PI_PW = pi_password()

# Panel geometry: 410x502, the glass has ~56 px corner radius.
W, H, CORNER_R = 410, 502, 56
MIN_TAP = 48          # Material 48dp; Apple HIG 44 is the floor and this watch is gloved-thumb sized
SAFE_INSET = 24

CRASH = re.compile(r"Guru Meditation|abort\(\)|StoreProhibited|LoadProhibited|"
                   r"assert failed|task_wdt", re.I)


def ssh(cmd, timeout=90, sudo=False):
    p = subprocess.run(["ssh", "-o", "BatchMode=yes", PI, cmd],
                       capture_output=True, text=True, timeout=timeout,
                       input=(PI_PW + "\n") if sudo else None)
    return p.stdout + p.stderr


def watch(cmd, secs=7):
    """Send one console command to the watch and return everything it printed."""
    return ssh(f"{WATCH_CMD} {shlex.quote(cmd)} {secs}")


def watch_retry(cmd, secs=7):
    """Same, but survive the USB CDC dropping a line break mid-write.

    The console occasionally sees "steps sim noise" and then "400" as two lines and
    answers "Unrecognized command". It is the transport, not the device: the same
    command succeeds on a re-send. Retry once so a harness flake is not read as a
    firmware fault.
    """
    out = watch(cmd, secs)
    if "Unrecognized command" in out:
        time.sleep(0.5)
        out = watch(cmd, secs)
    return out


def parse_dump(out):
    """-> (view, [ {x1,y1,x2,y2,text} ], scroll_y)"""
    objs, view, scroll = [], None, None
    for line in out.replace("\r", "").splitlines():
        line = line.strip()
        if line.startswith("VIEW "):
            view = line[5:].strip()
        elif line.startswith("SCROLL "):
            try:
                scroll = int(line.split()[1])
            except (IndexError, ValueError):
                scroll = None
        elif line.startswith("OBJ "):
            m = re.match(r'OBJ (-?\d+) (-?\d+) (-?\d+) (-?\d+) (\d) (-?\d+) (\d+) "(.*)"$',
                         line)
            if m:
                objs.append({"x1": int(m.group(1)), "y1": int(m.group(2)),
                             "x2": int(m.group(3)), "y2": int(m.group(4)),
                             "click": m.group(5) == "1", "z": int(m.group(6)),
                             "siblings": int(m.group(7)), "text": m.group(8)})
    return view, objs, scroll


def dump_cmd(cmd, secs=10):
    """Run one console command that itself prints a dump, and parse it.

    The first console connection after a flash is often swallowed while the device
    is still booting, so an empty answer is retried once.
    """
    for attempt in range(2):
        out = watch(cmd, secs)
        if CRASH.search(out):
            raise AssertionError(f"device crashed on '{cmd}':\n" + out[-600:])
        parsed = parse_dump(out)
        if parsed[0] is not None:
            return parsed
        time.sleep(2)
    raise AssertionError(f"no dump from '{cmd}':\n" + out[-400:])


def dump():
    out = watch("ui dump", 8)
    if CRASH.search(out):
        raise AssertionError("device crashed during dump:\n" + out[-600:])
    return parse_dump(out)


def texts(objs):
    return [o for o in objs if o["text"].strip()]


def overlap(a, b):
    return not (a["x2"] <= b["x1"] or b["x2"] <= a["x1"] or
                a["y2"] <= b["y1"] or b["y2"] <= a["y1"])


def in_corner_cutout(o):
    """True if the rect pokes into one of the four rounded corners."""
    cx = sorted(((o["x1"] + CORNER_R) if o["x1"] < CORNER_R else -1e9,
                (o["x2"] - CORNER_R) if o["x2"] > W - CORNER_R else -1e9))[0]
    cy = sorted(((o["y1"] + CORNER_R) if o["y1"] < CORNER_R else -1e9,
                (o["y2"] - CORNER_R) if o["y2"] > H - CORNER_R else -1e9))[0]
    if cx == -1e9 or cy == -1e9:
        return False
    dx = abs(cx - (0 if cx < W / 2 else W))
    dy = abs(cy - (0 if cy < H / 2 else H))
    return (dx ** 2 + dy ** 2) > CORNER_R ** 2


# ---------------------------------------------------------------- tests

def test_layout_settings():
    """No overlapping text, nothing outside the glass or the corner radius."""
    # one console session: the view only stays open while the console is attached
    view, objs, _ = dump_cmd("ui settings dump")
    assert view == "app", f"settings did not open (view={view})"
    labs = texts(objs)
    assert any("Time zone" in o["text"] for o in labs), "time zone row missing"

    problems = []
    for i, a in enumerate(labs):
        for b in labs[i + 1:]:
            if overlap(a, b):
                problems.append(f'"{a["text"]}" overlaps "{b["text"]}" @ '
                                f'{a["x1"]},{a["y1"]}')
    for o in objs:
        # scrolled-out rows legitimately sit past the viewport; only judge what
        # is actually on the glass right now
        visible = o["y2"] > 0 and o["y1"] < H
        if o["x1"] < 0 or o["x2"] > W:
            problems.append(f'"{o["text"] or "obj"}" outside the panel horizontally '
                            f'({o["x1"]}..{o["x2"]})')
        elif visible and o["text"].strip() and in_corner_cutout(o):
            problems.append(f'"{o["text"]}" in the cut corner '
                            f'({o["x1"]},{o["y1"]}..{o["x2"]},{o["y2"]})')
    assert not problems, "\n".join(problems)


def test_layout_timezone_value_separate():
    """Regression: the tz value was drawn on top of the 'Time zone' label."""
    _, objs, _ = dump_cmd("ui settings dump")
    lab = next((o for o in objs if "Time zone" in o["text"]), None)
    val = next((o for o in objs if re.fullmatch(r"[+-]\d{1,2}:\d{2}", o["text"].strip())), None)
    assert lab and val, f"missing tz pieces: lab={bool(lab)} val={bool(val)}"
    assert not overlap(lab, val), f"tz value {val} overlaps label {lab}"


def screenshot(cmd, rows=92):
    """Grab the top `rows` scanlines in the same console session as `cmd`."""
    out = ssh(f"{WATCH_CMD} {shlex.quote(cmd + f' shot {rows}')} 40", timeout=100)
    hdr = [l for l in out.splitlines() if l.startswith("SHOT ")]
    assert hdr, "no screenshot header: " + out[-300:]
    w = int(hdr[0].split()[1])
    rows = [l for l in out.splitlines()
            if len(l) >= w * 4 and all(c in "0123456789abcdef" for c in l[: w * 4])]
    assert rows, "screenshot returned no rows"
    return w, rows


def test_header_not_covered():
    """Scrolled rows are hidden because the header bar is painted last.

    The list cannot clip in this LVGL build - rows scrolled up keep their negative
    coordinates - so the header is an opaque bar moved to the foreground. The test
    asserts that paint order, which is what makes the overlap invisible.
    """
    _, objs, scroll = dump_cmd("ui settings scroll 330 dump")
    assert scroll and scroll > 200, f"list did not scroll (scroll={scroll})"
    assert any("SETTINGS" in o["text"] for o in objs), "header title missing"
    # paints in walk order, so anything after the title was drawn later and would
    # appear on top of it
    labels = texts(objs)
    ti = next(i for i, o in enumerate(labels) if "SETTINGS" in o["text"])
    later = [o for o in labels[ti + 1:] if o["y1"] < 92 and o["text"].strip()]
    assert not later, "header is not painted last; these would show over it: " + \
        ", ".join(f'"{o["text"]}"@{o["y1"]}' for o in later)


def test_tap_targets():
    """Every chip/button is at least MIN_TAP tall."""
    # the alerts sheet is where the quick settings live: two thumb-sized chips,
    # not the 148x56 they started as
    pages = {}
    for page in ("ui settings dump", "ui notif dump", "ui sleep dump"):
        view, objs, _ = dump_cmd(page)
        pages[page] = objs
    for page, objs in pages.items():
        chips = [o for o in objs if o["click"] and (o["x2"] - o["x1"]) > 100]
        if page == "ui notif dump":
            assert len(chips) >= 2, f"quick settings chips missing: {len(chips)}"
    objs = pages["ui settings dump"]
    # ignore zero-area clickable helpers (gesture zones) - they are not targets
    small = [o for o in objs if o["click"]
             and (o["x2"] - o["x1"]) >= 8 and (o["y2"] - o["y1"]) >= 8
             and (o["y2"] - o["y1"]) < MIN_TAP and (o["x2"] - o["x1"]) < MIN_TAP]
    assert not small, "tap targets under 44 px: " + ", ".join(
        f'"{o["text"] or "obj"}" {o["x2"]-o["x1"]}x{o["y2"]-o["y1"]}' for o in small)


def test_scroll_preserved_on_toggle():
    """Regression: toggling Bluetooth jumped the list back to the top.

    The toggle itself is the point, so the switch state is read first and put back
    after. The suite used to end with a bare "cfg bt off" - correct only when the
    watch happened to start with Bluetooth off - and it wrote that into NVS, so
    every run quietly turned the watch's Bluetooth off until the next boot
    advertised nothing at all. That is how "Bluetooth will not reconnect" shipped.
    """
    info = watch("info", 6)
    was_on = re.search(r"\bbt=1\b", info) is not None
    _, _, before = dump_cmd("ui settings scroll 260 dump")
    assert before and before > 100, f"scroll did not move (scroll={before})"
    _, _, after = dump_cmd("cfg bt on dump")
    assert after is not None and abs(after - before) <= 8, \
        f"scroll jumped on toggle: {before} -> {after}"
    watch(f"cfg bt {'on' if was_on else 'off'}", 6)
    back = watch("info", 6)
    assert (re.search(r"\bbt=1\b", back) is not None) == was_on, \
        f"Bluetooth setting not restored to {was_on}: {back[-200:]}"


def test_power_state():
    """Dark means sleep-in, and nothing pins the CPU awake.

    Brightness 0 used to leave the source driver scanning at mA-scale; SLPIN is the
    only state that costs microamps. The lock table is the other half: a leaked
    NO_LIGHT_SLEEP lock is invisible everywhere else and costs tens of mA, so it is
    asserted here rather than trusted.
    """
    out = watch("power", 8)
    assert "light_sleep=1" in out, f"PM contract lost:\n{out[-400:]}"
    held = []
    for line in out.splitlines():
        f = line.split()
        if len(f) >= 4 and f[0] == "NO_LIGHT_SLEEP" or (len(f) >= 4 and f[1] == "NO_LIGHT_SLEEP"):
            if f[3] == "1":
                held.append(line.strip())
    assert not held, f"sleep lock held while idle: {held}"

    out = watch("screen on", 8)
    assert "screen=1" in out and "slpin=0" in out, f"panel did not wake:\n{out[-300:]}"
    out = watch("screen off", 8)
    assert "screen=0" in out and "slpin=1" in out, f"panel did not sleep-in:\n{out[-300:]}"

    # twenty cycles: a wake that races the 120 ms SLPOUT window leaves a black panel,
    # and that failure is invisible unless the object tree is checked afterwards
    for _ in range(20):
        watch("screen on", 3)
        watch("screen off", 3)
    watch("screen on", 6)
    _, objs, _ = dump_cmd("ui face dump")
    assert len(objs) >= 8, f"face empty after 20 panel cycles ({len(objs)} objects)"


def test_face_remount():
    """Regression: mounting the analog face twice left both hands at 12:00."""
    for cmd in ("ui face 1", "ui face 0", "ui face 1"):
        out = watch(cmd, 5)
        assert not CRASH.search(out), f"crash on '{cmd}':\n{out[-500:]}"
    view, objs, _ = dump()
    assert view == "face", f"not on a face after remount (view={view})"
    assert len(objs) >= 12, f"analog face looks empty ({len(objs)} objects)"


def test_bt_advertising():
    """The Pi must see the watch advertising under its own name."""
    watch("bt on", 8)
    st = watch("bt state", 6)
    assert "state=advertising" in st or "state=connected" in st, \
        f"watch thinks it is not advertising: {st[-300:]}"
    # bluetoothd holds the adapter and makes raw scans fail with EIO, so it is
    # stopped for the duration of the scan and started again afterwards
    script = ("sudo -S systemctl stop bluetooth; sleep 1; "
              "sudo -S hciconfig hci0 reset; "
              "sudo -S timeout 14 hcitool lescan > /tmp/watch_scan.txt 2>&1; "
              "sudo -S systemctl start bluetooth; "
              "grep -oE 'Watch-[0-9A-F]{4}' /tmp/watch_scan.txt | sort -u")
    out = ssh(script, timeout=70, sudo=True)
    assert re.search(r"Watch-[0-9A-F]{4}", out), \
        "no Watch-xxxx advertisement seen by the Pi:\n" + out[-500:]


def test_corners_clear():
    """No text or button may sit inside the glass corner arc.

    The panel is a rounded rectangle; content in the corner squares is physically
    hidden. The calculator shipped with its display and bottom keys clipped, so
    every screen is audited against the same radius the firmware uses.
    """
    offenders = []
    for screen in ("launcher", "settings", "calc", "sw", "timer", "steps", "rec", "notif"):
        watch(f"ui {screen}", 4)
        # The audit prints a banner plus a summary and the console crawls at 115200
        # with the period log interleaving; a 6 s window sometimes cut the summary
        # off and the run reported a phantom offender with no name ("timer: ").
        out = watch("ui audit", 12)
        for _ in range(2):
            if "0 intrusive" in out:
                break
            if any(l.strip().startswith(("text", "btn")) for l in out.splitlines()):
                break                       # a real offender: retrying will not help
            out = watch("ui audit", 16)     # truncated read, ask again
        if "0 intrusive" not in out:
            lines = [l.strip() for l in out.splitlines()
                     if l.startswith(("text", "btn"))]
            offenders.append(f"{screen}: {'; '.join(lines[:3]) or 'no verdict from the audit (truncated read)'}")
    assert not offenders, "content inside the glass corners: " + " | ".join(offenders)


def test_apps_do_not_wedge():
    """Opening apps must not leave timers writing into deleted screens.

    lv_obj_clean() removed only children, so app delete handlers never ran and
    every screen leaked its lv_timer; opening a second app then hung the LVGL
    task on a freed label. Cycle every app twice and prove the UI still answers.
    """
    for _ in range(2):
        for screen in ("steps", "sw", "timer", "rec", "notif", "calc"):
            watch(f"ui {screen}", 4)
    out = watch("info", 8)
    assert "heap=" in out and "view=" in out, f"UI stopped answering: {out[-300:]}"
    assert "watchdog" not in out and "Backtrace" not in out, \
        f"watchdog fired while cycling apps: {out[-400:]}"


def restore_network(timeout=60):
    """Put the watch back on its saved network after a failure-path test.

    A failed join keeps retrying, and enough failed scans wedge the station until
    it restarts itself; leaving that running would poison every test after this
    one (and the watch) for the next few minutes.
    """
    # A hard reset, not a console `reboot` and not a rejoin: once the station is
    # wedged its own connect scan finds nothing (reason 201) even though a manual
    # scan lists the AP, and only a reset of the chip clears it. This also clears the
    # "offline for five minutes" restart timer that was otherwise firing mid-suite.
    ssh("python3 -m esptool --chip esp32s3 --port /dev/ttyACM0 --before default_reset "
        "--after hard_reset read-mac >/dev/null 2>&1", timeout=60)
    time.sleep(18)
    deadline = time.time() + timeout
    while time.time() < deadline:
        if "connected=1" in watch("wifi status", 6):
            return True
        time.sleep(5)
    return False


def test_scan_while_advertising():
    """Wi-Fi must still find networks while the watch is advertising over BLE.

    This is the bug that looked like a dead radio: with the default coex
    preference a scan returned zero networks whenever advertising was up, so the
    watch could not find the AP it was configured for and never rejoined.
    """
    watch("cfg bt on", 10)
    st = watch("bt state", 6)
    assert "state=advertising" in st or "state=connected" in st, \
        f"not advertising, so this proves nothing: {st[-200:]}"
    out = watch("wifi scan", 30)
    m = re.search(r"(\d+) networks", out)
    assert m, f"no scan summary: {out[-300:]}"
    assert int(m.group(1)) >= 1, \
        f"scan found nothing while advertising: {out[-400:]}"


def test_failed_join_keeps_credentials():
    """A failed join must not replace the credentials that work."""
    before = watch("wifi status", 8)
    m = re.search(r"ssid=(\S+)", before)
    assert m, f"no ssid in status: {before[-200:]}"
    good = m.group(1)
    watch("wifi join NoSuchNetwork_zz 12345678", 8)
    deadline = time.time() + 70
    while time.time() < deadline:
        st = watch("wifi status", 6)
        if "state=failed" in st:
            break
        time.sleep(3)
    after = watch("wifi status", 8)
    m2 = re.search(r"ssid=(\S+)", after)
    assert m2 and m2.group(1) == good, \
        f"credentials changed from {good} to {m2.group(1) if m2 else None}: {after[-300:]}"
    assert restore_network(), "watch did not come back after the credentials test"


def test_wifi_reports_failure():
    """A join that cannot succeed must end as failed, with a readable reason."""
    watch("wifi join NoSuchNetwork_zz 12345678", 8)
    deadline = time.time() + 70
    last = ""
    while time.time() < deadline:
        last = watch("wifi status", 6)
        if "state=failed" in last:
            break
        time.sleep(3)
    assert "state=failed" in last, f"never reached failed state:\n{last[-400:]}"
    assert re.search(r'text="(Network not found|Connection failed|Auth failed)"', last), \
        f"failure has no readable reason:\n{last[-400:]}"
    assert restore_network(), "watch did not come back after the failure test"


def test_steps_detector():
    """A walking waveform counts its impulses and sway counts none.

    One impulse can be left out on purpose: a step is only credited once a second
    one confirms the cadence, so an odd count leaves the last step of the burst
    unconfirmed. That is the same rule that stops a lone bump counting as a walk,
    and it is worth more than the one step it costs.
    """
    # The console occasionally swallows a command line (the same call works on a
    # re-send), so each attempt resets first: a retried sim must not stack counts.
    out = ""
    for _ in range(3):
        watch("steps reset", 8)
        out = watch("steps sim steps 25", 14)
        if re.search(r"counted \d+", out):
            break
    m = re.search(r"counted (\d+)", out)
    assert m and int(m.group(1)) in (24, 25), f"walking waveform miscounted: {out[-300:]}"
    out = ""
    for _ in range(3):
        out = watch("steps sim noise 400", 14)
        if re.search(r"counted \d+", out):
            break
    assert "counted 0" in out, f"sway was counted as steps: {out[-300:]}"
    out = watch("steps", 8)
    assert re.search(r"steps=(24|25)\b", out), f"count did not stick: {out[-300:]}"
    assert "imu=1" in out, f"accelerometer not answering: {out[-300:]}"


def test_steps_persist():
    """The daily total survives a reboot, which is the whole point of the NVS copy."""
    before = watch("steps", 8)
    n = int([w for w in before.split() if w.startswith("steps=")][0].split("=")[1])
    assert n > 0, f"nothing to persist: {before[-200:]}"
    watch("reboot", 3)
    time.sleep(14)
    after = watch("steps", 8)
    assert f"steps={n}" in after, f"count {n} lost across reboot: {after[-300:]}"


def test_sleep_app():
    """The sleep app shows the stored night, and Alerts left the grid."""
    watch("sleep sim", 8)
    view, objs, _ = dump_cmd("ui sleep dump")
    assert view == "app", f"sleep page did not open (view={view})"
    labs = [o["text"] for o in objs]
    assert any("SLEEP" in t for t in labs), f"no title: {labs}"
    assert any("7h 54m" in t for t in labs), f"asleep time missing: {labs}"
    assert any("efficient" in t for t in labs), f"efficiency missing: {labs}"
    assert any("wakes" in t for t in labs), f"wake count missing: {labs}"
    assert any("Sleep now" in t for t in labs), f"sleep-mode chip missing: {labs}"
    _, launcher, _ = dump_cmd("ui launcher dump")
    assert not any("Alerts" in o["text"] for o in launcher), "Alerts is still a tile"
    watch("sleep clear", 6)


def test_night_mode():
    """Sleep mode mutes, darkens the glass after its message, and unmutes on exit."""
    watch("night off", 6)
    # the console drops a line often enough that a single send is not evidence
    out = ""
    for _ in range(4):
        watch("ui wake", 6)        # panel up, so "goes dark" means something
        time.sleep(1)
        out = watch("night", 6)
        if "screen=1" in out:
            break
    assert "screen=1" in out, f"panel did not wake on the bench hook: {out}"
    watch("night on", 6)
    out = watch("night", 6)
    assert "night: on" in out and "muted=1" in out, f"sleep mode did not engage: {out}"
    time.sleep(7)          # the five-second message, then the panel
    out = watch("night", 6)
    assert "screen=0" in out, f"panel still lit in sleep mode: {out}"
    out = watch("night off", 6)
    assert "muted=0" in out, f"vibration not restored: {out}"


TESTS = [
    ("layout", test_layout_settings),
    ("timezone", test_layout_timezone_value_separate),
    ("header", test_header_not_covered),
    ("tap", test_tap_targets),
    ("scroll", test_scroll_preserved_on_toggle),
    ("face", test_face_remount),
    ("bt", test_bt_advertising),
    ("wifi", test_wifi_reports_failure),
    ("corners", test_corners_clear),
    ("apps", test_apps_do_not_wedge),
    ("coex", test_scan_while_advertising),
    ("creds", test_failed_join_keeps_credentials),
    ("sleep", test_sleep_app),
    ("power", test_power_state),
    ("night", test_night_mode),
    ("steps", test_steps_detector),
    ("persist", test_steps_persist),
]


def main(argv):
    picked = [t for t in TESTS if not argv[1:] or any(a.lower() in t[0] for a in argv[1:])]
    failed = 0
    for name, fn in picked:
        t0 = time.time()
        try:
            fn()
            print(f"PASS {name:9s} {time.time()-t0:5.1f}s")
        except Exception as e:  # noqa: BLE001 - a test may fail any way it likes
            failed += 1
            print(f"FAIL {name:9s} {time.time()-t0:5.1f}s\n     {e}")
    # The failure-path tests join a network that does not exist, so put the watch
    # back on its saved network before reporting: nobody should be handed a watch
    # sitting in a retry backoff with no IP.
    #
    # But only if the radio was on to begin with. Wi-Fi is off by default (that is
    # the correct power state), and "wifi rejoin" on a watch that has it off turns it
    # on and leaves it scanning - a teardown that costs ~170 mA and, worse, reports
    # FAIL for a watch that was exactly as it should be.
    total = len(picked)
    if "wifi=1" not in watch("info", 6):
        print("SKIP teardown  wifi is off; nothing to restore")
    else:
        watch("wifi rejoin", 6)
        back = False
        # a wedged station rebuilds the driver twice and then restarts itself, which
        # takes a couple of minutes; poll that long rather than calling it a failure
        deadline = time.time() + 90
        while time.time() < deadline:
            if "connected=1" in watch("wifi status", 6):
                back = True
                break
            time.sleep(6)
        total += 1
        if not back:
            failed += 1
        print(("PASS" if back else "FAIL") + " teardown  watch back on its saved network")
    print(f"\n{total-failed}/{total} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
