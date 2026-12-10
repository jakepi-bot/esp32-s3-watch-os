"""On-disk state: the device token, the inbox and the finished notes.

Layout under the plugin data directory:

    token                 the shared secret the watch sends as X-Gadget-Token
    inbox/<id>/recording.wav
    inbox/<id>/meta.json          what the watch said about the recording
    inbox/<id>/processed.json     written when the memo is filed (or failed.json)
    inbox/<id>/transcript.txt     plain transcript, handy for reprocessing

Nothing here is per-user-identifying beyond the device id the firmware reports.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import secrets
from datetime import datetime, timezone
from pathlib import Path


def data_dir() -> Path:
    """Plugin data directory that survives updates; falls back to ~/.hermes."""
    try:
        from plugins.plugin_storage import plugin_data_dir  # type: ignore

        base = Path(plugin_data_dir("hermes-watch"))
    except Exception:  # noqa: BLE001 - older Hermes, or a named agent
        base = Path(os.path.expanduser("~/.hermes")) / "watch-memos"
    base.mkdir(parents=True, exist_ok=True)
    return base


def token_path() -> Path:
    return data_dir() / "token"


def inbox_dir() -> Path:
    d = data_dir() / "inbox"
    d.mkdir(parents=True, exist_ok=True)
    return d


def token() -> str:
    """The device token, generated once on first use.

    A token is generated rather than required so that installing the plugin is the
    whole setup: the user reads it with `hermes watch token` and types it into the
    watch once.
    """
    p = token_path()
    try:
        t = p.read_text().strip()
        if t:
            return t
    except OSError:
        pass
    t = secrets.token_urlsafe(24)
    p.write_text(t + "\n")
    try:
        os.chmod(p, 0o600)
    except OSError:
        pass
    return t


def rotate_token() -> str:
    p = token_path()
    t = secrets.token_urlsafe(24)
    p.write_text(t + "\n")
    try:
        os.chmod(p, 0o600)
    except OSError:
        pass
    return t


def new_memo_id() -> str:
    now = datetime.now(timezone.utc)
    return f"{now:%Y%m%dT%H%M%S}-{secrets.token_hex(3)}"


def store_recording(audio: bytes, fields: dict[str, str]) -> Path:
    """Write a recording durably and return its directory. Atomic-ish: the meta file
    lands last, and a directory without meta.json is treated as incomplete."""
    rid = new_memo_id()
    d = inbox_dir() / rid
    d.mkdir(parents=True, exist_ok=False)
    wav = d / "recording.wav"
    with open(wav, "wb") as f:
        f.write(audio)
        f.flush()
        os.fsync(f.fileno())
    meta = {
        "id": rid,
        "device_id": fields.get("device_id", ""),
        "recorded_at": fields.get("recorded_at", ""),
        "declared_seconds": fields.get("duration_seconds", ""),
        "received_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "bytes": len(audio),
        "sha256": hashlib.sha256(audio).hexdigest(),
    }
    tmp = d / ".meta.json.tmp"
    tmp.write_text(json.dumps(meta, indent=1))
    os.replace(tmp, d / "meta.json")
    return d


def pending() -> list[Path]:
    """Memo directories that have audio and no verdict yet, oldest first."""
    out = []
    for d in sorted(inbox_dir().iterdir()):
        if not d.is_dir():
            continue
        if (d / "processed.json").exists() or (d / "failed.json").exists():
            continue
        if (d / "recording.wav").exists() and (d / "meta.json").exists():
            out.append(d)
    return out


def mark(d: Path, name: str, payload: dict) -> None:
    tmp = d / f".{name}.tmp"
    tmp.write_text(json.dumps(payload, indent=1))
    os.replace(tmp, d / name)


def slug(text: str, limit: int = 60) -> str:
    s = re.sub(r"[^\w\s-]", "", text, flags=re.UNICODE).strip()
    s = re.sub(r"[\s_-]+", "-", s).strip("-")
    return s[:limit].strip("-") or "memo"


def note_filename(when: datetime, title: str, taken: set[str] | None = None) -> str:
    """`2026-12-10 1549 - short title.md`, de-duplicated in the folder."""
    stamp = when.strftime("%Y-%m-%d %H%M")
    base = f"{stamp} - {slug(title)}"
    name = f"{base}.md"
    n = 2
    taken = taken or set()
    while name in taken:
        name = f"{base} ({n}).md"
        n += 1
    return name
