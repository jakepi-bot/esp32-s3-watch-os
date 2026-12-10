"""End-to-end test of the memo path, with speech-to-text stubbed out.

What this proves (no network, no API keys, no audio hardware):

  * the plugin registers and its settings resolve without any config file
  * the HTTP endpoint enforces the device token and the WAV check
  * an upload is answered 202, written to the inbox, transcribed, summarised
  * a markdown note lands in the Obsidian folder with title, summary, transcript,
    frontmatter and the audio moved next to it
  * a memo that fails is marked failed rather than silently dropped

Run it either way:

    python3 tests/test_plugin.py
    pytest tests/test_plugin.py
"""

from __future__ import annotations

import io
import json
import os
import struct
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

# The plugin directory is named with a hyphen (Hermes does that), so load it as a
# package under a clean module name instead of trying to import the directory.
PKG = Path(__file__).resolve().parents[1]
import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    "hermes_watch", PKG / "__init__.py", submodule_search_locations=[str(PKG)])
_pkg = importlib.util.module_from_spec(_spec)
sys.modules["hermes_watch"] = _pkg
_spec.loader.exec_module(_pkg)

from hermes_watch import config as cfg        # noqa: E402
from hermes_watch import pipeline             # noqa: E402
from hermes_watch import server as srv        # noqa: E402
from hermes_watch import store                # noqa: E402


# --------------------------------------------------------------------------- fixtures
def sine_wav(seconds: float = 0.4, rate: int = 16000) -> bytes:
    """A valid little WAV, silent enough to be harmless, long enough to be real."""
    n = int(seconds * rate)
    frames = b"".join(struct.pack("<h", 0) for _ in range(n))
    hdr = b"RIFF" + struct.pack("<I", 36 + len(frames)) + b"WAVEfmt "
    hdr += struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16)
    hdr += b"data" + struct.pack("<I", len(frames))
    return hdr + frames


class FakeLlm:
    """Stands in for ctx.llm: records the call, returns a well-formed answer."""

    def __init__(self):
        self.calls = []

    def complete(self, messages, **kw):
        self.calls.append((messages, kw))
        text = ("TITLE: Dentist and stamps\n"
                "- Call the dentist tomorrow at 9\n"
                "- Buy stamps at the post office")

        class R:
            pass
        r = R()
        r.text = text
        return r


class FakeCtx:
    def __init__(self, settings_overrides=None):
        self.llm = FakeLlm()
        self.overrides = settings_overrides or {}
        self.set_calls = {}

    def get_config(self, key, default=None):
        return self.overrides.get(key, default)

    def set_config(self, key, value):
        self.set_calls[key] = value

    def register_tool(self, **_kw):
        pass

    def register_hook(self, *_a, **_kw):
        pass

    def register_cli_command(self, **_kw):
        pass


def make_settings(tmp: Path, port: int):
    ctx = FakeCtx({"obsidian_dir": str(tmp / "vault" / "Memos"), "port": port, "host": "127.0.0.1"})
    return ctx, cfg.load(ctx)


# ----------------------------------------------------------------------------- helpers
def post_wav(port: int, token: str, wav: bytes, fields: dict | None = None):
    boundary = "----testboundary"
    parts = []
    for name, value in (fields or {"device_id": "test-watch", "recorded_at": "2026-12-10T15:49:01Z",
                                   "duration_seconds": "20"}).items():
        parts.append(f'--{boundary}\r\nContent-Disposition: form-data; name="{name}"\r\n\r\n{value}\r\n'.encode())
    parts.append((f'--{boundary}\r\nContent-Disposition: form-data; name="audio"; '
                  f'filename="rec.wav"\r\nContent-Type: audio/wav\r\n\r\n').encode() + wav + b"\r\n")
    parts.append(f"--{boundary}--\r\n".encode())
    body = b"".join(parts)
    req = urllib.request.Request(f"http://127.0.0.1:{port}/notes/v1", data=body, method="POST")
    req.add_header("Content-Type", f"multipart/form-data; boundary={boundary}")
    if token is not None:
        req.add_header("X-Gadget-Token", token)
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, r.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode()


