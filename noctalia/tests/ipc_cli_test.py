"""Compare the two command front ends with a private, one-shot test socket."""

import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile


def main():
    shell, control = (Path(arg).resolve() for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="ailunia-msg-") as runtime:
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime, WAYLAND_DISPLAY="test")
        entrypoints = ([shell, "msg"], [control])
        with socket.socket(socket.AF_UNIX) as server:
            server.settimeout(5)
            server.bind(str(Path(runtime) / "noctalia-test.sock"))
            server.listen(1)

            def request(entry, args, response):
                with subprocess.Popen([*entry, *args], env=env, cwd=runtime, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE) as child:
                    with server.accept()[0] as conn:
                        conn.settimeout(5)
                        data = bytearray()
                        while chunk := conn.recv(4096):
                            data.extend(chunk)
                        conn.sendall(response)
                    out, err = child.communicate(timeout=5)
                    assert out == response and not err, (out, err)
                    assert child.returncode == int(response.startswith(b"error:"))
                    prefix = os.fsencode(Path(runtime).resolve()) + b"\x1e"
                    assert data.startswith(prefix)
                    return bytes(data[len(prefix):])

            cases = [
                (["panel-open", "control-center", "calendar"], b"panel-open control-center calendar"),
                (["notification-show", 'a"b', "two", "words"], b'notification-show {"body":"two words","summary":"a\\"b"}'),
                (["annotate", "a b", "photo's.png", ""], b"annotate 'a b' 'photo'\\''s.png' ''"),
                (["unknown-command"], b"unknown-command"),
            ]
            for args, expected in cases:
                response = b"error: unknown command\n" if args == ["unknown-command"] else b"ok\n"
                for cmd in entrypoints:
                    assert request(cmd, args, response) == expected
        for cmd in entrypoints:
            result = subprocess.run([*cmd, "plugins", "stats"], env=env, capture_output=True, timeout=5)
            assert result.returncode == 1 and b"not running" in result.stderr


if __name__ == "__main__":
    main()
