"""Drive the installed CLI through a real controlling PTY against a loopback TCP peer."""
import os
import pty
import select
import signal
import socket
import subprocess
import re
import termios
import tempfile
import time
from pathlib import Path

CLIENT = Path(__file__).resolve().parents[1] / "tools" / "uart-console"


def read_exact(reader, count):
    data = b""
    until = time.monotonic() + 4
    while len(data) < count:
        fd = reader if isinstance(reader, int) else reader.fileno()
        if not select.select([fd], [], [], max(0, until - time.monotonic()))[0]:
            raise AssertionError(f"timed out after {len(data)}/{count} bytes")
        chunk = os.read(fd, count - len(data))
        if not chunk:
            raise AssertionError("unexpected EOF")
        data += chunk
    return data


def session(mode):
    with tempfile.TemporaryDirectory() as tmp, socket.socket() as server:
        server.bind(("127.0.0.1", 0))
        port = str(server.getsockname()[1])
        server.listen()
        server.settimeout(4)
        # Keep a login shell on the slave so we can inspect terminal attributes
        # on that same PTY after the interactive foreground client returns.
        pid, master = pty.fork()
        if pid == 0:
            try:
                os.chdir(tmp)
                os.execl("/bin/sh", "sh", "-c",
                         'set -m; stty -g > before; sh "$1" 127.0.0.1 "$2"; n=$?; '
                         'stty -g > after; exit "$n"', "test", str(CLIENT), port)
            finally:
                os._exit(127)
        try:
            with server.accept()[0] as peer:
                startup = f"Connecting to 127.0.0.1:{port}. Ctrl+] disconnects; Ctrl+C goes to the target.\r\n".encode()
                assert read_exact(master, len(startup)) == startup
                assert not select.select([peer], [], [], 0.05)[0], "client sent negotiation"
                os.write(master, b"k")
                assert read_exact(peer, 1) == b"k", "must not wait for Enter"
                assert not select.select([master], [], [], 0.05)[0], "unwanted local echo"
                # Full 8-bit data path, including C0 controls. Ctrl+] alone is reserved.
                keys = bytes(x for x in range(256) if x != 0x1d) + b"\x1b[A\x1b[B\r\x03"
                os.write(master, keys)
                assert read_exact(peer, len(keys)) == keys
                screen = b"\x1b[2J\x1b[H\x1b[38;5;202mcolour\x1b[0m\r\n" + bytes(range(256))
                peer.sendall(screen)
                assert read_exact(master, len(screen)) == screen
                if mode == "escape":
                    os.write(master, b"\x1d")
                    peer.settimeout(3)
                    assert peer.recv(1) == b"", "local escape must not enter the stream"
                else:
                    peer.shutdown(socket.SHUT_RDWR)
            deadline = time.monotonic() + 4
            while True:
                waited, status = os.waitpid(pid, os.WNOHANG)
                if waited:
                    pid = 0
                    assert os.waitstatus_to_exitcode(status) == 0, status
                    break
                assert time.monotonic() < deadline, "client did not exit"
                time.sleep(0.02)
            def settings(name):
                raw = (Path(tmp) / name).read_bytes()
                # Darwin marks pending input for reprocessing when ICANON is
                # re-enabled. PENDIN is a transient kernel state, not a mode.
                return re.sub(rb"lflag=([0-9a-f]+)", lambda m:
                              b"lflag=%x" % (int(m[1], 16) & ~termios.PENDIN), raw)
            assert settings("before") == settings("after"), "TTY not restored"
        finally:
            os.close(master)
            if pid:
                try:
                    os.killpg(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                os.waitpid(pid, 0)


if __name__ == "__main__":
    for kind in ("escape", "remote-close"):
        session(kind)
    assert subprocess.run([CLIENT, "--help"], stdout=subprocess.DEVNULL).returncode == 0
    assert subprocess.run([CLIENT, "127.0.0.1", "99999"], stderr=subprocess.DEVNULL).returncode == 2
    print("PASS: native TTY, immediate keys and controls, binary/ANSI, no echo, local/remote disconnect, restored TTY")
