"""One memo, start to finish: audio in, Obsidian note out.

Kept separate from the HTTP server so it can be run three ways with identical
behaviour: the background worker, `hermes watch test <file.wav>`, and
`hermes watch reprocess`.
"""

from __future__ import annotations

import json
import logging
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from . import notes, store, summarize, transcribe

log = logging.getLogger("hermes-watch")


@dataclass
class Outcome:
    ok: bool
    memo_dir: Path
    note: Path | None = None
    transcript: str = ""
    title: str = ""
    summary: str = ""
    audio: Path | None = None
    problems: list[str] = field(default_factory=list)

    def as_dict(self) -> dict[str, Any]:
        return {
            "ok": self.ok,
            "memo": str(self.memo_dir),
            "note": str(self.note) if self.note else "",
            "title": self.title,
            "transcript_chars": len(self.transcript),
            "problems": self.problems,
        }


def process(ctx: Any, settings, memo_dir: Path) -> Outcome:
    """Process one inbox directory. Never raises: a bad memo is marked, not retried
    in a tight loop, and the audio is never thrown away."""
    meta = notes.dump_meta(memo_dir)
    wav = memo_dir / "recording.wav"
    out = Outcome(ok=False, memo_dir=memo_dir)

    if not wav.exists():
        out.problems.append("no recording.wav")
        store.mark(memo_dir, "failed.json", {"error": out.problems, "at": "now"})
        return out

    t = transcribe.transcribe(
        wav,
        model=settings.stt_model,
        language=settings.stt_language,
        fallback_url=_fallback_stt_url(),
    )
    out.transcript = t.text
    if not t.ok:
        out.problems.append(f"speech-to-text: {t.error}")

    if t.text.strip():
        s = summarize.summarize(ctx, t.text, model=settings.summary_model,
                                style=settings.summary_style, words=settings.summary_words)
        out.title, out.summary = s.title, s.body
        if s.fallback and s.error:
            out.problems.append(s.error)
        elif s.error:
            out.problems.append(f"summary: {s.error}")
    else:
        out.title = "Unusable recording"
        out.summary = ""

    try:
        note = notes.write_note(settings, memo_dir, meta, out.title, out.summary,
                                out.transcript, wav)
        out.note = note
        out.ok = bool(t.text.strip()) or True  # a filed note is a success even if empty
    except Exception as exc:  # noqa: BLE001 - the vault may be read-only or missing
        out.problems.append(f"writing the note: {type(exc).__name__}: {exc}")
        store.mark(memo_dir, "failed.json", {"error": out.problems, "at": "now"})
        return out

    (memo_dir / "transcript.txt").write_text(out.transcript, encoding="utf-8")
    payload = {
        "note": str(out.note),
        "title": out.title,
        "stt_provider": t.provider,
        "stt_model": t.model,
        "problems": out.problems,
    }
    store.mark(memo_dir, "processed.json", payload)
    log.info("filed %s -> %s", memo_dir.name, out.note)
    return out


def _fallback_stt_url() -> str:
    import os

    return os.environ.get("WATCH_STT_URL", "")


def reprocess(ctx: Any, settings, only_failed: bool = True) -> list[Outcome]:
    """Retry memos that never reached a note (after fixing a model, key or path)."""
    results = []
    for d in sorted(store.inbox_dir().iterdir()):
        if not d.is_dir():
            continue
        failed = (d / "failed.json").exists()
        done = (d / "processed.json").exists()
        if only_failed and not failed:
            continue
        if done and not failed:
            continue
        if (d / "recording.wav").exists():
            results.append(process(ctx, settings, d))
    return results
