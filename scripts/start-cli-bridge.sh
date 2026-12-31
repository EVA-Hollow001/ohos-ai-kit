#!/bin/sh
set -eu

BRIDGE="$HOME/.local/bin/ohos-cli-bridge"
CLIENT="$HOME/.local/bin/ohos-cli-client"
SHARE_DIR="$HOME/.local/share"
LOG="$SHARE_DIR/ohos-cli-bridge.log"
PIDFILE="$SHARE_DIR/ohos-cli-bridge.pid"
PORTFILE="$SHARE_DIR/ohos-cli-bridge.port"
TOKENFILE="$SHARE_DIR/ohos-cli-bridge.token"
PORT="19380"
EXTRA_SIGSYS=0

validate_port() {
  case "$1" in
    ''|*[!0-9]*)
      echo "error: invalid port '$1' (must be 1..65535)" >&2
      exit 2
      ;;
  esac
  if [ "$1" -lt 1 ] || [ "$1" -gt 65535 ]; then
    echo "error: invalid port '$1' (must be 1..65535)" >&2
    exit 2
  fi
}

pid_matches() {
  _pid="$1"
  _needle="$2"
  case "$_pid" in
    ''|*[!0-9]*) return 1 ;;
  esac
  kill -0 "$_pid" 2>/dev/null || return 1
  if [ -r "/proc/$_pid/cmdline" ]; then
    _cmd="$(tr '\0' ' ' < "/proc/$_pid/cmdline" 2>/dev/null || true)"
    if [ -n "$_cmd" ]; then
      case "$_cmd" in
        *"$_needle"*) return 0 ;;
        *) return 1 ;;
      esac
    fi
  fi
  return 0
}

generate_token() {
  _tok=""
  if [ -r /proc/sys/kernel/random/uuid ]; then
    _tok="$(tr -d '-\r\n ' < /proc/sys/kernel/random/uuid 2>/dev/null || true)"
  fi
  if [ -z "$_tok" ] && [ -r /dev/urandom ]; then
    if command -v od >/dev/null 2>&1; then
      _tok="$(head -c 16 /dev/urandom | od -An -tx1 | tr -d ' \n\r\t')"
    elif command -v hexdump >/dev/null 2>&1; then
      _tok="$(head -c 16 /dev/urandom | hexdump -ve '1/1 "%02x"' | tr -d ' \n\r\t')"
    fi
  fi
  printf '%s' "$_tok"
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --sigsys)
      EXTRA_SIGSYS=1
      shift
      ;;
    --port)
      if [ "$#" -ge 2 ]; then
        PORT="$2"
        validate_port "$PORT"
        shift 2
      else
        echo "error: --port requires a value" >&2
        exit 2
      fi
      ;;
    -v|--version)
      echo "start-cli-bridge 1.0.0"
      exit 0
      ;;
    -h|--help)
      echo "Usage: start-cli-bridge.sh [--sigsys] [--port <port> | <port>]"
      exit 0
      ;;
    [0-9]*)
      PORT="$1"
      validate_port "$PORT"
      shift
      ;;
    *)
      echo "error: unknown option: $1" >&2
      exit 2
      ;;
  esac
done

mkdir -p "$SHARE_DIR"

if [ ! -x "$BRIDGE" ]; then
  echo "error: bridge binary not found or not executable: $BRIDGE" >&2
  exit 1
fi

if [ -f "$PIDFILE" ]; then
  OLD_PID="$(cat "$PIDFILE" 2>/dev/null || true)"
  if pid_matches "$OLD_PID" "ohos-cli-bridge"; then
    CUR_PORT="$PORT"
    if [ -s "$PORTFILE" ]; then
      CUR_PORT="$(tr -d ' \n\r\t' < "$PORTFILE" 2>/dev/null || echo "$PORT")"
    fi
    echo "ohos-cli-bridge already running (pid=$OLD_PID, port=$CUR_PORT)"
    exit 0
  fi
  rm -f "$PIDFILE" "$PORTFILE"
fi

if [ ! -s "$TOKENFILE" ]; then
  NEW_TOK=""
  if [ -n "${OHOS_CLI_BRIDGE_TOKEN:-}" ]; then
    NEW_TOK="$OHOS_CLI_BRIDGE_TOKEN"
  else
    NEW_TOK="$(generate_token)"
  fi
  if [ -z "$NEW_TOK" ]; then
    echo "error: cannot generate random bridge token (no /proc/sys/kernel/random/uuid, od, or hexdump). Set OHOS_CLI_BRIDGE_TOKEN." >&2
    exit 1
  fi
  umask 077
  TMP_TOK="$TOKENFILE.tmp.$$"
  printf '%s\n' "$NEW_TOK" > "$TMP_TOK"
  chmod 600 "$TMP_TOK" 2>/dev/null || true
  mv -f "$TMP_TOK" "$TOKENFILE"
  chmod 600 "$TOKENFILE" 2>/dev/null || true
  echo "generated new bridge token at $TOKENFILE (mode 600)"
fi

if [ "$EXTRA_SIGSYS" -eq 1 ]; then
  nohup "$BRIDGE" --port "$PORT" --token-file "$TOKENFILE" --sigsys </dev/null >"$LOG" 2>&1 &
else
  nohup "$BRIDGE" --port "$PORT" --token-file "$TOKENFILE" </dev/null >"$LOG" 2>&1 &
fi
echo $! > "$PIDFILE"
sleep 1

if kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
  printf '%s\n' "$PORT" > "$PORTFILE"
  echo "ohos-cli-bridge started (pid=$(cat "$PIDFILE")) on 127.0.0.1:$PORT"
  echo "token file: $TOKENFILE (kept private, not printed)"
  if [ -x "$CLIENT" ]; then
    PING_OUT="$("$CLIENT" --port "$PORT" --token-file "$TOKENFILE" --ping 2>/dev/null || true)"
    if [ -n "$PING_OUT" ]; then
      echo "handshake check: $PING_OUT"
    fi
  fi
else
  echo "ohos-cli-bridge failed to start:" >&2
  cat "$LOG" >&2
  rm -f "$PIDFILE" "$PORTFILE"
  exit 1
fi
