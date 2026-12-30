#!/bin/sh
# SiliconBSD — host bootstrap and prerequisite check (macOS on Apple Silicon).
#
# This script does NOT modify the host boot configuration, partitions or
# macOS installation.  It checks the tools needed by the build/VM scripts and
# creates the (git-ignored) build directory layout under build/.
#
# Usage: ./scripts/bootstrap.sh [--install]
#   --install   install missing Homebrew packages with `brew install`
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")
INSTALL=0
[ "${1:-}" = "--install" ] && INSTALL=1

missing=""
check() {
    name=$1
    if command -v "$name" >/dev/null 2>&1; then
        printf '  ok    %-24s %s\n' "$name" "$(command -v "$name")"
    else
        printf '  MISSING %-22s\n' "$name"
        missing="$missing $name"
    fi
}

echo "SiliconBSD host prerequisite check"
uname -a
echo

echo "Required tools:"
check python3
check git
check curl
check xz
check qemu-system-aarch64
check qemu-img

EDK2=${EDK2_AARCH64:-/opt/homebrew/share/qemu/edk2-aarch64-code.fd}
if [ -f "$EDK2" ]; then
    echo "  ok    EDK2 firmware            $EDK2"
else
    echo "  MISSING EDK2 firmware        $EDK2 (set EDK2_AARCH64 or install qemu)"
    missing="$missing edk2"
fi

if [ -n "$missing" ]; then
    if [ "$INSTALL" = 1 ]; then
        if command -v brew >/dev/null 2>&1; then
            echo
            echo "Installing missing Homebrew packages: qemu xz"
            brew install qemu xz
        else
            echo "ERROR: Homebrew not found; install qemu and xz manually." >&2
            exit 1
        fi
    else
        echo
        echo "ERROR: missing:$missing"
        echo "Install with: brew install qemu xz   (or re-run with --install)"
        exit 1
    fi
fi

echo
echo "Optional tools (needed for later milestones, not milestone 1):"
for t in clang ld.lld dtc bmake; do
    if command -v "$t" >/dev/null 2>&1; then
        printf '  ok    %-24s %s\n' "$t" "$(command -v "$t")"
    else
        printf '  --    %-24s (not found)\n' "$t"
    fi
done

echo
echo "Creating build directory layout (git-ignored):"
mkdir -p \
    "$PROJECT/build/vm" \
    "$PROJECT/build/freebsd" \
    "$PROJECT/build/logs" \
    "$PROJECT/third_party" \
    "$PROJECT/tests/logs" \
    "$PROJECT/tests/results"
echo "  $PROJECT/build/{vm,freebsd,logs}"
echo "  $PROJECT/tests/{logs,results}"
echo
echo "Bootstrap check complete."
