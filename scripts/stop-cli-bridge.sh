#!/bin/sh
PIDFILE="$HOME/.local/share/ohos-cli-bridge.pid"
PORTFILE="$HOME/.local/share/ohos-cli-bridge.port"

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

if [ ! -f "$PIDFILE" ]; then
  rm -f "$PORTFILE"
  echo "ohos-cli-bridge is not running (no pid file: $PIDFILE)"
  exit 0
fi

PID="$(cat "$PIDFILE" 2>/dev/null || true)"
if [ -z "$PID" ]; then
  rm -f "$PIDFILE" "$PORTFILE"
  echo "removed empty pid file: $PIDFILE"
  exit 0
fi

if pid_matches "$PID" "ohos-cli-bridge"; then
  kill -TERM "$PID" 2>/dev/null || true
  i=0
  while [ "$i" -lt 10 ]; do
    if ! pid_matches "$PID" "ohos-cli-bridge"; then
      break
    fi
    sleep 1
    i=$((i + 1))
  done
  if pid_matches "$PID" "ohos-cli-bridge"; then
    kill -KILL "$PID" 2>/dev/null || true
  fi
  echo "ohos-cli-bridge stopped (pid=$PID)"
else
  echo "ohos-cli-bridge process $PID already exited (or pid reused)"
fi

rm -f "$PIDFILE" "$PORTFILE"