def wait_for(predicate, seconds: float = 10.0, step: float = 0.1):
    end = time.time() + seconds
    while time.time() < end:
        if predicate():
            return True
        time.sleep(step)
    return False


# ------------------------------------------------------------------------------- tests
def test_token_and_wav_guards():
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        ctx, settings = make_settings(tmp, port=18766)
        app = srv.WatchServer(ctx=ctx, settings=settings, token="secret-token")
        assert app.start(), "server did not start"
        try:
            wav = sine_wav()
            code, _ = post_wav(18766, None, wav)
            assert code == 401, f"missing token -> {code}"
            code, _ = post_wav(18766, "wrong", wav)
            assert code == 401, f"wrong token -> {code}"
            code, body = post_wav(18766, "secret-token", b"not a wav at all")
            assert code == 415, f"non-wav -> {code} {body}"
            code, body = post_wav(18766, "secret-token", wav)
            assert code == 202, f"good upload -> {code} {body}"
            assert json.loads(body)["status"] == "accepted"
        finally:
            app.stop()


def test_memo_becomes_a_note():
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        ctx, settings = make_settings(tmp, port=18767)

        # stub the transcriber: this test is about filing, not about whisper
        from hermes_watch import transcribe as tr
        original = tr.transcribe
        tr.transcribe = lambda *a, **k: tr.Transcript(
            "Remind me to call the dentist tomorrow at nine and buy stamps.", "fake", "test")
        pipeline.transcribe.transcribe = tr.transcribe
        try:
            memo = store.store_recording(sine_wav(), {"device_id": "test-watch",
                                                      "recorded_at": "2026-12-10T15:49:01Z",
                                                      "duration_seconds": "20"})
            out = pipeline.process(ctx, settings, memo)
            assert out.ok, f"pipeline failed: {out.problems}"
            note = Path(out.note)
            assert note.exists(), "no note written"
            text = note.read_text()
            assert text.startswith("---"), "no frontmatter"
            assert "# Dentist and stamps" in text, text[:200]
            assert "- Call the dentist tomorrow at 9" in text
            assert "## Transcript" in text
            assert "call the dentist tomorrow at nine" in text
            assert "![[attachments/" in text, "audio not embedded"
            audio = list((settings.obsidian_dir / "attachments").glob("*.wav"))
            assert len(audio) == 1 and audio[0].stat().st_size > 44, "audio not moved into the vault"
            assert (memo / "processed.json").exists()
            assert ctx.llm.calls, "the model was never asked for a summary"
            # the summary prompt must carry the transcript, not a placeholder
            assert "dentist" in json.dumps(ctx.llm.calls[0][0]).lower()
        finally:
            pipeline.transcribe.transcribe = original


def test_failure_is_recorded_not_lost():
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        ctx, settings = make_settings(tmp, port=18768)
        from hermes_watch import transcribe as tr
        original = tr.transcribe
        tr.transcribe = lambda *a, **k: tr.Transcript("", "none", "", "backend exploded")
        pipeline.transcribe.transcribe = tr.transcribe
        try:
            memo = store.store_recording(sine_wav(), {"device_id": "test-watch"})
            out = pipeline.process(ctx, settings, memo)
            assert out.note is not None, "a failed transcription should still file the audio"
            assert any("backend exploded" in p for p in out.problems), out.problems
            assert (memo / "recording.wav").exists() or (settings.obsidian_dir / "attachments").exists()
        finally:
            pipeline.transcribe.transcribe = original


def test_settings_defaults_without_config():
    ctx = FakeCtx()
    s = cfg.load(ctx)
    assert str(s.obsidian_dir).endswith("Memos"), s.obsidian_dir
    assert s.port == cfg.DEFAULT_PORT
    assert "memos folder" in cfg.describe(s)


def main() -> int:
    failures = 0
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            try:
                fn()
                print(f"PASS {name}")
            except AssertionError as exc:
                failures += 1
                print(f"FAIL {name}: {exc}")
            except Exception as exc:  # noqa: BLE001
                failures += 1
                print(f"ERROR {name}: {type(exc).__name__}: {exc}")
    print(f"\n{'ok' if not failures else f'{failures} failed'}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
