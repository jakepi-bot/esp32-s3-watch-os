#!/usr/bin/env python3
"""Send one console line to the watch and print everything it says back.

Used by run_tests.py, which runs it on the *host the watch is plugged into*:

    python3 watch_cmd.py "ui dump" 6

Copy it there once:

    scp firmware/tests/watch_cmd.py <host>:~/

Requires pyserial. The port can be overridden with WATCH_PORT.
"""
import os
import sys
import time

import serial

PORT = os.environ.get("WATCH_PORT", "/dev/ttyACM0")
if len(sys.argv) < 2:
    sys.exit("usage: watch_cmd.py '<console command>' [seconds]")

seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 4.0

with serial.Serial(PORT, 115200, timeout=0.3) as s:
    time.sleep(0.2)
    s.reset_input_buffer()
    s.write((sys.argv[1] + "\n").encode())
    end = time.time() + seconds
    buf = b""
    while time.time() < end:
        d = s.read(4096)
        if d:
            buf += d

sys.stdout.write(buf.decode("utf-8", "replace"))
