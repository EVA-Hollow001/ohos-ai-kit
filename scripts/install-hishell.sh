#!/bin/sh
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BIN_DIR="$HOME/.local/bin"
LIB_DIR="$HOME/.local/lib"
TMP_CACHE="$HOME/.cache/cli-tmp"
WRITE_PROFILE=0

for arg in "$@"; do
  case "$arg" in
    --write-profile) WRITE_PROFILE=1 ;;
    -h|--help)
      echo "Usage: install-hishell.sh [--write-profile]"
      echo "  --write-profile  Idempotently append PATH and TMPDIR exports to ~/.profile (and existing ~/.bashrc, ~/.zshrc)"
      exit 0
      ;;
    *)
      echo "error: unknown option: $arg (try --help)" >&2
      exit 2
      ;;
  esac
done

echo "=== ohos-ai-kit HiShell installer (v1.0.0) ==="
echo "Only original compatibility binaries, libraries, and scripts will be installed."
echo "No third-party closed-source packages are downloaded or bundled."
echo ""

mkdir -p "$BIN_DIR" "$LIB_DIR" "$HOME/.local/share" "$TMP_CACHE"

copy_exec() {
  src="$1"
  dst_dir="$2"
  name="$(basename "$src")"
  if [ -f "$src" ]; then
    cp -f "$src" "$dst_dir/$name"
    chmod +x "$dst_dir/$name"
    echo "[OK]   installed $dst_dir/$name"
    return 0
  fi
  return 1
}

for b in ohos-cli-bridge ohos-cli-client ohos-elf-audit probe_mmap ohos-ui-server; do
  if ! copy_exec "$ROOT_DIR/dist/$b" "$BIN_DIR"; then
    echo "[WARN] dist/$b not found (source-only package? run scripts/build-ohos-tools.ps1 first)."
  fi
done

if ! copy_exec "$ROOT_DIR/dist/libohos_sigsys.so" "$LIB_DIR"; then
  echo "[WARN] dist/libohos_sigsys.so not found (SIGSYS preload guard unavailable until built)."
fi

for s in start-cli-bridge.sh stop-cli-bridge.sh ohos-run.sh ohos-ui.sh xdg-open-tty.sh check-env.sh uninstall-hishell.sh; do
  if ! copy_exec "$SCRIPT_DIR/$s" "$BIN_DIR"; then
    echo "[WARN] missing script: $SCRIPT_DIR/$s"
  fi
done

make_link() {
  target_file="$1"
  link_name="$2"
  link_path="$BIN_DIR/$link_name"
  if [ -L "$link_path" ]; then
    ln -sf "$target_file" "$link_path"
    echo "[OK]   updated symlink $link_path -> $target_file"
  elif [ -e "$link_path" ]; then
    echo "[WARN] $link_path already exists and is not a symlink; leaving untouched."
  else
    ln -s "$target_file" "$link_path"
    echo "[OK]   created symlink $link_path -> $target_file"
  fi
}

make_link "$BIN_DIR/xdg-open-tty.sh" "xdg-open"
make_link "$BIN_DIR/ohos-run.sh" "ohos-run"
make_link "$BIN_DIR/ohos-ui.sh" "ohos-ui"
make_link "$BIN_DIR/start-cli-bridge.sh" "ohos-bridge-start"
make_link "$BIN_DIR/stop-cli-bridge.sh" "ohos-bridge-stop"
make_link "$BIN_DIR/check-env.sh" "ohos-check"

append_profile() {
  pf="$1"
  if [ -f "$pf" ] && grep -q '# >>> ohos-ai-kit >>>' "$pf" 2>/dev/null; then
    echo "[SKIP] profile block already present in $pf"
    return 0
  fi
  {
    printf '\n# >>> ohos-ai-kit >>>\n'
    printf 'export PATH="$HOME/.local/bin:$PATH"\n'
    printf 'export TMPDIR="$HOME/.cache/cli-tmp"\n'
    printf '# <<< ohos-ai-kit <<<\n'
  } >> "$pf"
  echo "[OK]   appended PATH and TMPDIR block to $pf"
}

if [ "$WRITE_PROFILE" -eq 1 ]; then
  append_profile "$HOME/.profile"
  for rc in "$HOME/.bashrc" "$HOME/.zshrc"; do
    if [ -f "$rc" ]; then
      append_profile "$rc"
    fi
  done
fi

echo ""
echo "Next steps:"
if [ "$WRITE_PROFILE" -eq 1 ]; then
  echo "  1. Reload your shell profile (or open a new terminal):"
  echo "       . \"\$HOME/.profile\""
else
  echo "  1. Ensure your shell profile exports (or re-run with --write-profile):"
  echo "       export PATH=\"\$HOME/.local/bin:\$PATH\""
  echo "       export TMPDIR=\"\$HOME/.cache/cli-tmp\""
fi
echo "  2. Run full environment check:"
echo "       ohos-check"
echo "  3. Start bridge daemon (with live PING check):"
echo "       ohos-bridge-start"
echo "  4. Audit any ARM64 ELF binary/library:"
echo "       ohos-elf-audit /path/to/binary"
echo "  5. Launch CLI tools with SIGSYS guard + TMPDIR:"
echo "       ohos-run --selftest"
echo "  6. Launch local Web GUI on 127.0.0.1:19381:"
echo "       ohos-ui start"
