#!/usr/bin/env python3
"""
ohos_bridge.py — Zero-dependency Python 3.8+ SDK & CLI for ohos-cli-bridge (v1.0.0)

Usage as module:
    from ohos_bridge import OhosBridgeClient
    client = OhosBridgeClient(port=19380)
    print(client.ping())

Usage as CLI:
    python ohos_bridge.py --ping
    python ohos_bridge.py --info
    python ohos_bridge.py -- agy --version
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, List, Optional

FRAME_STDIN = 0x00
FRAME_STDOUT = 0x01
FRAME_STDERR = 0x02
FRAME_EXIT = 0x03
FRAME_STDIN_EOF = 0x04
FRAME_SIGNAL = 0x05
MAX_FRAME_LEN = 16 * 1024 * 1024


@dataclass
class BridgeResult:
    stdout: str
    stderr: str
    exit_code: int
    signal: int


def encode_frame(frame_type: int, payload: bytes = b"") -> bytes:
    return struct.pack(">BI", frame_type & 0xFF, len(payload)) + payload


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("bridge connection closed before expected bytes arrived")
        buf.extend(chunk)
    return bytes(buf)


def _validate_request(token: str, cmd: str, cwd: str, args: List[str]) -> None:
    for name, val in (("token", token), ("cmd", cmd), ("cwd", cwd)):
        if any(ch in val for ch in ("\t", "\r", "\n")):
            raise ValueError(f"{name} must not contain tab or newline characters")
    for idx, arg in enumerate(args):
        if "\r" in arg or "\n" in arg:
            raise ValueError(f"arg[{idx}] must not contain newline characters")


def resolve_token(token: Optional[str] = None, token_file: Optional[str] = None) -> str:
    if token:
        return token.strip()
    if token_file:
        content = Path(token_file).read_text(encoding="utf-8").strip()
        if content:
            return content
        raise RuntimeError(f"Explicit token file is empty: {token_file}")
    env_tok = os.environ.get("OHOS_CLI_BRIDGE_TOKEN", "").strip()
    if env_tok:
        return env_tok
    candidates: List[Path] = []
    env_file = os.environ.get("OHOS_CLI_BRIDGE_TOKEN_FILE", "").strip()
    if env_file:
        candidates.append(Path(env_file))
    candidates.append(Path.home() / ".local" / "share" / "ohos-cli-bridge.token")
    for path in candidates:
        try:
            content = path.read_text(encoding="utf-8").strip()
            if content:
                return content
        except OSError:
            continue
    raise RuntimeError(
        "No bridge token found (pass token/token_file, set OHOS_CLI_BRIDGE_TOKEN, or start bridge first)"
    )


class OhosBridgeClient:
    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 19380,
        token: Optional[str] = None,
        token_file: Optional[str] = None,
        default_cwd: str = "",
        timeout: Optional[float] = 30.0,
    ) -> None:
        self.host = host
        if isinstance(port, bool):
            raise ValueError(f"port must be an integer 1..65535 (got {port!r})")
        self.port = int(port)
        if not (1 <= self.port <= 65535):
            raise ValueError(f"port must be 1..65535 (got {self.port})")
        self.token = token
        self.token_file = token_file
        self.default_cwd = default_cwd
        self.timeout = timeout

    def _get_token(self) -> str:
        return resolve_token(self.token, self.token_file)

    def ping(self) -> str:
        res = self.exec("__ping", [], close_stdin=True)
        if res.exit_code != 0:
            raise RuntimeError(res.stderr.strip() or f"ping failed (exit={res.exit_code})")
        return res.stdout.strip()

    def info(self) -> dict:
        res = self.exec("__info", [], close_stdin=True)
        if res.exit_code != 0:
            raise RuntimeError(res.stderr.strip() or f"info failed (exit={res.exit_code})")
        return json.loads(res.stdout)

    def exec(
        self,
        cmd: str,
        args: Optional[List[str]] = None,
        cwd: Optional[str] = None,
        stdin_data: Optional[bytes] = None,
        close_stdin: bool = True,
        on_stdout: Optional[Callable[[bytes], None]] = None,
        on_stderr: Optional[Callable[[bytes], None]] = None,
    ) -> BridgeResult:
        token = self._get_token()
        arg_list = list(args or [])
        use_cwd = self.default_cwd if cwd is None else cwd
        _validate_request(token, cmd, use_cwd, arg_list)

        header = "\n".join([f"{token}\t{cmd}\t{use_cwd}\t{len(arg_list)}"] + arg_list) + "\n"
        out_buf = bytearray()
        err_buf = bytearray()

        with socket.create_connection((self.host, self.port), timeout=self.timeout) as sock:
            sock.sendall(header.encode("utf-8"))
            if stdin_data is not None:
                sock.sendall(encode_frame(FRAME_STDIN, stdin_data))
            if close_stdin:
                sock.sendall(encode_frame(FRAME_STDIN_EOF))

            while True:
                fh = _recv_exact(sock, 5)
                ftype, flen = struct.unpack(">BI", fh)
                if flen > MAX_FRAME_LEN:
                    raise ValueError(f"bridge frame exceeds max length ({flen})")
                payload = _recv_exact(sock, flen) if flen > 0 else b""
                if ftype == FRAME_STDOUT:
                    out_buf.extend(payload)
                    if on_stdout:
                        on_stdout(payload)
                elif ftype == FRAME_STDERR:
                    err_buf.extend(payload)
                    if on_stderr:
                        on_stderr(payload)
                elif ftype == FRAME_EXIT and flen == 8:
                    exit_code, sig = struct.unpack(">ii", payload)
                    return BridgeResult(
                        stdout=out_buf.decode("utf-8", errors="replace"),
                        stderr=err_buf.decode("utf-8", errors="replace"),
                        exit_code=exit_code,
                        signal=sig,
                    )


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Python client for ohos-cli-bridge v1.0.0")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=19380)
    parser.add_argument("--token")
    parser.add_argument("--token-file")
    parser.add_argument("--cwd", default="")
    parser.add_argument("--ping", action="store_true")
    parser.add_argument("--info", action="store_true")
    parser.add_argument("cmd", nargs=argparse.REMAINDER)
    ns = parser.parse_args(argv)

    client = OhosBridgeClient(
        host=ns.host,
        port=ns.port,
        token=ns.token,
        token_file=ns.token_file,
        default_cwd=ns.cwd,
    )
    if ns.ping:
        print(client.ping())
        return 0
    if ns.info:
        print(json.dumps(client.info(), indent=2, ensure_ascii=False))
        return 0

    cmd_args = list(ns.cmd)
    if cmd_args and cmd_args[0] == "--":
        cmd_args = cmd_args[1:]
    if not cmd_args:
        parser.error("specify --ping, --info, or -- <cmd> [args...]")
    res = client.exec(
        cmd_args[0],
        cmd_args[1:],
        on_stdout=lambda b: sys.stdout.buffer.write(b) or sys.stdout.buffer.flush(),
        on_stderr=lambda b: sys.stderr.buffer.write(b) or sys.stderr.buffer.flush(),
    )
    return 128 + res.signal if res.signal > 0 else res.exit_code


if __name__ == "__main__":
    raise SystemExit(main())
