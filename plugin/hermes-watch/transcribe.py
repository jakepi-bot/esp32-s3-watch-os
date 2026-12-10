"""Speech-to-text for watch memos.

Two paths, in order:

1. Hermes's own transcriber (``speech.transcription.transcriber.transcribe_audio``).
   This is what voice notes in chat use, so it honours whatever the user configured:
   local faster-whisper, Groq, OpenAI, Mistral, xAI, ElevenLabs. The plugin asks
   Hermes to do the work instead of re-implementing provider plumbing.
2. An OpenAI-compatible ``/audio/transcriptions`` endpoint, if the user set one,
   for installs where Hermes has no STT configured at all.

Neither path stores or forwards audio anywhere the user did not already configure.
"""

from __future__ import annotations

import os
import urllib.request
import uuid
from dataclasses import dataclass
from pathlib import Path


@dataclass
class Transcript:
    text: str
    provider: str
    model: str
    error: str = ""

    @property
    def ok(self) -> bool:
        return bool(self.text) and not self.error


def _from_hermes(path: Path, model: str) -> Transcript:
    from speech.transcription.transcriber import transcribe_audio  # type: ignore

    result = transcribe_audio(str(path), model or None, source="watch-memo")
    if not isinstance(result, dict):
        return Transcript("", "hermes", model, "transcriber returned no dict")
    if result.get("success"):
        return Transcript(
            (result.get("transcript") or "").strip(),
            str(result.get("provider") or "hermes"),
            str(result.get("model") or model or ""),
        )
    return Transcript("", "hermes", model, str(result.get("error") or "transcription failed"))


def _from_openai_compatible(path: Path, url: str, model: str, api_key: str, language: str) -> Transcript:
    """Minimal multipart upload. Kept dependency-free on purpose: the plugin should
    install with no pip step."""
    boundary = f"----watch{uuid.uuid4().hex}"
    parts: list[bytes] = []
    for name, value in (("model", model), ("language", language)):
        if not value:
            continue
        parts.append(
            f'--{boundary}\r\nContent-Disposition: form-data; name="{name}"\r\n\r\n{value}\r\n'.encode()
        )
    audio = path.read_bytes()
    parts.append(
        (
            f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{path.name}"\r\n'
            "Content-Type: audio/wav\r\n\r\n"
        ).encode()
        + audio
        + b"\r\n"
    )
    parts.append(f"--{boundary}--\r\n".encode())
    body = b"".join(parts)
    req = urllib.request.Request(url, data=body, method="POST")
    req.add_header("Content-Type", f"multipart/form-data; boundary={boundary}")
    if api_key:
        req.add_header("Authorization", f"Bearer {api_key}")
    try:
        with urllib.request.urlopen(req, timeout=180) as r:
            import json

            payload = json.loads(r.read().decode("utf-8", "replace"))
        return Transcript(str(payload.get("text", "")).strip(), "openai-compatible", model)
    except Exception as exc:  # noqa: BLE001 - surface the reason, never crash the worker
        return Transcript("", "openai-compatible", model, f"{type(exc).__name__}: {exc}")


def transcribe(path: Path, model: str = "", language: str = "", fallback_url: str = "") -> Transcript:
    errors: list[str] = []
    try:
        t = _from_hermes(path, model)
        if t.ok:
            return t
        errors.append(f"hermes: {t.error}")
    except Exception as exc:  # noqa: BLE001 - Hermes may not expose the module (other version)
        errors.append(f"hermes: {type(exc).__name__}: {exc}")

    if fallback_url:
        key = os.environ.get("WATCH_STT_API_KEY", "")
        t = _from_openai_compatible(path, fallback_url, model or "whisper-1", key, language)
        if t.ok:
            return t
        errors.append(f"endpoint: {t.error}")

    return Transcript("", "none", model, " | ".join(errors) or "no speech-to-text backend")
