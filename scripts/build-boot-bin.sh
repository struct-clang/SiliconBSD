#!/bin/sh
# SiliconBSD — assemble the m1n1 stage-2 boot payload (boot.bin).
#
# Layout (m1n1 scans concatenated payloads after its own binary):
#   m1n1.bin + sorted Apple *.dtb files + gzip(u-boot-nodtb.bin)
#
# This script only writes a host-side artifact under build/boot-assets/.
# It NEVER writes to an EFI System Partition, disk, NVRAM or boot setting.
# Installing boot.bin on physical hardware requires explicit user approval
# and a verified backup/recovery plan (see docs/INSTALLATION.md).
#
# Environment overrides:
#   M1N1_BIN     default build/boot-assets/m1n1.bin (or third_party build)
#   UBOOT_NODTB  default build/uboot-out/u-boot-nodtb.bin
#   DTB_DIR      default build/dt/apple (compiled Asahi Apple DTBs)
#   OUT          default build/boot-assets/boot.bin
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")

if [ -f "$PROJECT/build/boot-assets/m1n1.bin" ]; then
    DEFAULT_M1N1="$PROJECT/build/boot-assets/m1n1.bin"
else
    DEFAULT_M1N1="$PROJECT/third_party/m1n1/build/m1n1.bin"
fi
M1N1_BIN=${M1N1_BIN:-"$DEFAULT_M1N1"}
UBOOT_NODTB=${UBOOT_NODTB:-"$PROJECT/build/uboot-out/u-boot-nodtb.bin"}
DTB_DIR=${DTB_DIR:-"$PROJECT/build/dt/apple"}
OUT=${OUT:-"$PROJECT/build/boot-assets/boot.bin"}

for f in "$M1N1_BIN" "$UBOOT_NODTB"; do
    if [ ! -f "$f" ]; then
        echo "ERROR: missing input: $f" >&2
        if [ "$f" = "$UBOOT_NODTB" ]; then
            echo "       build U-Boot first with scripts/uboot_vm_build.py" >&2
        fi
        exit 1
    fi
done
if [ ! -d "$DTB_DIR" ]; then
    echo "ERROR: missing DTB directory: $DTB_DIR" >&2
    echo "       run scripts/build-dtb.sh for the board(s) first." >&2
    exit 1
fi

# Collect sorted Apple Silicon Mac DTBs (t6*, t81*); fall back to all *.dtb
# if the directory uses a different naming scheme.  Require the MacBook Air M1
# DTB.
DTBS=""
for dtb in "$DTB_DIR"/t6*.dtb "$DTB_DIR"/t81*.dtb; do
    [ -f "$dtb" ] || continue
    DTBS="$DTBS $dtb"
