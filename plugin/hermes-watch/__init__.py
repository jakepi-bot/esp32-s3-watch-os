"""Hermes Watch - voice memos from the ESP32-S3 AMOLED watch.

What happens on a fresh install, in order:

1. `register(ctx)` reads the plugin's settings (all optional; defaults come from the
   Hermes install), creates the device token and starts listening on port 8766.
2. The watch posts a WAV to /notes/v1. It is written to the inbox and answered 202.
3. A worker transcribes it with Hermes's speech-to-text, asks Hermes for a short
   summary, and files a markdown note in the configured Obsidian folder.

The server also starts on the first session, so a user who never runs a CLI command
still gets working memos. Two Hermes processes never fight over the port: the second
one notices the bind failed and leaves the first to serve.
"""

from __future__ import annotations

import logging
from typing import Any

from . import cli as _cli
from . import config as _config
from . import server as _server
from . import store as _store

log = logging.getLogger("hermes-watch")

STATE: dict[str, Any] = {"ctx": None, "settings": None, "server": None}


def _settings():
    if STATE["settings"] is None and STATE["ctx"] is not None:
        STATE["settings"] = _config.load(STATE["ctx"])
    return STATE["settings"]


def endpoint() -> _server.WatchServer | None:
    """The live server, starting it if the plugin is enabled and it is not up yet."""
    if STATE["server"] is None and STATE["ctx"] is not None:
        s = _settings()
        STATE["server"] = _server.WatchServer(
            ctx=STATE["ctx"], settings=s, token=_store.token()
        )
        STATE["server"].start()
    return STATE["server"]


def _tool_status() -> dict[str, Any]:
    """Is the memo endpoint listening, where do memos go, and is anything stuck?"""
    s = _settings()
    srv = endpoint()
    return {
        "listening": bool(srv and srv.status()["listening"]),
        "address": srv.status()["address"] if srv else "",
        "pending": len(_store.pending()),
        "filed": srv.filed if srv else 0,
        "last_error": srv.last_error if srv else "",
        "memos_folder": str(s.obsidian_dir),
        "speech_to_text": s.stt_model or s.hermes_defaults.get("stt_model") or "Hermes default",
        "summary_model": s.summary_model or s.hermes_defaults.get("model") or "Hermes active model",
        "token_hint": "run `hermes watch token` to print the device token",
    }


def _tool_memos(limit: int = 10) -> dict[str, Any]:
    """The most recent memos filed from the watch, newest first."""
    s = _settings()
    notes = sorted(s.obsidian_dir.glob("*.md"), key=lambda p: p.stat().st_mtime, reverse=True)
    out = []
    for p in notes[: max(1, min(int(limit or 10), 50))]:
        try:
            text = p.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        title = next((ln[2:].strip() for ln in text.splitlines() if ln.startswith("# ")), p.stem)
        out.append({"title": title, "path": str(p)})
    return {"count": len(out), "folder": str(s.obsidian_dir), "memos": out}


def _configure(obsidian_dir: str | None = None, stt_model: str | None = None,
               summary_model: str | None = None, summary_style: str | None = None,
               port: int | None = None, **_a: Any) -> dict[str, Any]:
    """Persist the plugin's settings, then re-read them so the answer is the new truth."""
    ctx = STATE["ctx"]
    changed = {}
    for key, value in (("obsidian_dir", obsidian_dir), ("stt_model", stt_model),
                       ("summary_model", summary_model), ("summary_style", summary_style),
                       ("port", port)):
        if value is None:
            continue
        try:
            ctx.set_config(key, value)
            changed[key] = value
        except Exception as exc:  # noqa: BLE001 - a read-only config is not a crash
            return {"ok": False, "error": f"{type(exc).__name__}: {exc}", "changed": changed}
    STATE["settings"] = None
    s = _settings()
    return {"ok": True, "changed": changed, "now": _tool_status(),
            "note": "Restart the gateway or session if the endpoint is already listening."}


def _on_session_start(**_kw: Any) -> None:
    """Start the endpoint with the first real session, unless the user said not to."""
    try:
        s = _settings()
        if s is not None and s.auto_start:
            endpoint()
    except Exception as exc:  # noqa: BLE001 - never let this break a session
        log.debug("watch endpoint not started: %s", exc)


def register(ctx: Any) -> None:
    STATE["ctx"] = ctx
    STATE["settings"] = _config.load(ctx)

    ctx.register_tool(
        name="watch_status",
        toolset="watch",
        description=("Status of the watch voice-memo endpoint: whether it is listening, "
                     "the port, how many memos are waiting, where notes are filed, and "
                     "which speech-to-text and summary models are in use."),
        schema={
            "type": "object",
            "properties": {},
        },
        handler=lambda **_a: _tool_status(),
    )
    ctx.register_tool(
        name="watch_memos",
        toolset="watch",
        description=("List the most recent voice memos filed from the watch: title and "
                     "full path of each note in the user's Obsidian folder."),
        schema={
            "type": "object",
            "properties": {
                "limit": {"type": "integer", "minimum": 1, "maximum": 50,
                          "description": "How many memos to list (default 10)."},
            },
        },
        handler=lambda limit=10, **_a: _tool_memos(limit),
    )

    ctx.register_tool(
        name="watch_token",
        toolset="watch",
        description=("The device token the watch must send, and the step-by-step to enter it "
                     "on the watch. Use when the user asks how to connect the watch."),
        schema={"type": "object", "properties": {}},
        handler=lambda **_a: {"token": _store.token(),
                              "where": "watch: Settings > Hermes notes > device token"},
    )
    ctx.register_tool(
        name="watch_configure",
        toolset="watch",
        description=("Change where watch memos are saved or which models are used. Only pass "
                     "the fields the user asked to change. Empty string resets a field to the "
                     "Hermes default."),
        schema={
            "type": "object",
            "properties": {
                "obsidian_dir": {"type": "string", "description": "Folder for memo notes"},
                "stt_model": {"type": "string", "description": "Speech-to-text model, '' = Hermes default"},
                "summary_model": {"type": "string", "description": "Summary model, '' = active model"},
                "summary_style": {"type": "string", "enum": ["bullets", "prose", "actions"]},
                "port": {"type": "integer", "description": "Port the watch uploads to"},
            },
        },
        handler=_configure,
    )

    ctx.register_hook("on_session_start", _on_session_start)
    ctx.register_cli_command(
        name="watch",
        help="Watch voice memos: setup, token, serve, test, reprocess",
        setup_fn=_cli.setup_parser,
        handler_fn=_cli.handle,
    )

    # Start now too: a gateway that is already running never fires on_session_start
    # for this plugin, and the memo endpoint is the whole point of it.
    s = STATE["settings"]
    if s is not None and s.auto_start:
        try:
            endpoint()
        except Exception as exc:  # noqa: BLE001
            log.warning("watch endpoint did not start: %s", exc)
