#!/usr/bin/env python3
"""
Cross-language protocol integration test for ohos-cli-bridge v1.0.0 SDKs.
Starts a local loopback reference server implementing docs/PROTOCOL.md
(including intentionally fragmented TCP frames), then verifies both
sdk/python/ohos_bridge.py and sdk/node/ohos-bridge.mjs end-to-end.
"""
from __future__ import annotations

import codecs
import hmac
import json
import os
import socket
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "sdk" / "python"))

from ohos_bridge import (  # noqa: E402
    FRAME_EXIT,
    FRAME_SIGNAL,
    FRAME_STDERR,
    FRAME_STDIN,
    FRAME_STDIN_EOF,
    FRAME_STDOUT,
    OhosBridgeClient,
    encode_frame,
)

TEST_TOKEN = "test-random-token-v3-abcdef0123456789"
ALLOWLIST = "echo-demo,utf8-demo,fail-demo,sig-demo,huge-frame-demo"


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("eof")
        buf.extend(chunk)
    return bytes(buf)


def recv_line(sock: socket.socket) -> str:
    buf = bytearray()
    while True:
        b = sock.recv(1)
        if not b:
            raise ConnectionError("eof")
        if b == b"\n":
            return buf.decode("utf-8").rstrip("\r")
        buf.extend(b)


def send_fragmented(sock: socket.socket, data: bytes) -> None:
    """Split frames across tiny TCP writes to verify client reassembly."""
    for i in range(0, len(data), 3):
        sock.sendall(data[i : i + 3])
        time.sleep(0.001)


class RefBridgeHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        sock = self.request
        header = recv_line(sock)
        tok, cmd, cwd, argc_s = header.split("\t", 3)
        argc = int(argc_s)
        args = [recv_line(sock) for _ in range(argc)]

        if not hmac.compare_digest(tok, TEST_TOKEN):
            send_fragmented(sock, encode_frame(FRAME_STDERR, b"unauthorized token\n"))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 13, 0)))
            return

        if cmd == "__ping":
            msg = f"PONG ohos-cli-bridge/1.0.0 allowlist={ALLOWLIST} sigsys=1\n".encode("utf-8")
            send_fragmented(sock, encode_frame(FRAME_STDOUT, msg))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 0, 0)))
            return

        if cmd == "__info":
            payload = {
                "name": "ohos-cli-bridge",
                "version": "1.0.0",
                "protocol": 1,
                "host": "127.0.0.1",
                "port": self.server.server_address[1],
                "allowlist": ALLOWLIST,
                "sigsys_enabled": True,
                "home": "/home/test",
            }
            send_fragmented(sock, encode_frame(FRAME_STDOUT, (json.dumps(payload) + "\n").encode("utf-8")))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 0, 0)))
            return

        if cmd not in ALLOWLIST.split(","):
            send_fragmented(sock, encode_frame(FRAME_STDERR, b"command not allowed\n"))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 126, 0)))
            return

        stdin_data = bytearray()
        got_signal = 0
        while True:
            fh = recv_exact(sock, 5)
            ftype, flen = struct.unpack(">BI", fh)
            payload = recv_exact(sock, flen) if flen > 0 else b""
            if ftype == FRAME_STDIN:
                stdin_data.extend(payload)
            elif ftype == FRAME_STDIN_EOF:
                break
            elif ftype == FRAME_SIGNAL and flen == 4:
                (got_signal,) = struct.unpack(">I", payload)
                break

        if cmd == "echo-demo":
            out = f"cwd={cwd} args={args} stdin={stdin_data.decode('utf-8')}\n".encode("utf-8")
            send_fragmented(sock, encode_frame(FRAME_STDOUT, out))
            send_fragmented(sock, encode_frame(FRAME_STDERR, b"sample-stderr\n"))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 0, 0)))
        elif cmd == "utf8-demo":
            raw = "中文🚀端到端校验\n".encode("utf-8")
            # Intentionally split multi-byte UTF-8 across separate STDOUT frames
            for i in range(0, len(raw), 3):
                send_fragmented(sock, encode_frame(FRAME_STDOUT, raw[i : i + 3]))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 0, 0)))
        elif cmd == "huge-frame-demo":
            # Advertise a 20 MiB frame (> 16 MiB limit) and close immediately
            sock.sendall(struct.pack(">BI", FRAME_STDOUT, 20 * 1024 * 1024))
        elif cmd == "fail-demo":
            send_fragmented(sock, encode_frame(FRAME_STDERR, b"boom\n"))
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", 42, 0)))
        elif cmd == "sig-demo":
            send_fragmented(sock, encode_frame(FRAME_EXIT, struct.pack(">ii", -1, got_signal or 15)))


class ThreadedServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main() -> int:
    with ThreadedServer(("127.0.0.1", 0), RefBridgeHandler) as srv:
        port = srv.server_address[1]
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        try:
            print(f"[TEST] Reference server on 127.0.0.1:{port}")
            py_client = OhosBridgeClient(port=port, token=TEST_TOKEN)

            # 1. Python __ping
            pong = py_client.ping()
            assert pong.startswith("PONG ohos-cli-bridge/1.0.0"), pong
            print("  [PASS] python ping")

            # 2. Python __info
            info = py_client.info()
            assert info["version"] == "1.0.0" and info["protocol"] == 1 and info["port"] == port, info
            print("  [PASS] python info")

            # 3. Python streaming stdout/stderr + stdin + args + cwd (fragmented TCP)
            chunks = []
            res = py_client.exec(
                "echo-demo",
                ["--flag", "hello world"],
                cwd="/tmp/work",
                stdin_data=b"pipe-payload",
                on_stdout=lambda b: chunks.append(b),
            )
            assert res.exit_code == 0 and res.signal == 0, res
            assert "cwd=/tmp/work" in res.stdout and "hello world" in res.stdout and "pipe-payload" in res.stdout, res.stdout
            assert "sample-stderr" in res.stderr, res.stderr
            assert b"".join(chunks).decode("utf-8") == res.stdout
            print("  [PASS] python echo + stdin + stderr + fragmented reassembly")

            # 4. Python non-zero exit
            res_fail = py_client.exec("fail-demo")
            assert res_fail.exit_code == 42 and "boom" in res_fail.stderr, res_fail
            print("  [PASS] python non-zero exit code")

            # 5. Python bad token
            bad_client = OhosBridgeClient(port=port, token="wrong-token")
            try:
                bad_client.ping()
                raise AssertionError("expected bad token failure")
            except RuntimeError as e:
                assert "unauthorized token" in str(e), str(e)
            print("  [PASS] python unauthorized token rejected")

            # 6. Python disallowed command
            res_deny = py_client.exec("rm")
            assert res_deny.exit_code == 126 and "command not allowed" in res_deny.stderr, res_deny
            print("  [PASS] python allowlist rejection")

            with tempfile.TemporaryDirectory() as td:
                tok_path = Path(td) / "bridge.token"
                tok_path.write_text(TEST_TOKEN + "\n", encoding="utf-8")

                # 7. Python explicit token_file overrides env OHOS_CLI_BRIDGE_TOKEN
                old_env = os.environ.get("OHOS_CLI_BRIDGE_TOKEN")
                os.environ["OHOS_CLI_BRIDGE_TOKEN"] = "wrong-env-token"
                try:
                    tf_client = OhosBridgeClient(port=port, token_file=str(tok_path))
                    assert tf_client.ping().startswith("PONG ohos-cli-bridge/1.0.0")
                finally:
                    if old_env is None:
                        os.environ.pop("OHOS_CLI_BRIDGE_TOKEN", None)
                    else:
                        os.environ["OHOS_CLI_BRIDGE_TOKEN"] = old_env
                print("  [PASS] python explicit token_file overrides env")

                # 8. Python multibyte UTF-8 (CJK + emoji) across 3-byte frames
                inc_dec = codecs.getincrementaldecoder("utf-8")()
                streamed_parts = []
                u_res = py_client.exec(
                    "utf8-demo",
                    on_stdout=lambda b: streamed_parts.append(inc_dec.decode(b, final=False)),
                )
                streamed_parts.append(inc_dec.decode(b"", final=True))
                streamed_text = "".join(streamed_parts)
                assert "\ufffd" not in u_res.stdout and "\ufffd" not in streamed_text
                assert "中文🚀端到端校验" in u_res.stdout and streamed_text == u_res.stdout
                print("  [PASS] python utf8 multibyte 3-byte streaming")

                # 9. Python control-char protocol smuggling rejected
                try:
                    py_client.exec("echo-demo", ["bad\narg"])
                    raise AssertionError("expected ValueError for newline arg")
                except ValueError:
                    pass
                try:
                    py_client.exec("echo\tbad")
                    raise AssertionError("expected ValueError for tab cmd")
                except ValueError:
                    pass
                print("  [PASS] python control-char smuggling rejected")

                # 10. Python oversized frame rejected (> 16 MiB)
                try:
                    py_client.exec("huge-frame-demo")
                    raise AssertionError("expected ValueError for huge frame")
                except ValueError as e:
                    assert "max length" in str(e), str(e)
                print("  [PASS] python oversized frame rejected")

                # 11. Python port validation & localhost connect
                for bad_port in (0, 70000, True):
                    try:
                        OhosBridgeClient(port=bad_port, token=TEST_TOKEN)
                        raise AssertionError(f"expected ValueError for port={bad_port!r}")
                    except ValueError:
                        pass
                local_py = OhosBridgeClient(host="localhost", port=port, token=TEST_TOKEN)
                assert local_py.ping().startswith("PONG ohos-cli-bridge/1.0.0")
                print("  [PASS] python port validation & localhost connect")

                # 12. Node.js SDK integration tests (12 assertions)
                node_test = ROOT / "tests" / "test_node_sdk.mjs"
                node_env = dict(os.environ)
                node_env["OHOS_CLI_BRIDGE_TOKEN"] = "wrong-env-token"
                proc = subprocess.run(
                    ["node", str(node_test), str(port), TEST_TOKEN, str(tok_path)],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    env=node_env,
                    check=False,
                )
                print(proc.stdout.rstrip())
                if proc.returncode != 0:
                    print(proc.stderr.rstrip(), file=sys.stderr)
                    return proc.returncode

                # 13. Windows Studio C# runtime integration tests (13 assertions)
                win_exe = ROOT / "dist" / "win" / "OhosAiKitStudio.exe"
                win_ps1 = ROOT / "tests" / "test_studio_win.ps1"
                ran_win = False
                if sys.platform == "win32" and win_exe.exists() and win_ps1.exists():
                    ran_win = True
                    wproc = subprocess.run(
                        [
                            "powershell",
                            "-NoProfile",
                            "-ExecutionPolicy",
                            "Bypass",
                            "-File",
                            str(win_ps1),
                            "-ExePath",
                            str(win_exe),
                            "-Port",
                            str(port),
                            "-Token",
                            TEST_TOKEN,
                        ],
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        check=False,
                    )
                    print(wproc.stdout.rstrip())
                    if wproc.returncode != 0:
                        print(wproc.stderr.rstrip(), file=sys.stderr)
                        return wproc.returncode
                else:
                    print("  [SKIP] studio c# runtime tests (non-Windows or dist/win/OhosAiKitStudio.exe missing)")
        finally:
            srv.shutdown()
    if ran_win:
        print("=== ALL 36 PYTHON + NODE + WIN STUDIO SDK PROTOCOL TESTS PASSED ===")
    else:
        print("=== ALL 23 PYTHON + NODE SDK PROTOCOL TESTS PASSED ===")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
