#!/bin/sh
# SiliconBSD — compile an Apple Silicon board DTB for the boot chain.
#
# Usage: ./scripts/build-dtb.sh [board] [output.dtb]
#   board       DTS basename under arch/arm64/boot/dts/apple
#               (default: t8103-j313 = MacBook Air M1, 2020 / MacBookAir10,1)
#   output.dtb  default: build/dt/<board>.dtb
#
# Environment:
#   DT_SOURCE   asahi (default, third_party/asahi-linux) or freebsd
#               (FreeBSD sys/contrib/device-tree import)
#   DTC         dtc binary to use.  Defaults to the newer dtc built in the
#               U-Boot build tree (build/uboot/scripts/dtc/dtc), which accepts
#               the floating-point properties in current Asahi DTS, falling
#               back to `dtc` from PATH.
#
# Requires: clang (C preprocessor), dtc, fdtget (libfdt tools).
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")

BOARD=${1:-t8103-j313}
OUT=${2:-"$PROJECT/build/dt/$BOARD.dtb"}
DT_SOURCE=${DT_SOURCE:-asahi}

if [ "$DT_SOURCE" = "asahi" ]; then
    SRC_ROOT="$PROJECT/third_party/asahi-linux"
    DTS="$SRC_ROOT/arch/arm64/boot/dts/apple/$BOARD.dts"
    INCLUDES="-I $SRC_ROOT/arch/arm64/boot/dts/apple -I $SRC_ROOT/include -I $SRC_ROOT/arch/arm64/boot/dts -I $SRC_ROOT/scripts/dtc/include-prefixes"
elif [ "$DT_SOURCE" = "freebsd" ]; then
    SRC_ROOT="${DT_SRC_ROOT:-$PROJECT/build/freebsd/release-15.2/usr/src/sys/contrib/device-tree}"
    DTS="$SRC_ROOT/src/arm64/apple/$BOARD.dts"
    INCLUDES="-I $SRC_ROOT/src/arm64/apple -I $SRC_ROOT -I $SRC_ROOT/include -I $SRC_ROOT/src"
else
    echo "ERROR: DT_SOURCE must be 'asahi' or 'freebsd' (got '$DT_SOURCE')" >&2
    exit 1
fi

if [ ! -f "$DTS" ]; then
    echo "ERROR: $DTS not found; run scripts/fetch-upstream.sh (asahi) or" >&2
    echo "       extract FreeBSD src.txz (freebsd)." >&2
    exit 1
fi

for t in clang fdtget; do
    command -v "$t" >/dev/null 2>&1 || {
        echo "ERROR: required tool '$t' not found in PATH" >&2
        exit 1
    }
done

if [ -z "${DTC:-}" ]; then
    if [ -x "$PROJECT/build/uboot/scripts/dtc/dtc" ]; then
        DTC="$PROJECT/build/uboot/scripts/dtc/dtc"
    else
        DTC=dtc
    fi
fi
command -v "$DTC" >/dev/null 2>&1 || [ -x "$DTC" ] || {
    echo "ERROR: dtc not found ($DTC)" >&2
    exit 1
}

mkdir -p "$(dirname "$OUT")"
PP="${OUT}.pp"
TMP="${OUT}.tmp"

# Kernel DTS files rely on the C preprocessor for #include and macros but are
# not C: keep builtin macros out (-undef/-nostdinc) and define __DTS__.
# shellcheck disable=SC2086
clang -E -nostdinc -undef -D__DTS__ -x assembler-with-cpp $INCLUDES "$DTS" -o "$PP"

if ! "$DTC" -I dts -O dtb -o "$TMP" "$PP" 2>"$TMP.log"; then
    cat "$TMP.log" >&2
    rm -f "$TMP" "$TMP.log"
    exit 1
fi
rm -f "$TMP.log"
mv "$TMP" "$OUT"

# Sanity checks for properties the boot chain / FreeBSD simplefb rely on.
chosen_path=$(fdtget "$OUT" /chosen stdout-path 2>/dev/null || true)
fb_compat=$(fdtget "$OUT" /chosen/framebuffer compatible 2>/dev/null || true)
fb_status=$(fdtget "$OUT" /chosen/framebuffer status 2>/dev/null || echo '<unset>')

echo "DTB: $OUT"
echo "  source:          $DT_SOURCE ($DTS)"
echo "  compiler:        $DTC"
echo "  size:            $(wc -c < "$OUT" | tr -d ' ') bytes"
echo "  sha256:          $(shasum -a 256 "$OUT" | awk '{print $1}')"
echo "  /chosen stdout:  ${chosen_path:-<missing>}"
echo "  /chosen/framebuffer compatible: ${fb_compat:-<missing>}"
echo "  /chosen/framebuffer status:     $fb_status"

if [ -z "$chosen_path" ]; then
    echo "ERROR: /chosen/stdout-path missing (serial console would be lost)" >&2
    exit 1
fi
case "$fb_compat" in
    *simple-framebuffer*) ;;
    *)
        echo "ERROR: /chosen/framebuffer is not simple-framebuffer compatible" >&2
        exit 1
        ;;
esac
