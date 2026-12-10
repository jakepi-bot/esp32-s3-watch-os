#!/usr/bin/env python3
"""Verify the watch's upload body without a watch.

The device builds its multipart request in C and sends it over a flaky radio, which
makes "the bytes are wrong" and "the link dropped" indistinguishable. This compiles
the firmware's own builder on the host, compares its output against the body shape
required by watch-inbox/docs/CONTRACT.md, and then POSTs that exact body to a real
watch-inbox instance to confirm the service accepts it.

    python3 tests/test_multipart.py            # all checks
    python3 tests/test_multipart.py -v         # show every check

Stdlib only. No pytest, no network beyond 127.0.0.1.
"""
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SERVER = ROOT.parent / "watch-inbox" / "server.py"
BOUNDARY = "----watchboundary7f3a"
TOKEN = "test-token-not-the-real-one"

failures = []
checks = 0


def check(name, ok, detail=""):
    global checks
    checks += 1
    if ok:
        if "-v" in sys.argv:
            print(f"  ok   {name}")
    else:
        print(f"  FAIL {name}{(': ' + detail) if detail else ''}")
        failures.append(name)


def mono_wav(seconds=1, rate=16000, freq=440):
    n = int(seconds * rate)
    frames = bytearray()
    for i in range(n):
        frames += struct.pack("<h", int(12000 * __import__("math").sin(2 * 3.1415926 * freq * i / rate)))
    fmt = struct.pack("<HHIIHH", 1, 1, rate, rate * 2, 2, 16)
    return (b"RIFF" + struct.pack("<I", 36 + len(frames)) + b"WAVE"
            + b"fmt " + struct.pack("<I", len(fmt)) + fmt
            + b"data" + struct.pack("<I", len(frames)) + bytes(frames))


def build_harness(tmp):
    exe = tmp / "mp_harness"
    src = [HERE / "mp_harness.c", ROOT / "main" / "rec_multipart.c"]
    r = subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-O2", "-o", str(exe),
                        *[str(s) for s in src]], capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stderr)
        raise SystemExit("harness did not compile")
    check("harness compiles", True)
    return exe


def expected_body(device_id, recorded_at, secs, filename, audio):
    """The body shape CONTRACT.md asks for, written out independently of the C code."""
    b = BOUNDARY.encode()
    parts = []
    for name, value in (("device_id", device_id),
                        ("recorded_at", recorded_at),
                        ("duration_seconds", str(secs))):
        parts.append(b"--" + b + b"\r\n"
                     b'Content-Disposition: form-data; name="' + name.encode() + b'"\r\n\r\n'
                     + value.encode() + b"\r\n")
    parts.append(b"--" + b + b"\r\n"
                 b'Content-Disposition: form-data; name="audio"; filename="' + filename.encode() + b'"\r\n'
                 b"Content-Type: audio/wav\r\n\r\n")
    parts.append(audio)
    parts.append(b"\r\n--" + b + b"--\r\n")
    return b"".join(parts)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def start_server(tmp, port):
    env = dict(os.environ, WATCH_INBOX_TOKEN=TOKEN)
    proc = subprocess.Popen(
        [sys.executable, str(SERVER), "--host", "127.0.0.1", "--port", str(port),
         "--inbox", str(tmp / "inbox"), "--vault", str(tmp / "vault"),
         "--no-transcribe", "--retry-delay", "1"],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    for _ in range(100):
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=1) as r:
                if r.status == 200:
                    return proc
        except Exception:
            time.sleep(0.1)
    proc.kill()
    raise SystemExit("ingest service did not come up")


def post(port, body, token: str | None = TOKEN, ctype=None):
    headers = {
        "Content-Type": ctype or f"multipart/form-data; boundary={BOUNDARY}",
        "Content-Length": str(len(body)),
    }
    if token is not None:
        headers["X-Gadget-Token"] = token
    req = urllib.request.Request(f"http://127.0.0.1:{port}/notes/v1", data=body,
                                 headers=headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def main():
    tmp = Path(tempfile.mkdtemp(prefix="mp-test-"))
    exe = build_harness(tmp)

    audio = mono_wav()
    (tmp / "a.wav").write_bytes(audio)

    cases = [
        ("watch-amoled", "2026-12-06T04:12:00Z", 1, "rec-0001.wav"),
        ("watch-3a44", "2026-12-31T23:59:59Z", 3600, "rec-20261206-041200.wav"),
    ]

    bodies = []
    for device_id, recorded_at, secs, filename in cases:
        out = tmp / "body.bin"
        r = subprocess.run([str(exe), device_id, recorded_at, str(secs), filename,
                            str(tmp / "a.wav"), str(out)], capture_output=True, text=True)
        check(f"harness runs for {filename}", r.returncode == 0, r.stderr.strip())
        got = out.read_bytes()
        want = expected_body(device_id, recorded_at, secs, filename, audio)
        check(f"bytes match the contract for {filename}", got == want,
              f"{len(got)} vs {len(want)} bytes")
        # the declared length has to agree with what is sent, or the server waits
        if b"head=" in r.stderr.encode():
            total = int(r.stderr.split("total=")[1].split()[0])
            check(f"declared length equals file size for {filename}", total == len(got),
                  f"{total} vs {len(got)}")
        bodies.append((filename, got))

    port = free_port()
    proc = start_server(tmp, port)
    try:
        for filename, body in bodies:
            code, text = post(port, body)
            check(f"accepted with 202 for {filename}", code == 202, f"{code} {text[:120]}")
            check("response never echoes the token", TOKEN not in text)

        code, _ = post(port, bodies[0][1], token=None)
        check("missing token rejected with 401", code == 401, str(code))
        code, _ = post(port, bodies[0][1], token="wrong")
        check("wrong token rejected with 401", code == 401, str(code))
        code, _ = post(port, bodies[0][1], ctype="application/octet-stream")
        check("wrong content type rejected with 400", code == 400, str(code))

        # a body whose audio is not mono PCM16 must be refused, not stored
        wav = mono_wav()
        stereo = bytearray(wav)
        stereo[22:24] = struct.pack("<H", 2)
        bad = expected_body("watch-amoled", "2026-12-06T04:12:00Z", 1, "x.wav", bytes(stereo))
        code, text = post(port, bad)
        check("stereo audio rejected with 415", code == 415, f"{code} {text[:120]}")

        filed = list((tmp / "inbox").rglob("*.wav"))
        check("accepted recordings are on disk", len(filed) >= 2, f"{len(filed)} files")
        if filed:
            check("stored audio is byte-identical to what was sent",
                  filed[0].read_bytes() == audio, f"{filed[0]}")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()

    print(f"\n{checks - len(failures)}/{checks} checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
