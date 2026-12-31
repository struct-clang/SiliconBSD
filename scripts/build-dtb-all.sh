#!/bin/sh
# SiliconBSD — compile all Apple board DTBs from the pinned Asahi Linux tree
# into build/dt/apple/<board>.dtb.  Used by build-boot-bin.sh (m1n1 scans
# concatenated DTBs and selects the one matching the current board).
#
# Usage: ./scripts/build-dtb-all.sh
# Environment:
#   DTB_DIR  output directory (default: build/dt/apple)
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")
DTB_DIR=${DTB_DIR:-"$PROJECT/build/dt/apple"}
SRC_DTS_DIR="$PROJECT/third_party/asahi-linux/arch/arm64/boot/dts/apple"

if [ ! -d "$SRC_DTS_DIR" ]; then
    echo "ERROR: $SRC_DTS_DIR not found; run scripts/fetch-upstream.sh first." >&2
    exit 1
fi

mkdir -p "$DTB_DIR"
ok=0
fail=0
for dts in "$SRC_DTS_DIR"/*.dts; do
    board=$(basename "$dts" .dts)
    # Apple Silicon Mac SoCs: M1/M2/M3/M4 families (t6000..t6041, t8103..t8142).
    # Older iPhone/iPad/T2 SoCs (t8010/t8011/t8012/t8015) are out of scope and
    # some of their DTS need non-checked-out Linux include paths.
    case "$board" in
        t6*|t81*) ;;
        *) continue ;;
    esac
    if "$HERE/build-dtb.sh" "$board" "$DTB_DIR/$board.dtb" >/dev/null; then
        ok=$((ok + 1))
    else
        echo "ERROR: failed to build $board.dtb" >&2
        fail=$((fail + 1))
    fi
done

if [ ! -f "$DTB_DIR/t8103-j313.dtb" ]; then
    echo "ERROR: target board t8103-j313.dtb was not built" >&2
    exit 1
fi
echo "built $ok Apple Silicon DTBs into $DTB_DIR ($fail failed)"
[ "$fail" -eq 0 ]
