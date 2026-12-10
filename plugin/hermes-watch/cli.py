"""`hermes watch ...` - the commands a user actually needs.

    hermes watch setup       answer three questions, done
    hermes watch status      is it listening, where are memos going
    hermes watch token       the token to type into the watch
    hermes watch serve       run in the foreground (systemd, launchd, Task Scheduler)
    hermes watch test FILE   shove a wav through the whole pipeline
    hermes watch reprocess   retry memos that failed (after fixing a model or path)
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path
from typing import Any


def _state():
    from . import STATE

    return STATE


def setup_parser(subparser: argparse.ArgumentParser) -> None:
    subs = subparser.add_subparsers(dest="watch_command")
    subs.add_parser("status", help="Is the endpoint listening, and where do memos go")
    subs.add_parser("token", help="Print the device token (type it into the watch once)")
    subs.add_parser("setup", help="Choose the memo folder and models, interactively")
    subs.add_parser("rotate-token", help="Make a new device token; the watch must be updated")

    p_serve = subs.add_parser("serve", help="Run the endpoint in the foreground")
    p_serve.add_argument("--host", default="", help="Bind address (default from config)")
    p_serve.add_argument("--port", type=int, default=0, help="Port (default from config)")

    p_test = subs.add_parser("test", help="Run one wav file through the pipeline")
    p_test.add_argument("file", help="Path to a .wav recording")

    p_re = subs.add_parser("reprocess", help="Retry memos that never reached a note")
    p_re.add_argument("--all", action="store_true", help="Also redo ones already filed")

    p_svc = subs.add_parser("service", help="Print a service file for this Hermes install")
    p_svc.add_argument("kind", nargs="?", default="systemd",
                       choices=["systemd", "launchd", "windows"], help="Which one to print")
    subparser.set_defaults(func=handle)


def _settings():
    from . import _settings as get

    return get()


def _fmt_status() -> str:
    from . import config, endpoint

    s = _settings()
    srv = endpoint()
    st = srv.status() if srv else {"listening": False, "address": f"{s.host}:{s.port}",
                                   "pending": 0, "filed": 0, "last_error": ""}
    state = "listening" if st["listening"] else "not listening"
    lines = [
        f"endpoint      : {st['address']} ({state})",
        f"memos waiting : {st.get('pending', 0)}",
        f"filed         : {st.get('filed', 0)}",
    ]
    if st.get("last_error"):
        lines.append(f"last error    : {st['last_error']}")
    lines.append("")
    lines.append(config.describe(s).rstrip())
    return "\n".join(lines)


def cmd_status(_a: argparse.Namespace) -> int:
    print(_fmt_status())
    return 0


def cmd_token(_a: argparse.Namespace) -> int:
    from . import store

    print(store.token())
    print("\nType this into the watch: Settings > Link > device token.", file=sys.stderr)
    return 0


def cmd_rotate(_a: argparse.Namespace) -> int:
    from . import store

    print(store.rotate_token())
    print("\nNew token generated. Update it on the watch, or uploads will be refused.",
          file=sys.stderr)
    return 0


def cmd_setup(_a: argparse.Namespace) -> int:
    """Interactive, three questions, sensible defaults on every one."""
    from . import config

    ctx = _state()["ctx"]
    s = _settings()
    print("Watch memos setup. Press Enter to accept each default.\n")

    def ask(prompt: str, current: str) -> str:
        print(f"{prompt}\n  [{current}]")
        try:
            got = input("> ").strip()
        except EOFError:
            got = ""
        return got or current

    obs = ask("Where should memos be saved? (a folder in your Obsidian vault)",
              str(s.obsidian_dir))
    stt = ask("Speech-to-text model (blank = use this Hermes install's setting)",
              s.stt_model or s.hermes_defaults.get("stt_model") or "")
    summ = ask("Summary model (blank = the model this Hermes is using)",
               s.summary_model or s.hermes_defaults.get("model") or "")

    if ctx is not None:
        ctx.set_config("obsidian_dir", obs)
        ctx.set_config("stt_model", stt)
        ctx.set_config("summary_model", summ)
    print("\nSaved. `hermes watch status` shows the result.")
    print("Restart the gateway (or your session) if it was already running.")
    return 0


def cmd_serve(a: argparse.Namespace) -> int:
    from . import _settings as get, endpoint
    from . import store

    s = get()
    if a.host:
        s.host = a.host
    if a.port:
        s.port = a.port
    srv = endpoint()
    if srv is None or not srv.status()["listening"]:
        print(f"Could not listen on {s.host}:{s.port}: "
              f"{srv.last_error if srv else 'plugin not registered'}", file=sys.stderr)
        return 1
    print(f"Listening on {s.host}:{s.port}. Memos go to {s.obsidian_dir}.")
    print(f"Device token: {store.token()}")
    print("Ctrl-C to stop.")
    try:
        while True:
            time.sleep(1.0)
    except KeyboardInterrupt:
        print("\nStopped.")
        srv.stop()
    return 0


def cmd_test(a: argparse.Namespace) -> int:
    from . import pipeline, store

    path = Path(a.file).expanduser()
    if not path.exists():
        print(f"No such file: {path}", file=sys.stderr)
        return 1
    if path.read_bytes()[:4] != b"RIFF":
        print("That is not a WAV file.", file=sys.stderr)
        return 1
    memo_dir = store.store_recording(path.read_bytes(), {
        "device_id": "cli-test", "recorded_at": "", "duration_seconds": "",
    })
    out = pipeline.process(_state()["ctx"], _settings(), memo_dir)
    print(json.dumps(out.as_dict(), indent=2))
    return 0 if out.ok else 1


def cmd_reprocess(a: argparse.Namespace) -> int:
    from . import pipeline

    results = pipeline.reprocess(_state()["ctx"], _settings(), only_failed=not a.all)
    if not results:
        print("Nothing to retry.")
        return 0
    for r in results:
        mark = "ok  " if r.ok else "fail"
        print(f"{mark} {r.memo_dir.name}: {r.note or '; '.join(r.problems)}")
    return 0 if all(r.ok for r in results) else 1


def cmd_service(a: argparse.Namespace) -> int:
    from . import store

    exe = "hermes"
    data = store.data_dir()
    if a.kind == "systemd":
        print(f"""[Unit]
Description=Hermes watch memo endpoint
After=network-online.target

[Service]
Type=simple
ExecStart={exe} watch serve
Restart=on-failure
RestartSec=5

[Install]
WantedBy=default.target""")
    elif a.kind == "launchd":
        print(f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>com.hermes.watch</string>
  <key>ProgramArguments</key>
  <array><string>/usr/local/bin/{exe}</string><string>watch</string><string>serve</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
</dict>
</plist>""")
    else:
        print(f"""REM Save as %APPDATA%\\Hermes\\watch-endpoint.cmd, then in Task Scheduler
REM create a task: run at logon, "hermes watch serve", restart on failure.
hermes watch serve
REM memo state lives in: {data}""")
    return 0


def handle(args: argparse.Namespace) -> int:
    cmd = getattr(args, "watch_command", None)
    if cmd == "setup":
        return cmd_setup(args)
    if cmd == "token":
        return cmd_token(args)
    if cmd == "rotate-token":
        return cmd_rotate(args)
    if cmd == "serve":
        return cmd_serve(args)
    if cmd == "test":
        return cmd_test(args)
    if cmd == "reprocess":
        return cmd_reprocess(args)
    if cmd == "service":
        return cmd_service(args)
    print(_fmt_status())
    return 0
