#!/bin/sh
set -eu

PURGE=0
if [ "${1:-}" = "--purge" ]; then
  PURGE=1
elif [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
  echo "Usage: uninstall-hishell.sh [--purge]"
  echo "  --purge  Also remove logs and auth token under ~/.local/share/"
  exit 0
fi

BIN_DIR="$HOME/.local/bin"
LIB_DIR="$HOME/.local/lib"
SHARE_DIR="$HOME/.local/share"

if [ -x "$BIN_DIR/stop-cli-bridge.sh" ]; then
  "$BIN_DIR/stop-cli-bridge.sh" || true
fi

if [ -x "$BIN_DIR/ohos-ui.sh" ]; then
  "$BIN_DIR/ohos-ui.sh" stop || true
fi

for f in \
  ohos-cli-bridge ohos-cli-client ohos-elf-audit probe_mmap ohos-ui-server \
  start-cli-bridge.sh stop-cli-bridge.sh ohos-run.sh ohos-ui.sh xdg-open-tty.sh check-env.sh uninstall-hishell.sh \
  ohos-run ohos-ui ohos-bridge-start ohos-bridge-stop ohos-check; do
  if [ -e "$BIN_DIR/$f" ] || [ -L "$BIN_DIR/$f" ]; then
    rm -f "$BIN_DIR/$f"
    echo "[OK]   removed $BIN_DIR/$f"
  fi
done

if [ -L "$BIN_DIR/xdg-open" ]; then
  target="$(readlink "$BIN_DIR/xdg-open" 2>/dev/null || echo "")"
  case "$target" in
    *xdg-open-tty.sh)
      rm -f "$BIN_DIR/xdg-open"
      echo "[OK]   removed symlink $BIN_DIR/xdg-open"
      ;;
  esac
fi

if [ -f "$LIB_DIR/libohos_sigsys.so" ]; then
  rm -f "$LIB_DIR/libohos_sigsys.so"
  echo "[OK]   removed $LIB_DIR/libohos_sigsys.so"
fi

rm -f "$SHARE_DIR/ohos-cli-bridge.pid" "$SHARE_DIR/ohos-cli-bridge.port" \
      "$SHARE_DIR/ohos-ui-server.pid" "$SHARE_DIR/ohos-ui-server.port"

if [ "$PURGE" -eq 1 ]; then
  rm -f "$SHARE_DIR/ohos-cli-bridge.log" "$SHARE_DIR/ohos-cli-bridge.token" \
        "$SHARE_DIR/ohos-ui-server.log" "$SHARE_DIR/ohos-ui.token"
  echo "[OK]   purged bridge/UI logs and tokens"
fi

echo "=== ohos-ai-kit uninstalled cleanly ==="
