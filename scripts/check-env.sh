#!/bin/sh
PASS=0
WARN=0
FAIL=0
REPORT_MODE=0
DO_SIGSYS_TEST=0

for arg in "$@"; do
  case "$arg" in
    --report) REPORT_MODE=1 ;;
    --sigsys-test) DO_SIGSYS_TEST=1 ;;
    -h|--help)
      echo "Usage: check-env.sh [--report] [--sigsys-test]"
      echo "  --report       Print sanitized diagnostic header suitable for GitHub Issues"
      echo "  --sigsys-test  Run ohos-run --selftest to verify libohos_sigsys.so live"
      exit 0
      ;;
    *)
      echo "error: unknown option: $arg (try --help)" >&2
      exit 2
      ;;
  esac
done

ok()   { PASS=$((PASS + 1)); printf '[PASS] %s\n' "$1"; }
warn() { WARN=$((WARN + 1)); printf '[WARN] %s\n' "$1"; }
fail() { FAIL=$((FAIL + 1)); printf '[FAIL] %s\n' "$1"; }

BIN_DIR="$HOME/.local/bin"
LIB_DIR="$HOME/.local/lib"
SHARE_DIR="$HOME/.local/share"
PIDFILE="$SHARE_DIR/ohos-cli-bridge.pid"
PORTFILE="$SHARE_DIR/ohos-cli-bridge.port"
UI_PIDFILE="$SHARE_DIR/ohos-ui-server.pid"
UI_PORTFILE="$SHARE_DIR/ohos-ui-server.port"
TOKENFILE="$SHARE_DIR/ohos-cli-bridge.token"
ALLOWLIST="${OHOS_CLI_BRIDGE_ALLOWLIST:-agy,traecli}"

echo "=== ohos-ai-kit Environment Check (v1.0.0) ==="

if [ "$REPORT_MODE" -eq 1 ]; then
  echo "--- Sanitized Report Metadata ---"
  echo "kernel: $(uname -srm 2>/dev/null || echo unknown)"
  echo "date:   $(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || echo unknown)"
  echo "token:  <redacted>"
  echo "---------------------------------"
fi

ARCH="$(uname -m 2>/dev/null || echo unknown)"
if [ "$ARCH" = "aarch64" ] || [ "$ARCH" = "arm64" ]; then
  ok "architecture: $ARCH"
else
  warn "architecture: $ARCH (prebuilt binaries target aarch64-linux-ohos)"
fi

if [ -n "${HOME:-}" ] && [ -d "$HOME" ]; then
  ok "HOME is valid"
else
  fail "HOME is missing or not a directory"
fi

case ":${PATH:-}:" in
  *":$BIN_DIR:"*) ok "PATH includes ~/.local/bin" ;;
  *) warn "PATH does not include ~/.local/bin (add: export PATH=\"\$HOME/.local/bin:\$PATH\")" ;;
esac

for f in ohos-cli-bridge ohos-cli-client ohos-elf-audit probe_mmap ohos-ui-server; do
  if [ -x "$BIN_DIR/$f" ]; then
    ok "binary executable: ~/.local/bin/$f"
  else
    fail "binary missing or not executable: ~/.local/bin/$f"
  fi
done

if [ -r "$LIB_DIR/libohos_sigsys.so" ]; then
  ok "library present: ~/.local/lib/libohos_sigsys.so"
else
  warn "library missing: ~/.local/lib/libohos_sigsys.so (SIGSYS guard disabled)"
fi

for s in start-cli-bridge.sh stop-cli-bridge.sh ohos-run.sh ohos-ui.sh xdg-open-tty.sh check-env.sh; do
  if [ -x "$BIN_DIR/$s" ]; then
    ok "script executable: ~/.local/bin/$s"
  else
    warn "script missing or not executable: ~/.local/bin/$s"
  fi
done

for lk in xdg-open ohos-run ohos-ui ohos-bridge-start ohos-bridge-stop ohos-check; do
  if [ -L "$BIN_DIR/$lk" ]; then
    target="$(readlink "$BIN_DIR/$lk" 2>/dev/null || echo unknown)"
    ok "symlink ready: ~/.local/bin/$lk -> $(basename "$target")"
  elif [ -x "$BIN_DIR/$lk" ]; then
    warn "shortcut exists but is not a symlink: ~/.local/bin/$lk"
  else
    warn "shortcut symlink missing: ~/.local/bin/$lk"
  fi
