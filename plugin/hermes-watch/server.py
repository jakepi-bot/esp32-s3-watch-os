"""The HTTP endpoint the watch uploads to.

Deliberately small and dependency-free: a ThreadingHTTPServer, a token check, a WAV
sanity check, and a queue. Transcription and summarising happen on a worker thread so
the watch is never kept waiting - it gets 202 as soon as the bytes are on disk.

Wire contract (fixed by the firmware):

    POST /notes/v1   multipart/form-data
                     audio           recording.wav (RIFF/WAVE)
                     device_id       e.g. watch-a1b2c3
                     recorded_at     ISO-8601, device clock
                     duration_seconds
                     header X-Gadget-Token: <token>
    GET  /health     {"status": "ok", "pending": N, "version": "..."}
"""

from __future__ import annotations

import hmac
import json
import logging
import queue
import re
import socket
import threading
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from . import pipeline, store

log = logging.getLogger("hermes-watch")

VERSION = "1.0.0"
MAX_BYTES = 16 * 1024 * 1024      # a 30 s memo is ~250 KB; this is generous, not unbounded


def parse_multipart(body: bytes, boundary: bytes) -> dict[str, tuple[str | None, bytes]]:
    """{name: (filename or None, bytes)} - enough for our own form, nothing more."""
    parts: dict[str, tuple[str | None, bytes]] = {}
    sep = b"--" + boundary
    for chunk in body.split(sep):
        if not chunk or chunk in (b"--\r\n", b"--", b"\r\n"):
            continue
        if chunk.startswith(b"\r\n"):
            chunk = chunk[2:]
        if chunk.endswith(b"\r\n"):
            chunk = chunk[:-2]
        head, _, data = chunk.partition(b"\r\n\r\n")
        text = head.decode("utf-8", "replace")
        m = re.search(r'name="([^"]+)"', text)
        if not m:
            continue
        fn = re.search(r'filename="([^"]*)"', text)
        parts[m.group(1)] = (fn.group(1) if fn else None, data)
    return parts


class _Handler(BaseHTTPRequestHandler):
    server_version = f"hermes-watch/{VERSION}"

    # keep the journal readable: one line per request, no reverse DNS
    def log_message(self, fmt: str, *args: Any) -> None:
        log.debug("%s %s", self.address_string(), fmt % args)

    @property
    def app(self) -> "WatchServer":
        return self.server.app  # type: ignore[attr-defined]

    def _json(self, code: int, payload: dict) -> None:
        body = json.dumps(payload).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:  # noqa: N802 - http.server naming
        if self.path.split("?")[0] in ("/health", "/"):
            self._json(200, {
                "status": "ok",
                "pending": len(store.pending()),
                "version": VERSION,
                "filed": self.app.filed,
            })
        else:
            self._json(404, {"error": "not found"})

    def do_POST(self) -> None:  # noqa: N802
        if self.path.split("?")[0] != "/notes/v1":
            self._json(404, {"error": "not found"})
            return
        if not hmac.compare_digest(self.headers.get("X-Gadget-Token", "").encode(),
                                   self.app.token.encode()):
            self._json(401, {"error": "unauthorized"})
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._json(400, {"error": "malformed request", "detail": "content-length"})
            return
        if length <= 0 or length > MAX_BYTES:
            self._json(413, {"error": "payload too large", "max_bytes": MAX_BYTES})
            return
        m = re.search(r"boundary=([^;]+)", self.headers.get("Content-Type", ""))
        if not m:
            self._json(400, {"error": "malformed request", "detail": "not multipart"})
            return
        body = self.rfile.read(length)
        if len(body) != length:
            self._json(400, {"error": "malformed request", "detail": "truncated"})
            return
        parts = parse_multipart(body, m.group(1).strip('"').encode())
        audio = parts.get("audio")
        if not audio or audio[1][:4] != b"RIFF" or audio[1][8:12] != b"WAVE":
            self._json(415, {"error": "unsupported audio", "detail": "not a wav"})
            return
        fields = {k: v[1].decode("utf-8", "replace").strip()
                  for k, v in parts.items() if v[0] is None}
        try:
            memo_dir = store.store_recording(audio[1], fields)
        except OSError as exc:
            self._json(507, {"error": "storage failure", "detail": str(exc)})
            return
        self.app.submit(memo_dir)
        self._json(202, {"status": "accepted", "id": memo_dir.name})