done
if [ -z "$DTBS" ]; then
    for dtb in "$DTB_DIR"/*.dtb; do
        [ -f "$dtb" ] || continue
        DTBS="$DTBS $dtb"
    done
fi
if [ -z "$DTBS" ]; then
    echo "ERROR: no .dtb files in $DTB_DIR" >&2
    exit 1
fi
if [ "$DTB_DIR" = "$PROJECT/build/dt/apple" ] && [ ! -f "$DTB_DIR/t8103-j313.dtb" ]; then
    echo "ERROR: $DTB_DIR/t8103-j313.dtb (MacBook Air M1) is missing" >&2
    exit 1
fi

mkdir -p "$(dirname "$OUT")"
TMP="$OUT.tmp"
UBOOT_GZ="$OUT.uboot.gz"
rm -f "$TMP" "$UBOOT_GZ"

# -n: do not embed timestamp/name in the gzip header (reproducible payload).
gzip -cn "$UBOOT_NODTB" > "$UBOOT_GZ"

# shellcheck disable=SC2086
cat "$M1N1_BIN" $DTBS "$UBOOT_GZ" > "$TMP"
mv "$TMP" "$OUT"
rm -f "$UBOOT_GZ"

# Validate the payload stream (m1n1 scanner emulation + gzip round-trip).
python3 - "$OUT" "$M1N1_BIN" "$UBOOT_NODTB" $DTBS <<'PYEOF'
import gzip
import hashlib
import os
import struct
import sys

out, m1n1, uboot = sys.argv[1], sys.argv[2], sys.argv[3]
expected_dtbs = sys.argv[4:]
data = open(out, "rb").read()
m1n1_len = os.path.getsize(m1n1)
if data[:m1n1_len] != open(m1n1, "rb").read():
    sys.exit("validation failed: m1n1 prefix mismatch")
off = m1n1_len
seen = []
while off < len(data) and data[off:off + 4] == b"\xd0\x0d\xfe\xed":
    size = struct.unpack(">I", data[off + 4:off + 8])[0]
    if size < 40 or off + size > len(data):
        sys.exit(f"validation failed: bad FDT size {size} at offset {off}")
    raw = data[off:off + size]
    seen.append((hashlib.sha256(raw).hexdigest(), size))
    off += size
if len(seen) != len(expected_dtbs):
    sys.exit(f"validation failed: found {len(seen)} DTBs, expected {len(expected_dtbs)}")
for (h, size), path in zip(seen, expected_dtbs):
    src = open(path, "rb").read()
    if len(src) != size or hashlib.sha256(src).hexdigest() != h:
        sys.exit(f"validation failed: DTB mismatch for {path}")
if data[off:off + 2] != b"\x1f\x8b":
    sys.exit(f"validation failed: gzip U-Boot payload missing at offset {off}")
try:
    payload = gzip.decompress(data[off:])
except Exception as exc:  # noqa: BLE001
    sys.exit(f"validation failed: gzip payload corrupt: {exc}")
uboot_data = open(uboot, "rb").read()
if payload != uboot_data:
    sys.exit("validation failed: gzip payload does not match u-boot-nodtb.bin")

# m1n1 treats U-Boot as a Linux/ARM64 Image and asserts
# size <= kernel->image_size in payload.c:load_kernel().  A U-Boot linked
# with FreeBSD ld.lld had image_size=0x80000 while the file was 0xa9b60
# bytes (LLD mis-linked the ".bss ADDR(.rela.dyn) (OVERLAY)" script); such
# an image would trip m1n1's assert before U-Boot runs.
if len(uboot_data) < 0x40 or uboot_data[0x38:0x3c] != b"ARMd":
    sys.exit("validation failed: U-Boot missing ARM64 Image header magic")
image_size = struct.unpack_from("<Q", uboot_data, 0x10)[0]
if image_size < len(uboot_data):
    sys.exit(
        f"validation failed: U-Boot ARM64 Image image_size=0x{image_size:x} "
        f"< file size=0x{len(uboot_data):x}; m1n1 load_kernel() would assert "
        "(link U-Boot with GNU ld, not ld.lld)"
    )

print(f"validated: {len(seen)} DTBs + gzip({os.path.getsize(uboot)} -> {len(data) - off} bytes) + m1n1({m1n1_len} bytes)")
print(f"validated: U-Boot ARM64 Image header image_size=0x{image_size:x} >= file size=0x{len(uboot_data):x}")
PYEOF

{
    echo "SiliconBSD boot.bin manifest"
    echo "generated_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "output: $OUT"
    echo "output_size: $(wc -c < "$OUT" | tr -d ' ')"
    echo "output_sha256: $(shasum -a 256 "$OUT" | awk '{print $1}')"
    echo "m1n1: $M1N1_BIN"
    echo "m1n1_sha256: $(shasum -a 256 "$M1N1_BIN" | awk '{print $1}')"
    echo "uboot_nodtb: $UBOOT_NODTB"
    echo "uboot_nodtb_sha256: $(shasum -a 256 "$UBOOT_NODTB" | awk '{print $1}')"
    echo "dtbs:"
    for dtb in $DTBS; do
        printf '  %s  %s  %s\n' "$(wc -c < "$dtb" | tr -d ' ')" "$(shasum -a 256 "$dtb" | awk '{print $1}')" "$(basename "$dtb")"
    done
} > "$OUT.manifest.txt"

echo "boot.bin: $OUT"
echo "  size:   $(wc -c < "$OUT" | tr -d ' ') bytes"
echo "  sha256: $(shasum -a 256 "$OUT" | awk '{print $1}')"
echo "  manifest: $OUT.manifest.txt"
echo "NOTE: host artifact only; not installed to any ESP/disk."
