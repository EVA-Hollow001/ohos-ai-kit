#!/bin/sh
if [ -n "${1:-}" ]; then
  mkdir -p "$HOME/.cache" 2>/dev/null || true
  printf '%s\n' "$1" > "$HOME/.cache/last-open-url.txt" 2>/dev/null || true
  if [ -w /dev/tty ]; then
    printf '\n[OPEN THIS URL IN BROWSER]:\n%s\n\n' "$1" > /dev/tty 2>/dev/null || true
  else
    printf '\n[OPEN THIS URL IN BROWSER]:\n%s\n\n' "$1" >&2
  fi
  aa start -A ohos.want.action.viewData -U "$1" >/dev/null 2>&1 || true
fi
exit 0
