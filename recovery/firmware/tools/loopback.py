"""Isolated test only; never run into a live router. pip install pyserial."""
import argparse, os, sys, time
import serial
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("port")
p.add_argument("--pins-jumpered-target-disconnected", action="store_true", required=True)
a = p.parse_args()
s = serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=5,
                  xonxoff=False, rtscts=False, dsrdtr=False)
s.port, s.dtr, s.rts = a.port, True, False
with s:
    # Drain startup backlog before testing. This is safe only off-target.
    time.sleep(.5)
    s.reset_input_buffer()
    payload = bytes(range(256))*8 + os.urandom(2048)
    s.write(payload)
    s.flush()
    got = bytearray()
    end = time.monotonic() + 8
    while len(got) < len(payload) and time.monotonic()<end:
        got.extend(s.read(len(payload)-len(got)))
    if got != payload:
        sys.exit(f"FAIL: received {len(got)} of {len(payload)} bytes or content differs")
    print(f"PASS: {len(got)} bytes exactly, including all 256 octet values")