@dataclass
class WatchServer:
    """Owns the socket, the queue and the worker."""
    ctx: Any
    settings: Any
    token: str
    _httpd: ThreadingHTTPServer | None = None
    _thread: threading.Thread | None = None
    _worker: threading.Thread | None = None
    _queue: "queue.Queue[Path]" = field(default_factory=queue.Queue)
    _stop: threading.Event = field(default_factory=threading.Event)
    filed: int = 0
    last_error: str = ""
    started_at: str = ""

    # -- lifecycle ---------------------------------------------------------------
    def submit(self, memo_dir: Path) -> None:
        self._queue.put(memo_dir)

    def start(self) -> bool:
        """Bind and start serving. Returns False if the port is already served by
        another Hermes process (which is the normal case for a second session)."""
        if self._httpd is not None:
            return True
        try:
            httpd = ThreadingHTTPServer((self.settings.host, self.settings.port), _Handler)
        except OSError as exc:
            if getattr(exc, "errno", None) in (48, 98, 10048):   # already in use
                log.info("watch endpoint already served on port %s", self.settings.port)
            else:
                self.last_error = f"{type(exc).__name__}: {exc}"
                log.warning("cannot listen on %s:%s: %s", self.settings.host,
                            self.settings.port, self.last_error)
            return False
        httpd.app = self  # type: ignore[attr-defined]
        httpd.daemon_threads = True
        self._httpd = httpd
        self._stop.clear()
        self._thread = threading.Thread(target=httpd.serve_forever, name="watch-http", daemon=True)
        self._thread.start()
        self._worker = threading.Thread(target=self._work, name="watch-worker", daemon=True)
        self._worker.start()
        from datetime import datetime
        self.started_at = datetime.now().strftime("%Y-%m-%d %H:%M")
        log.info("hermes-watch listening on %s:%s", self.settings.host, self.settings.port)
        return True

    def stop(self) -> None:
        self._stop.set()
        if self._httpd is not None:
            self._httpd.shutdown()
            self._httpd.server_close()
            self._httpd = None
        self._queue.put(Path())          # wake the worker so it can exit

    def drain(self) -> None:
        """Process whatever is already queued (used by tests and `watch serve --once`)."""
        while True:
            try:
                item = self._queue.get_nowait()
            except queue.Empty:
                return
            if item and str(item):
                self._one(item)

    # -- worker ------------------------------------------------------------------
    def _work(self) -> None:
        while not self._stop.is_set():
            try:
                memo_dir = self._queue.get(timeout=1.0)
            except queue.Empty:
                continue
            if not memo_dir or not str(memo_dir):
                break
            self._one(memo_dir)

    def _one(self, memo_dir: Path) -> None:
        try:
            outcome = pipeline.process(self.ctx, self.settings, memo_dir)
            if outcome.ok:
                self.filed += 1
            else:
                self.last_error = "; ".join(outcome.problems) or "unknown failure"
        except Exception as exc:  # noqa: BLE001 - the worker must survive anything
            self.last_error = f"{type(exc).__name__}: {exc}"
            log.exception("memo failed: %s", memo_dir)

    # -- reporting ---------------------------------------------------------------
    def status(self) -> dict[str, Any]:
        return {
            "listening": self._httpd is not None,
            "address": f"{self.settings.host}:{self.settings.port}",
            "started_at": self.started_at,
            "pending": len(store.pending()),
            "filed": self.filed,
            "last_error": self.last_error,
        }


def port_free(host: str, port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind((host, port))
            return True
        except OSError:
            return False
