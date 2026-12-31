#!/usr/bin/env python3
"""
Native C backend end-to-end tests for ohos-ai-kit (POSIX/Linux only).
Compiles the real C sources with `clang -O2 -Wall -Wextra -Werror` and tests:
  1. Fail-closed token enforcement on ohos-cli-bridge and ohos-ui-server (exit 2)
  2. Real bridge <-> ohos-cli-client / Python SDK handshake (__ping, __info, 126, 13)
  3. Non-existent cwd error reporting (exit 125 + stderr contains "chdir")
  4. 256 KB STDIN + 256 KB interleaved STDOUT anti-deadlock stress test
  5. Client disconnect kills child process group (sleep 30) cleanly
  6. ohos-ui-server security headers (200 /, 401 no token, 403 Host, 403 Origin)
     plus live tool_sizes, ui_workers, ui_max_workers, and POST /api/bridge/restart
  7. ohos-elf-audit on synthetic ARM64 ELF64 binaries (PASS valid, RISK RWX)
"""
from __future__ import annotations

import hashlib
import http.client
import json
import os
import shutil
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "sdk" / "python"))

from ohos_bridge import (  # noqa: E402
    FRAME_STDOUT,
    OhosBridgeClient,
)


def pick_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def wait_port(port: int, timeout: float = 5.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise TimeoutError(f"port {port} did not open within {timeout}s")


def wait_pid_gone(pid: int, timeout: float = 6.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        except PermissionError:
            return False
        # Treat zombies as gone if parent hasn't reaped yet
        stat_path = Path(f"/proc/{pid}/stat")
        if stat_path.exists():
            try:
                content = stat_path.read_text(encoding="utf-8", errors="ignore")
                rparen = content.rfind(")")
                if rparen != -1 and content[rparen + 2 : rparen + 3] == "Z":
                    return True
            except OSError:
                return True
        time.sleep(0.1)
    return False


def make_arm64_elf64(path: Path, ph_flags: int) -> None:
    """Create a minimal valid little-endian AArch64 ELF64 binary with 1 PT_LOAD."""
    # ELF64 header = 64 bytes, 1 Elf64_Phdr = 56 bytes
    ehdr_size = 64
    phdr_size = 56
    code_off = 0x1000
    code_len = 0x100
    total_len = code_off + 0x1000  # full 4K page so RX mapping never exceeds EOF

    e_ident = (
        b"\x7fELF"
        + bytes([2, 1, 1, 0])  # ELFCLASS64, ELFDATA2LSB, EV_CURRENT, SYSV
        + b"\x00" * 8
    )
    ehdr = struct.pack(
        "<16sHHIQQQIHHHHHH",
        e_ident,
        3,          # ET_DYN
        183,        # EM_AARCH64
        1,          # EV_CURRENT
        code_off,   # e_entry
        ehdr_size,  # e_phoff
        0,          # e_shoff
        0,          # e_flags
        ehdr_size,  # e_ehsize
        phdr_size,  # e_phentsize
        1,          # e_phnum
        0,          # e_shentsize
        0,          # e_shnum
        0,          # e_shstrndx
    )
    phdr = struct.pack(
        "<IIQQQQQQ",
        1,          # PT_LOAD
        ph_flags,   # PF_R|PF_X or PF_R|PF_W|PF_X
        code_off,   # p_offset
        code_off,   # p_vaddr
        code_off,   # p_paddr
        code_len,   # p_filesz
        code_len,   # p_memsz
        0x1000,     # p_align
    )
    buf = bytearray(total_len)
    buf[0:ehdr_size] = ehdr
    buf[ehdr_size : ehdr_size + phdr_size] = phdr
    path.write_bytes(buf)


def compile_c_targets(build_dir: Path) -> dict[str, Path]:
    cc = shutil.which("clang") or shutil.which("gcc")
    if not cc:
        raise RuntimeError("neither clang nor gcc found in PATH")
    print(f"[E2E] Using compiler: {cc}")
    src = ROOT / "src"
    specs = [
        ("ohos-cli-bridge", src / "ohos_cli_bridge.c", ["-pthread"]),
        ("ohos-cli-client", src / "ohos_cli_client.c", []),
        ("ohos-elf-audit", src / "ohos_elf_audit.c", []),
        ("probe_mmap", src / "probe_mmap.c", []),
        ("ohos-ui-server", src / "ohos_ui_server.c", [f"-I{src}"]),
    ]
    bins: dict[str, Path] = {}
    for name, cfile, extra in specs:
        out = build_dir / name
        cmd = [cc, "-O2", "-Wall", "-Wextra", "-Werror", *extra, "-o", str(out), str(cfile)]
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if res.returncode != 0:
            raise AssertionError(f"compile failed for {name}:\n{res.stderr}")
        bins[name] = out
        print(f"  [PASS] compiled {name} (-Wall -Wextra -Werror)")
    return bins


def write_exec(path: Path, content: str) -> None:
    path.write_text(content, encoding="utf-8", newline="\n")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def http_req(
    port: int,
    method: str,
    path: str,
    headers: dict[str, str] | None = None,
) -> tuple[int, str]:
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        conn.request(method, path, headers=headers or {})
        resp = conn.getresponse()
        body = resp.read().decode("utf-8", errors="replace")
        return resp.status, body
    finally:
        conn.close()


def main() -> int:
    if sys.platform == "win32":
        print("[SKIP] test_native_c_e2e.py requires POSIX/Linux")
        return 0

    with tempfile.TemporaryDirectory(prefix="ohos-e2e-") as td_s:
        td = Path(td_s)
        build_dir = td / "build"
        home = td / "home"
        bin_dir = home / ".local" / "bin"
        lib_dir = home / ".local" / "lib"
        share_dir = home / ".local" / "share"
        for d in (build_dir, bin_dir, lib_dir, share_dir):
            d.mkdir(parents=True, exist_ok=True)

        bins = compile_c_targets(build_dir)
        for name, bpath in bins.items():
            dst = bin_dir / name
            shutil.copy2(bpath, dst)
            dst.chmod(0o755)
        fake_so = lib_dir / "libohos_sigsys.so"
        fake_so.write_bytes(b"\x7fELF" + b"\x00" * 64)

        # Install allowlisted test helper scripts inside $HOME/.local/bin
        write_exec(
            bin_dir / "echo-demo",
            "#!/bin/sh\necho \"cwd=$(pwd)\"\necho \"args=$*\"\ncat\n",
        )
        # Interleaved duplex test: emits 128 KB stdout BEFORE draining 256 KB stdin,
        # then hashes stdin and emits the remaining 128 KB stdout.
        write_exec(
            bin_dir / "duplex-demo",
            "#!/usr/bin/env python3\n"
            "import hashlib, sys\n"
            "sys.stdout.buffer.write(b'A' * (128 * 1024))\n"
            "sys.stdout.buffer.flush()\n"
            "data = sys.stdin.buffer.read()\n"
            "digest = hashlib.sha256(data).hexdigest()\n"
            "sys.stdout.buffer.write(b'B' * (128 * 1024))\n"
            "sys.stdout.buffer.write(f'\\nLEN={len(data)} SHA256={digest}\\n'.encode())\n"
            "sys.stdout.buffer.flush()\n",
        )
        write_exec(
            bin_dir / "sleep-demo",
            "#!/bin/sh\n"
            "PIDFILE=\"$1\"\n"
            "echo $$ > \"$PIDFILE\"\n"
            "printf 'READY\\n'\n"
            "exec sleep 30\n",
        )
        # Stub start/stop scripts to verify POST /api/bridge/restart?sigsys=1
        restart_log = td / "restart.log"
        write_exec(
            bin_dir / "stop-cli-bridge.sh",
            f"#!/bin/sh\necho \"STOP\" >> \"{restart_log}\"\necho \"stopped ok\"\n",
        )
        write_exec(
            bin_dir / "start-cli-bridge.sh",
            f"#!/bin/sh\necho \"START $*\" >> \"{restart_log}\"\necho \"started ok\"\n",
        )

        # Clean env without pre-existing tokens
        clean_env = dict(os.environ)
        clean_env["HOME"] = str(home)
        clean_env.pop("OHOS_CLI_BRIDGE_TOKEN", None)
        clean_env.pop("OHOS_CLI_BRIDGE_TOKEN_FILE", None)
        clean_env.pop("OHOS_UI_TOKEN", None)
        clean_env.pop("OHOS_UI_TOKEN_FILE", None)

        # 1. Fail-closed token checks
        r_bfail = subprocess.run(
            [str(bin_dir / "ohos-cli-bridge"), "--port", str(pick_free_port())],
            env=clean_env,
            capture_output=True,
            text=True,
            check=False,
        )
        assert r_bfail.returncode == 2, (r_bfail.returncode, r_bfail.stderr)
        print("  [PASS] ohos-cli-bridge fail-closed without token (rc=2)")

        r_ufail = subprocess.run(
            [str(bin_dir / "ohos-ui-server"), "--port", str(pick_free_port())],
            env=clean_env,
            capture_output=True,
            text=True,
            check=False,
        )
        assert r_ufail.returncode == 2, (r_ufail.returncode, r_ufail.stderr)
        print("  [PASS] ohos-ui-server fail-closed without token (rc=2)")

        # 2. Start real ohos-cli-bridge
        bridge_tok = "e2e-bridge-token-9f8e7d6c5b4a"
        bridge_tok_file = share_dir / "ohos-cli-bridge.token"
        bridge_tok_file.write_text(bridge_tok + "\n", encoding="utf-8")
        bridge_port = pick_free_port()
        (share_dir / "ohos-cli-bridge.port").write_text(f"{bridge_port}\n", encoding="utf-8")

        bridge_env = dict(clean_env)
        bridge_env["OHOS_CLI_BRIDGE_ALLOWLIST"] = "echo-demo,duplex-demo,sleep-demo"
        bridge_proc = subprocess.Popen(
            [
                str(bin_dir / "ohos-cli-bridge"),
                "--port",
                str(bridge_port),
                "--token-file",
                str(bridge_tok_file),
            ],
            env=bridge_env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        ui_proc = None
        try:
            wait_port(bridge_port)
            (share_dir / "ohos-cli-bridge.pid").write_text(f"{bridge_proc.pid}\n", encoding="utf-8")

            # Native client --ping / --info
            r_ping = subprocess.run(
                [
                    str(bin_dir / "ohos-cli-client"),
                    "--port",
                    str(bridge_port),
                    "--token-file",
                    str(bridge_tok_file),
                    "--ping",
                ],
                env=clean_env,
                capture_output=True,
                text=True,
                check=False,
            )
            assert r_ping.returncode == 0 and "PONG ohos-cli-bridge/1.0.0" in r_ping.stdout, (
                r_ping.returncode,
                r_ping.stdout,
                r_ping.stderr,
            )
            print("  [PASS] real bridge <-> ohos-cli-client --ping")

            r_info = subprocess.run(
                [
                    str(bin_dir / "ohos-cli-client"),
                    "--port",
                    str(bridge_port),
                    "--token-file",
                    str(bridge_tok_file),
                    "--info",
                ],
                env=clean_env,
                capture_output=True,
                text=True,
                check=False,
            )
            assert r_info.returncode == 0, (r_info.returncode, r_info.stderr)
            info = json.loads(r_info.stdout.strip())
            assert info["version"] == "1.0.0" and info["protocol"] == 1 and info["port"] == bridge_port
            print("  [PASS] real bridge <-> ohos-cli-client --info")

            # Python SDK against real C daemon
            py_cli = OhosBridgeClient(port=bridge_port, token=bridge_tok, timeout=15.0)
            assert py_cli.ping().startswith("PONG ohos-cli-bridge/1.0.0")
            r_deny = py_cli.exec("rm")
            assert r_deny.exit_code == 126 and "command not allowed" in r_deny.stderr, r_deny
            bad_cli = OhosBridgeClient(port=bridge_port, token="wrong-token")
            try:
                bad_cli.ping()
                raise AssertionError("expected bad token rejection")
            except RuntimeError as e:
                assert "unauthorized token" in str(e), str(e)
            print("  [PASS] real bridge allowlist (126) & bad token (13)")

            # 3. Invalid cwd fails with 125 + stderr chdir message
            missing_cwd = str(td / "does-not-exist-subdir")
            r_cwd = py_cli.exec("echo-demo", ["hi"], cwd=missing_cwd)
            assert r_cwd.exit_code == 125 and "chdir" in r_cwd.stderr, r_cwd
            print("  [PASS] real bridge invalid cwd returns exit=125 + chdir stderr")

            # 4. 256 KB STDIN + 256 KB interleaved STDOUT anti-deadlock stress test
            payload = (os.urandom(1024) * 256)
            expected_sha = hashlib.sha256(payload).hexdigest()
            r_dup = py_cli.exec("duplex-demo", stdin_data=payload)
            assert r_dup.exit_code == 0, (r_dup.exit_code, r_dup.stderr)
            assert r_dup.stdout.startswith("A" * (128 * 1024))
            assert f"LEN={len(payload)} SHA256={expected_sha}" in r_dup.stdout, r_dup.stdout[-200:]
            print("  [PASS] real bridge 256 KB STDIN + 256 KB STDOUT duplex anti-deadlock")

            # 5. Client disconnect terminates sleep 30 child process group
            child_pid_file = td / "sleep.pid"
            sock = socket.create_connection(("127.0.0.1", bridge_port), timeout=5)
            try:
                req = f"{bridge_tok}\tsleep-demo\t\t1\n{child_pid_file}\n".encode("utf-8")
                sock.sendall(req)
                # Read first STDOUT frame ("READY\n")
                hdr = sock.recv(5)
                assert len(hdr) == 5, hdr
                ftype, flen = struct.unpack(">BI", hdr)
                data = sock.recv(flen)
                assert ftype == FRAME_STDOUT and b"READY" in data, (ftype, data)
            finally:
                sock.close()

            sleep_pid = int(child_pid_file.read_text(encoding="utf-8").strip())
            assert wait_pid_gone(sleep_pid, timeout=6.0), f"sleep child pid {sleep_pid} survived disconnect"
            print("  [PASS] real bridge disconnect terminates child process group")

            # 6. Start real ohos-ui-server and test security + new fields + restart route
            ui_tok = "e2e-ui-token-1a2b3c4d5e6f"
            ui_tok_file = share_dir / "ohos-ui.token"
            ui_tok_file.write_text(ui_tok + "\n", encoding="utf-8")
            ui_port = pick_free_port()
            ui_proc = subprocess.Popen(
                [
                    str(bin_dir / "ohos-ui-server"),
                    "--port",
                    str(ui_port),
                    "--token-file",
                    str(ui_tok_file),
                ],
                env=clean_env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            wait_port(ui_port)

            st, body = http_req(ui_port, "GET", "/")
            assert st == 200 and "ohos-ai-kit" in body, (st, len(body))

            st, _ = http_req(ui_port, "GET", "/api/status")
            assert st == 401, st

            st, _ = http_req(
                ui_port,
                "GET",
                "/api/status",
                headers={"Host": "evil.com", "X-OHOS-UI-Token": ui_tok},
            )
            assert st == 403, st

            for bad_origin in ("https://evil.com", "http://127.0.0.1.evil.com"):
                st, _ = http_req(
                    ui_port,
                    "GET",
                    "/api/status",
                    headers={"Origin": bad_origin, "X-OHOS-UI-Token": ui_tok},
                )
                assert st == 403, (bad_origin, st)

            st, body = http_req(
                ui_port,
                "GET",
                "/api/status",
                headers={
                    "Origin": f"http://127.0.0.1:{ui_port}",
                    "X-OHOS-UI-Token": ui_tok,
                },
            )
            assert st == 200, (st, body)
            status_obj = json.loads(body)
            assert status_obj["bridge_running"] is True
            assert status_obj["ping_ok"] is True
            assert status_obj["ui_max_workers"] == 16
            assert status_obj["ui_workers"] >= 1
            ts = status_obj["tool_sizes"]
            for k in ("bridge", "client", "elf_audit", "probe_mmap", "ui_server", "sigsys_so"):
                assert ts[k] > 0, (k, ts)
            print("  [PASS] ohos-ui-server 200 /, 401, 403 Host/Origin, 200 tool_sizes & ui_workers")

            st, body = http_req(
                ui_port,
                "POST",
                "/api/bridge/restart?sigsys=1",
                headers={"X-OHOS-UI-Token": ui_tok},
            )
            assert st == 200, (st, body)
            robj = json.loads(body)
            assert robj["exit_code"] == 0, robj
            log_txt = restart_log.read_text(encoding="utf-8")
            assert "STOP\n" in log_txt and "START --sigsys\n" in log_txt, log_txt
            print("  [PASS] ohos-ui-server POST /api/bridge/restart?sigsys=1")

            # 7. ohos-elf-audit on synthetic ARM64 ELF64 binaries
            elf_ok = td / "valid_arm64.elf"
            elf_rwx = td / "rwx_arm64.elf"
            make_arm64_elf64(elf_ok, 4 | 1)       # PF_R | PF_X
            make_arm64_elf64(elf_rwx, 4 | 2 | 1)  # PF_R | PF_W | PF_X

            r_eok = subprocess.run(
                [str(bin_dir / "ohos-elf-audit"), "--static", "--json", str(elf_ok)],
                env=clean_env,
                capture_output=True,
                text=True,
                check=False,
            )
            assert r_eok.returncode == 0, (r_eok.returncode, r_eok.stdout, r_eok.stderr)
            j_ok = json.loads(r_eok.stdout.strip())
            assert j_ok["status"] == "PASS" and j_ok["risks"]["rwx_segment"] is False, j_ok

            r_erwx = subprocess.run(
                [str(bin_dir / "ohos-elf-audit"), "--static", "--json", str(elf_rwx)],
                env=clean_env,
                capture_output=True,
                text=True,
                check=False,
            )
            j_rwx = json.loads(r_erwx.stdout.strip())
            assert j_rwx["status"] == "RISK" and j_rwx["risks"]["rwx_segment"] is True, j_rwx
            print("  [PASS] ohos-elf-audit synthetic PASS + RWX RISK detection")

            # 8. probe_mmap smoke test (--help or binary exists & runs)
            r_pm = subprocess.run(
                [str(bin_dir / "probe_mmap"), "--help"],
                env=clean_env,
                capture_output=True,
                text=True,
                check=False,
            )
            assert r_pm.returncode in (0, 2), (r_pm.returncode, r_pm.stderr)
            print("  [PASS] probe_mmap compiled & executable smoke test")

        finally:
            for proc in (ui_proc, bridge_proc):
                if proc and proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=3)

    print("=== ALL NATIVE C E2E TESTS PASSED ===")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
