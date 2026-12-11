"""Run both chassis fixtures after flashing the isolated board-test image."""

import sys
import time

import serial


def run(port, mode):
    port.reset_input_buffer()
    port.rts = True
    time.sleep(0.2)
    port.rts = False
    deadline = time.monotonic() + 20
    received = bytearray()
    sent = False
    while time.monotonic() < deadline:
        received.extend(port.read(1024))
        if not sent and b"Fixture ready" in received:
            port.write(mode)
            port.flush()
            sent = True
        if b"CHASSIS TEST PASS " + mode in received:
            return
        if b"assert failed" in received or b"Guru Meditation" in received:
            break
    raise RuntimeError(received[-2000:].decode(errors="replace"))


if __name__ == "__main__":
    port = serial.Serial(port=None, baudrate=115200, timeout=0.1)
    port.port = sys.argv[1]
    port.dtr = False
    port.rts = False
    with port:
        for key, label in [(b"s", "Standalone"), (b"r", "Create 2")]:
            run(port, key)
            print(f"{label} board fixture passed")
