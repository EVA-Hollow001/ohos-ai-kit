#!/bin/sh
# ohos-ui.sh — Start/stop/inspect ohos-ai-kit local Web GUI (127.0.0.1:19381)
set -eu

VERSION="1.0.0"
BIN="$HOME/.local/bin/ohos-ui-server"
SHARE_DIR="$HOME/.local/share"
LOG="$SHARE_DIR/ohos-ui-server.log"
PIDFILE="$SHARE_DIR/ohos-ui-server.pid"
PORTFILE="$SHARE_DIR/ohos-ui-server.port"
TOKENFILE="$SHARE_DIR/ohos-ui.token"
PORT="${OHOS_UI_PORT:-19381}"
PORT_EXPLICIT=0
ACTION="start"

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

if [ "$#" -ge 1 ]; then
  case "$1" in
    start|stop|status|url) ACTION="$1"; shift ;;
    -h|--help)
      echo "ohos-ui v$VERSION — Manage local Web GUI server (127.0.0.1:$PORT)"
      echo "Usage: ohos-ui [start|stop|status|url] [--port <port>]"
      exit 0
      ;;
    -v|--version)
      echo "ohos-ui $VERSION"
      exit 0
      ;;
    --port) ;;
    *)
      echo "error: unknown command or option: $1 (try --help)" >&2
      exit 2
      ;;
  esac
fi

while [ "$#" -gt 0 ]; do
  case "$1" in
    --port)
      if [ "$#" -ge 2 ]; then
        PORT="$2"
        validate_port "$PORT"
        PORT_EXPLICIT=1
        shift 2
      else
        echo "error: --port requires a value" >&2
        exit 2
      fi
      ;;
    *)
      echo "error: unknown option: $1 (try --help)" >&2
      exit 2
      ;;
  esac
done

validate_port "$PORT"
mkdir -p "$SHARE_DIR"

active_port() {
  if [ "$PORT_EXPLICIT" -eq 0 ] && [ -s "$PORTFILE" ]; then
    P="$(tr -d ' \n\r\t' < "$PORTFILE" 2>/dev/null || true)"
    case "$P" in
      ''|*[!0-9]*) printf '%s' "$PORT" ;;
      *) printf '%s' "$P" ;;
    esac
  else
    printf '%s' "$PORT"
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

ensure_token() {
  if [ ! -s "$TOKENFILE" ]; then
    TOK=""
    if [ -r /proc/sys/kernel/random/uuid ]; then
      TOK="$(tr -d '-\r\n ' < /proc/sys/kernel/random/uuid 2>/dev/null || true)"
    fi
    if [ -z "$TOK" ] && [ -r /dev/urandom ]; then
      if command -v od >/dev/null 2>&1; then
        TOK="$(head -c 16 /dev/urandom | od -An -tx1 | tr -d ' \n\r\t')"
      elif command -v hexdump >/dev/null 2>&1; then
        TOK="$(head -c 16 /dev/urandom | hexdump -ve '1/1 "%02x"' | tr -d ' \n\r\t')"
      fi
    fi
    if [ -z "$TOK" ]; then
      echo "error: cannot generate random UI token (no /proc/sys/kernel/random/uuid, od, or hexdump)." >&2
      exit 1
    fi
    umask 077
    TMP_TOK="$TOKENFILE.tmp.$$"
    printf '%s\n' "$TOK" > "$TMP_TOK"
    chmod 600 "$TMP_TOK" 2>/dev/null || true
    mv -f "$TMP_TOK" "$TOKENFILE"
    chmod 600 "$TOKENFILE" 2>/dev/null || true
  fi
}

case "$ACTION" in
  stop)
    if [ -f "$PIDFILE" ]; then
      PID="$(cat "$PIDFILE" 2>/dev/null || true)"
      if pid_matches "$PID" "ohos-ui-server"; then
        kill -TERM "$PID" 2>/dev/null || true
        i=0
        while [ "$i" -lt 10 ]; do
          if ! pid_matches "$PID" "ohos-ui-server"; then
            break
          fi
          sleep 1
          i=$((i + 1))
        done
        if pid_matches "$PID" "ohos-ui-server"; then
          kill -KILL "$PID" 2>/dev/null || true
        fi
        echo "ohos-ui-server stopped (pid=$PID)"
      else
        echo "ohos-ui-server process already exited (or pid reused)"
      fi
      rm -f "$PIDFILE" "$PORTFILE"
    else
      rm -f "$PORTFILE"
      echo "ohos-ui-server is not running"
    fi
    ;;
  status)
    CUR_PORT="$(active_port)"
    PID="$(cat "$PIDFILE" 2>/dev/null || true)"
    if [ -f "$PIDFILE" ] && pid_matches "$PID" "ohos-ui-server"; then
      echo "ohos-ui-server running (pid=$PID) on http://127.0.0.1:$CUR_PORT/"
    else
      echo "ohos-ui-server stopped"
      exit 1
    fi
    ;;
  url)
    ensure_token
    CUR_PORT="$(active_port)"
    TOK="$(tr -d ' \n\r\t' < "$TOKENFILE")"
    echo "http://127.0.0.1:$CUR_PORT/?token=$TOK"
    ;;
  start)
    if [ ! -x "$BIN" ]; then
      echo "error: ohos-ui-server not found at $BIN" >&2
      exit 1
    fi
    PID="$(cat "$PIDFILE" 2>/dev/null || true)"
    if [ -f "$PIDFILE" ] && pid_matches "$PID" "ohos-ui-server"; then
      CUR_PORT="$(active_port)"
      echo "ohos-ui-server already running (pid=$PID, port=$CUR_PORT)"
    else
      rm -f "$PIDFILE" "$PORTFILE"
      ensure_token
      nohup "$BIN" --port "$PORT" --token-file "$TOKENFILE" </dev/null >"$LOG" 2>&1 &
      echo $! > "$PIDFILE"
      sleep 1
      if ! pid_matches "$(cat "$PIDFILE" 2>/dev/null || true)" "ohos-ui-server"; then
        echo "ohos-ui-server failed to start:" >&2
        cat "$LOG" >&2
        rm -f "$PIDFILE" "$PORTFILE"
        exit 1
      fi
      printf '%s\n' "$PORT" > "$PORTFILE"
      CUR_PORT="$PORT"
    fi
    TOK="$(tr -d ' \n\r\t' < "$TOKENFILE")"
    URL="http://127.0.0.1:$CUR_PORT/?token=$TOK"
    echo "ohos-ui-server ready: http://127.0.0.1:$CUR_PORT/"
    echo "Open URL with token in your tablet browser (token stored in $TOKENFILE):"
    echo "  $URL"
    ;;
esac
