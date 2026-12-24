#!/usr/bin/env python3
"""Byte-for-byte TCP → UART TX → UART RX → TCP test. Disconnect your device first."""
import argparse
import os
import socket
import threading


def exercise(host, port=3333, size=8192, timeout=15):
    pattern = (bytes(range(256)) + os.urandom(size))[:size]
    errors = []
    with socket.create_connection((host, port), timeout=timeout) as sock:
        sock.settimeout(timeout)

        def send():
            try:
                sock.sendall(pattern)
            except OSError as exc:
                errors.append(exc)

        writer = threading.Thread(target=send, daemon=True)
        writer.start()
        echoes = bytearray()
        while len(echoes) < size:
            part = sock.recv(min(size - len(echoes), 4096))
            if not part:
                raise RuntimeError(f"early EOF at byte {len(echoes)}/{size}")
            echoes.extend(part)
        writer.join(timeout)
        if errors:
            raise errors[0]
        if writer.is_alive():
            raise TimeoutError("TCP sender did not finish")
        if echoes != pattern:
            mismatch = next(i for i, (a, b) in enumerate(zip(echoes, pattern)) if a != b)
            raise RuntimeError(f"first differing byte at offset {mismatch}")
    print(f"PASS: {size} bytes matched in both directions")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("host")
    p.add_argument("--port", type=int, default=3333)
    p.add_argument("--size", type=int, default=8192)
    p.add_argument("--timeout", type=float, default=15)
    a = p.parse_args()
    if not 256 <= a.size <= 16 * 1024 * 1024 or not 1 <= a.port <= 65535 or a.timeout <= 0:
        p.error("size: 256..16777216; port: 1..65535; timeout must be positive")
    exercise(a.host, a.port, a.size, a.timeout)
