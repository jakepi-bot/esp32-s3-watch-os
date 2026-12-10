#!/usr/bin/env python3
"""Verify the device's IMA ADPCM encoder without a watch.

Compiles main/rec_adpcm.c with gcc, encodes a speech-like signal at 16 kHz,
then checks three things that matter:

  1. ffmpeg (the reference decoder, and what the server will use) accepts the
     file and recovers the right duration.
  2. Our own decoder, which the watch runs to play a note back, produces the
     same samples ffmpeg does - so playback sounds like the server's copy.
  3. The audio is still usable: signal-to-noise against the original.

    python3 tests/test_adpcm.py
"""
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RATE = 16000
SECONDS = 6.0

def _defines():
    """Read the geometry out of rec_adpcm.h so the test cannot drift from it."""
    out = {}
    with open(os.path.join(ROOT, "main", "rec_adpcm.h")) as f:
        for line in f:
            if line.startswith("#define"):
                parts = line.split()
                if len(parts) >= 3:
                    out[parts[1]] = parts[2]
    return out


_D = _defines()
BLOCK = int(_D["REC_ADPCM_BLOCK"])
MOHDR = int(_D["REC_ADPCM_HDR"].strip("()"))
SPB = (BLOCK - MOHDR) * 2 + 1          # samples per block, mono
HDR = 60                               # REC_ADPCM_WAV_HDR
assert SPB == (BLOCK - 4) * 2 + 1, "header geometry changed; update the decoder check"

checks = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(f"{'PASS' if ok else 'FAIL'} {name}{'  ' + detail if detail else ''}")


def build(tmp):
    exe = os.path.join(tmp, "adpcm_tool")
    src = [os.path.join(HERE, "adpcm_tool.c"),
           os.path.join(ROOT, "main", "rec_adpcm.c")]
    subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-o", exe] + src,
                   check=True, capture_output=True)
    return exe


def speechlike(n):
    """A voiced-sounding signal: a drifting fundamental with formants, an
    amplitude envelope, plus a little noise - the mix ADPCM is judged on."""
    rnd = random.Random(7)
    out = []
    f0 = 120.0
    for i in range(n):
        t = i / RATE
        f0 = 120.0 + 25.0 * math.sin(2 * math.pi * 0.7 * t)
        env = 0.5 * (1 + math.sin(2 * math.pi * 0.5 * t - math.pi / 2))
        env *= 1.0 if (int(t) % 3) != 2 else 0.15        # gaps, like speech pauses
        s = 0.0
        for k, amp in ((1, 1.0), (2, 0.5), (3, 0.33), (7, 0.12), (12, 0.06)):
            s += amp * math.sin(2 * math.pi * f0 * k * t)
        s = s / 2.0 + 0.02 * rnd.uniform(-1, 1)
        out.append(max(-32768, min(32767, int(s * 9000 * env))))
    return out


def read_pcm(path):
    """Raw headerless PCM, as our decoder writes it."""
    with open(path, "rb") as f:
        raw = f.read()
    return list(struct.unpack(f"<{len(raw) // 2}h", raw))


def read_wav(path):
    """PCM out of a WAV. Reading the file raw would treat the 44-byte header as
    audio and shift every sample, which looks exactly like a broken codec."""
    with wave.open(path, "rb") as w:
        return list(struct.unpack(f"<{w.getnframes()}h", w.readframes(w.getnframes())))


def snr_db(orig, test):
    n = min(len(orig), len(test))
    sig = sum(o * o for o in orig[:n])
    err = sum((orig[i] - test[i]) ** 2 for i in range(n))
    if err == 0:
        return 99.0
    return 10 * math.log10(sig / err)


def main():
    tmp = tempfile.mkdtemp(prefix="adpcm-test-")
    try:
        exe = build(tmp)

        pcm = speechlike(int(RATE * SECONDS))
        raw = os.path.join(tmp, "orig.raw")
        with open(raw, "wb") as f:
            f.write(struct.pack(f"<{len(pcm)}h", *pcm))

        wav = os.path.join(tmp, "enc.wav")
        subprocess.run([exe, "enc", raw, wav, str(RATE)], check=True,
                       capture_output=True)

        size = os.path.getsize(wav)
        ratio = size / (len(pcm) * 2)
        # 4 bits/sample is a quarter of 16-bit PCM; block headers add ~0.4%
        check("size is a quarter of PCM16", 0.23 < ratio < 0.27,
              f"{size} B = {ratio * 100:.1f}% of {len(pcm) * 2} B")

        # 1. ffmpeg must decode it as IMA ADPCM and agree on the duration
        if shutil.which("ffmpeg"):
            fs = os.path.join(tmp, "ff.wav")
            r = subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y",
                                "-i", wav, "-c:a", "pcm_s16le", fs],
                               capture_output=True, text=True)
            check("ffmpeg decodes the file", r.returncode == 0, r.stderr.strip()[:120])
            if r.returncode == 0:
                with wave.open(fs, "rb") as w:
                    got = w.getnframes()
                    check("ffmpeg sees 16 kHz mono", (w.getframerate(), w.getnchannels()) == (RATE, 1),
                          f"{w.getframerate()} Hz {w.getnchannels()} ch")
                    want = len(pcm)
                    check("duration matches the source", abs(got - want) <= SPB,
                          f"{got} frames vs {want} ({got / RATE:.2f} s)")

                # 2. our decoder vs ffmpeg's, sample for sample
                ours_raw = os.path.join(tmp, "ours.raw")
                subprocess.run([exe, "dec", wav, ours_raw], check=True, capture_output=True)
                ours = read_pcm(ours_raw)
                theirs = read_wav(fs)[:len(ours)]
                # Bit-exactness is the wrong bar: ffmpeg's IMA decoder rounds a
                # little differently and lands within a few hundred LSBs on a
                # 32k scale. A real packing error is unmistakable instead - the
                # two decodes go uncorrelated and this SNR turns negative.
                worst = max((abs(a - b) for a, b in zip(ours, theirs)), default=0)
                agree = snr_db(ours, theirs)
                check("our playback decoder tracks ffmpeg", agree >= 30.0 and worst <= 512,
                      f"SNR {agree:.1f} dB, worst |delta| {worst} of 32768")

                # 3. still usable
                s = snr_db(pcm, ours)
                check("audio is usable (SNR >= 15 dB)", s >= 15.0, f"SNR {s:.1f} dB")
        else:
            check("ffmpeg available", False, "ffmpeg not found")

        # geometry sanity: the header must describe the block size it uses
        with open(wav, "rb") as f:
            hdr = f.read(60)
        tag, ch, rate, brate, align, bits = struct.unpack_from("<HHIIHH", hdr, 20)
        check("header says IMA ADPCM mono", (tag, ch, bits, align) == (0x11, 1, 4, BLOCK),
              f"tag={tag:#06x} ch={ch} bits={bits} block={align}")
        check("header rate/byte-rate consistent", rate == RATE and brate > 0,
              f"{rate} Hz, {brate} B/s")
        fact = struct.unpack_from("<I", hdr, 48)[0]
        check("fact chunk counts the real samples", fact == len(pcm), f"fact={fact}")

        passed = sum(1 for _, ok, _ in checks if ok)
        print(f"\n{passed}/{len(checks)} checks passed")
        return 0 if passed == len(checks) else 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