done

TEST_TMP="${TMPDIR:-$HOME/.cache/cli-tmp}"
PROBE_FILE="$TEST_TMP/.ohos-write-probe-$$"
if mkdir -p "$TEST_TMP" 2>/dev/null && ( : > "$PROBE_FILE" ) 2>/dev/null; then
  rm -f "$PROBE_FILE"
  ok "TMPDIR real write test passed"
else
  fail "TMPDIR not writable (set export TMPDIR=\"\$HOME/.cache/cli-tmp\")"
fi

if [ -n "${OHOS_CLI_BRIDGE_TOKEN:-}" ]; then
  ok "bridge auth token provided via env (redacted)"
elif [ -s "$TOKENFILE" ]; then
  ok "token file present: ~/.local/share/ohos-cli-bridge.token"
else
  warn "no custom token yet (start-cli-bridge.sh will generate one)"
fi

BRIDGE_PORT="19380"
if [ -s "$PORTFILE" ]; then
  BP_RAW="$(tr -d ' \n\r\t' < "$PORTFILE" 2>/dev/null || true)"
  case "$BP_RAW" in
    ''|*[!0-9]*) ;;
    *) BRIDGE_PORT="$BP_RAW" ;;
  esac
fi

if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE" 2>/dev/null)" 2>/dev/null; then
  ok "bridge daemon running (pid=$(cat "$PIDFILE"), port=$BRIDGE_PORT)"
  if [ -x "$BIN_DIR/ohos-cli-client" ] && [ -s "$TOKENFILE" ]; then
    PING_RES="$("$BIN_DIR/ohos-cli-client" --port "$BRIDGE_PORT" --token-file "$TOKENFILE" --ping 2>/dev/null || true)"
    case "$PING_RES" in
      PONG*) ok "live loopback PING handshake: $PING_RES" ;;
      *) warn "bridge process running on port $BRIDGE_PORT but PING handshake failed" ;;
    esac
  fi
else
  warn "bridge daemon not running (start with: ohos-bridge-start)"
fi

if [ -f "$UI_PIDFILE" ] && kill -0 "$(cat "$UI_PIDFILE" 2>/dev/null)" 2>/dev/null; then
  UI_PORT="19381"
  if [ -s "$UI_PORTFILE" ]; then
    UP_RAW="$(tr -d ' \n\r\t' < "$UI_PORTFILE" 2>/dev/null || true)"
    case "$UP_RAW" in
      ''|*[!0-9]*) ;;
      *) UI_PORT="$UP_RAW" ;;
    esac
  fi
  ok "web gui server running (pid=$(cat "$UI_PIDFILE"), url=http://127.0.0.1:$UI_PORT/)"
else
  warn "web gui server not running (start with: ohos-ui start)"
fi

if [ "$DO_SIGSYS_TEST" -eq 1 ]; then
  if [ -x "$BIN_DIR/ohos-run.sh" ] && [ -r "$LIB_DIR/libohos_sigsys.so" ]; then
    SELFTEST_OUT="$("$BIN_DIR/ohos-run.sh" --selftest 2>&1 || true)"
    case "$SELFTEST_OUT" in
      *"selftest 425"*) ok "SIGSYS guard selftest executed: $(printf '%s' "$SELFTEST_OUT" | tr '\n' ' ')" ;;
      *) warn "SIGSYS guard selftest did not emit expected output (glibc/libc mismatch?)" ;;
    esac
  else
    warn "cannot run --sigsys-test (missing ohos-run.sh or libohos_sigsys.so)"
  fi
fi

echo "--- Allowlist commands ($ALLOWLIST) ---"
OLD_IFS="$IFS"
IFS=','
for raw in $ALLOWLIST; do
  cmd="$(printf '%s' "$raw" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
  [ -z "$cmd" ] && continue
  if [ -x "$BIN_DIR/$cmd" ]; then
    ok "allowlisted command ready: ~/.local/bin/$cmd"
  else
    warn "allowlisted command not installed: ~/.local/bin/$cmd (install from official upstream)"
  fi
done
IFS="$OLD_IFS"

echo "=== Summary: PASS=$PASS WARN=$WARN FAIL=$FAIL ==="
if [ "$FAIL" -gt 0 ]; then
  exit 1
fi
exit 0
