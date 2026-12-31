#!/bin/sh
# ohos-run.sh — Run commands on HarmonyOS 7 with optional SIGSYS guard, --jitless, writable TMPDIR, and xdg-open shim
set -eu

VERSION="1.0.0"
LIB_SO="$HOME/.local/lib/libohos_sigsys.so"
BIN_DIR="$HOME/.local/bin"
TMP_CACHE="${TMPDIR:-$HOME/.cache/cli-tmp}"
USE_SIGSYS=1
DEBUG_SIGSYS=0
DO_SELFTEST=0
USE_JITLESS=0
DRY_RUN=0

usage() {
  cat <<EOF
ohos-run v$VERSION — HarmonyOS 7 safe launcher for CLI & Node.js tools
Usage:
  ohos-run [options] [--] <cmd> [args...]
  ohos-run --selftest
Options:
  --debug       Enable OHOS_SIGSYS_DEBUG=1 stderr logging
  --no-sigsys   Do not preload libohos_sigsys.so
  --jitless     Append --jitless to NODE_OPTIONS (for V8 without RW->RX mprotect)
  --dry-run     Print effective environment and command without executing
  --selftest    Run syscall 425/293 SIGSYS guard self-test
  -v, --version Print version and exit
  -h, --help    Show this help
EOF
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    -h|--help)
      usage
      exit 0
      ;;
    -v|--version)
      echo "ohos-run $VERSION"
      exit 0
      ;;
    --debug)
      DEBUG_SIGSYS=1
      shift
      ;;
    --no-sigsys)
      USE_SIGSYS=0
      shift
      ;;
    --jitless)
      USE_JITLESS=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    --selftest)
      DO_SELFTEST=1
      DEBUG_SIGSYS=1
      shift
      ;;
    --)
      shift
      break
      ;;
    -*)
      echo "ohos-run: unknown option: $1 (try --help)" >&2
      exit 2
      ;;
    *)
      break
      ;;
  esac
done

mkdir -p "$TMP_CACHE" 2>/dev/null || true
export TMPDIR="$TMP_CACHE"

case ":${PATH:-}:" in
  *":$BIN_DIR:"*) ;;
  *) export PATH="$BIN_DIR:${PATH:-}" ;;
esac

if [ "$USE_JITLESS" -eq 1 ]; then
  case " ${NODE_OPTIONS:-} " in
    *" --jitless "*) ;;
    *)
      if [ -n "${NODE_OPTIONS:-}" ]; then
        export NODE_OPTIONS="$NODE_OPTIONS --jitless"
      else
        export NODE_OPTIONS="--jitless"
      fi
      ;;
  esac
fi

if [ "$USE_SIGSYS" -eq 1 ]; then
  if [ -r "$LIB_SO" ]; then
    if [ -n "${LD_PRELOAD:-}" ]; then
      case ":$LD_PRELOAD:" in
        *":$LIB_SO:"*) ;;
        *) export LD_PRELOAD="$LIB_SO:$LD_PRELOAD" ;;
      esac
    else
      export LD_PRELOAD="$LIB_SO"
    fi
  else
    if [ "$DO_SELFTEST" -eq 1 ]; then
      echo "error: libohos_sigsys.so not found at $LIB_SO" >&2
      exit 1
    fi
    echo "[ohos-run] warning: $LIB_SO not found; running without SIGSYS guard" >&2
  fi
fi

if [ "$DEBUG_SIGSYS" -eq 1 ]; then
  export OHOS_SIGSYS_DEBUG=1
fi

if [ "$DO_SELFTEST" -eq 1 ]; then
  export OHOS_SIGSYS_SELFTEST=1
  if [ "$DRY_RUN" -eq 1 ]; then
    echo "DRY_RUN: selftest=1 LD_PRELOAD=${LD_PRELOAD:-} TMPDIR=$TMPDIR NODE_OPTIONS=${NODE_OPTIONS:-}"
    exit 0
  fi
  if TRUE_BIN="$(command -v true 2>/dev/null)" && [ -x "$TRUE_BIN" ]; then
    exec "$TRUE_BIN"
  elif [ -x /bin/true ]; then
    exec /bin/true
  elif [ -x /system/bin/true ]; then
    exec /system/bin/true
  elif [ -x /bin/sh ]; then
    exec /bin/sh -c 'exit 0'
  elif [ -x /system/bin/sh ]; then
    exec /system/bin/sh -c 'exit 0'
  else
    exec sh -c 'exit 0'
  fi
fi

if [ "$#" -lt 1 ]; then
  usage >&2
  exit 2
fi

if [ "$DRY_RUN" -eq 1 ]; then
  echo "TMPDIR=$TMPDIR"
  echo "LD_PRELOAD=${LD_PRELOAD:-}"
  echo "NODE_OPTIONS=${NODE_OPTIONS:-}"
  echo "PATH=$PATH"
  printf 'CMD='
  printf '%s ' "$@"
  echo ""
  exit 0
fi

exec "$@"
