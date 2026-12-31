#!/bin/sh
# SiliconBSD — build m1n1 (stage 1/2 boot loader) from the pinned checkout.
#
# Host build only.  Outputs are copied to build/boot-assets/ and hashed;
# nothing is installed on physical hardware.
#
# Usage: ./scripts/build-m1n1.sh
# Environment:
#   JOBS        parallel make jobs (default 2)
#   RUST_HOME   local rustup/cargo root (default build/toolchain/rust)
#   LLVM_BIN    Homebrew LLVM bin dir (default /opt/homebrew/opt/llvm/bin)
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")
M1N1="$PROJECT/third_party/m1n1"
RUST_HOME=${RUST_HOME:-"$PROJECT/build/toolchain/rust"}
LLVM_BIN=${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}
JOBS=${JOBS:-2}

if [ ! -d "$M1N1/src" ]; then
    echo "ERROR: $M1N1 not found; run scripts/fetch-upstream.sh first." >&2
    exit 1
fi
command -v make >/dev/null 2>&1 || { echo "ERROR: make not found" >&2; exit 1; }
for t in clang llvm-ar llvm-nm llvm-objcopy; do
    [ -x "$LLVM_BIN/$t" ] || { echo "ERROR: missing $LLVM_BIN/$t (brew install llvm)" >&2; exit 1; }
done
if [ ! -x "$LLVM_BIN/ld.lld" ] && ! command -v ld.lld >/dev/null 2>&1; then
    echo "ERROR: ld.lld not found (brew install lld / llvm)" >&2
    exit 1
fi

export CARGO_HOME="$RUST_HOME/cargo"
export RUSTUP_HOME="$RUST_HOME/rustup"
if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
    echo "== Installing local Rust toolchain into $RUST_HOME"
    mkdir -p "$RUST_HOME"
    curl -fsSL --retry 3 https://sh.rustup.rs -o "$RUST_HOME/rustup-init.sh"
    sh "$RUST_HOME/rustup-init.sh" -y --no-modify-path --profile minimal \
        --default-toolchain stable --target aarch64-unknown-none-softfloat \
        > "$RUST_HOME/install.log" 2>&1
fi
export PATH="$LLVM_BIN:$CARGO_HOME/bin:/opt/homebrew/bin:$PATH"
"$CARGO_HOME/bin/rustc" --version

LOG_DIR="$PROJECT/build/logs"
mkdir -p "$LOG_DIR" "$PROJECT/build/boot-assets"
LOG="$LOG_DIR/m1n1-build.log"
echo "== Building m1n1 (revision $(git -C "$M1N1" rev-parse HEAD 2>/dev/null || echo unknown))"
( cd "$M1N1" && make -j"$JOBS" ) > "$LOG" 2>&1 || {
    echo "ERROR: m1n1 build failed; see $LOG" >&2
    tail -30 "$LOG" >&2
    exit 1
}

cp "$M1N1/build/m1n1.bin" "$PROJECT/build/boot-assets/m1n1.bin"
{
    echo "m1n1_revision: $(git -C "$M1N1" rev-parse HEAD 2>/dev/null || echo unknown)"
    echo "rustc: $("$CARGO_HOME/bin/rustc" --version)"
    echo "target: aarch64-unknown-none-softfloat"
    echo "host_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "artifact: build/boot-assets/m1n1.bin"
    ls -l "$PROJECT/build/boot-assets/m1n1.bin"
    shasum -a 256 "$PROJECT/build/boot-assets/m1n1.bin"
    echo "full_build_log: $LOG (git-ignored)"
} > "$PROJECT/build/boot-assets/m1n1-facts.txt"

echo "m1n1 build OK:"
cat "$PROJECT/build/boot-assets/m1n1-facts.txt"
echo "NOTE: host artifact only; not tested on physical hardware."
