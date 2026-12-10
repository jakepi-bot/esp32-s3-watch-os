"""Turning a processed memo into an Obsidian note.

The note is written once, atomically, with frontmatter Obsidian reads: created time,
source, duration, tags, and a wikilink-embeddable audio attachment. If the user
turns off keep_audio the note still records where the original was.
"""

from __future__ import annotations

import json
import os
import shutil
from datetime import datetime
from pathlib import Path

from . import store

TAGS = ["memo", "voice"]


def _when(meta: dict, fallback: Path) -> datetime:
    """Prefer the device's clock, fall back to when the file landed."""
    for key in ("recorded_at", "received_at"):
        raw = str(meta.get(key) or "")
        if not raw:
            continue
        for fmt in ("%Y-%m-%dT%H:%M:%SZ", "%Y-%m-%dT%H:%M:%S%z", "%Y-%m-%d %H:%M:%S"):
            try:
                return datetime.strptime(raw, fmt).astimezone()
            except ValueError:
                continue
        try:
            return datetime.fromisoformat(raw.replace("Z", "+00:00")).astimezone()
        except ValueError:
            pass
    return datetime.fromtimestamp(fallback.stat().st_mtime).astimezone()


def _duration(meta: dict) -> str:
    raw = str(meta.get("declared_seconds") or "").strip()
    try:
        secs = int(float(raw))
    except ValueError:
        return ""
    return f"{secs // 60}:{secs % 60:02d}" if secs >= 60 else f"{secs}s"


def attachment_name(when: datetime, memo_id: str) -> str:
    return f"{when:%Y-%m-%d %H%M} watch-{memo_id[-6:]}.wav"


def place_audio(src: Path, obsidian_dir: Path, subdir: str, when: datetime, memo_id: str, keep: bool) -> Path | None:
    """Move the recording next to the note so the vault is self-contained."""
    if not keep:
        return None
    target_dir = (obsidian_dir / subdir).resolve()
    target_dir.mkdir(parents=True, exist_ok=True)
    dst = target_dir / attachment_name(when, memo_id)
    if src.resolve() != dst:
        shutil.move(str(src), dst)
    return dst


def render(*, title: str, summary: str, transcript: str, when: datetime, meta: dict,
           audio: Path | None, obsidian_dir: Path, note_name: str) -> str:
    lines = [
        "---",
        f"created: {when.strftime('%Y-%m-%d %H:%M')}",
        f"source: watch ({meta.get('device_id') or 'esp32-s3-amoled'})",
    ]
    dur = _duration(meta)
    if dur:
        lines.append(f"duration: {dur}")
    lines.append(f"tags: [{', '.join(TAGS)}]")
    lines.append("---")
    lines.append("")
    lines.append(f"# {title}")
    lines.append("")
    if summary.strip():
        lines.append(summary.strip())
        lines.append("")
    if audio is not None:
        try:
            rel = audio.relative_to(obsidian_dir.resolve())
        except ValueError:
            rel = audio
        lines.append(f"![[{rel.as_posix()}]]")
        lines.append("")
    lines.append("## Transcript")
    lines.append("")
    lines.append(transcript.strip() or "_No speech was recognised._")
    lines.append("")
    return "\n".join(lines)


def write_note(settings, memo_dir: Path, meta: dict, title: str, summary: str,
               transcript: str, audio_src: Path) -> Path:
    """Write the note and move the audio. Returns the note path."""
    settings.obsidian_dir.mkdir(parents=True, exist_ok=True)
    when = _when(meta, audio_src)
    taken = {p.name for p in settings.obsidian_dir.glob("*.md")}
    name = store.note_filename(when, title, taken)
    audio = place_audio(audio_src, settings.obsidian_dir, settings.attachment_subdir,
                        when, str(meta.get("id", memo_dir.name)), settings.keep_audio)
    body = render(title=title, summary=summary, transcript=transcript, when=when, meta=meta,
                  audio=audio, obsidian_dir=settings.obsidian_dir, note_name=name)
    target = settings.obsidian_dir / name
    tmp = target.with_suffix(".md.tmp")
    tmp.write_text(body, encoding="utf-8")
    os.replace(tmp, target)
    return target


def dump_meta(memo_dir: Path) -> dict:
    try:
        return json.loads((memo_dir / "meta.json").read_text())
    except (OSError, ValueError):
        return {}
