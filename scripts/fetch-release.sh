#!/bin/sh
# Fetch and verify the pinned FreeBSD release inputs for SiliconBSD:
#   - official arm64 VM image (qcow2.xz) -> decompressed base qcow2
#   - official source tarball (src.txz)  -> extracted to usr/src (host mirror
#     for the in-VM build; the VM fetches src.txz over the host HTTP server)
#   - build disk = copy of base image resized to 40 GiB
#
# Everything lands under Project/build/ (git-ignored).
# Re-running is safe: verified files are not downloaded again.
#
# Usage: ./scripts/fetch-release.sh
# Env:   FREESD_VERSION (default 15.2-RELEASE)
#        MIRROR (default https://download.freebsd.org)
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")
VERSION=${FREESD_VERSION:-15.2-RELEASE}
MAJOR=${VERSION%-RELEASE}
MIRROR=${MIRROR:-https://download.freebsd.org}
VM_DIR="$PROJECT/build/vm"
REL_DIR="$PROJECT/build/freebsd/release-$MAJOR"
VM_FILE="FreeBSD-${VERSION}-arm64-aarch64-ufs.qcow2.xz"
SRC_SHA256=${SRC_SHA256:-721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d}
BUILD_DISK="$VM_DIR/siliconbsd-build-${MAJOR}.qcow2"

if command -v sha256sum >/dev/null 2>&1; then
    sha256_of() { sha256sum "$1" | awk '{print $1}'; }
    sha256_check() { sha256sum -c "$1"; }
else
    sha256_of() { shasum -a 256 "$1" | awk '{print $1}'; }
    sha256_check() { shasum -a 256 -c "$1"; }
fi

mkdir -p "$VM_DIR" "$REL_DIR"

# ---------------------------------------------------------------------------
echo "== [1/5] FreeBSD $VERSION source (src.txz) =="
SRC_BASE="$MIRROR/releases/arm64/$VERSION"
if [ ! -f "$REL_DIR/MANIFEST" ]; then
    curl -fL --retry 3 -o "$REL_DIR/MANIFEST" "$SRC_BASE/MANIFEST"
fi
if [ ! -f "$REL_DIR/CHECKSUM.SHA256" ]; then
    curl -fL --retry 3 -o "$REL_DIR/CHECKSUM.SHA256" "$SRC_BASE/CHECKSUM.SHA256"
fi
if [ ! -f "$REL_DIR/src.txz" ]; then
    curl -fL --retry 3 -C - -o "$REL_DIR/src.txz" "$SRC_BASE/src.txz"
fi
# src.txz is listed in MANIFEST (not in CHECKSUM.SHA256 on 15.2-RELEASE).
want=$(awk -F'\t' '$4 == "src" {print $2}' "$REL_DIR/MANIFEST")
got=$(sha256_of "$REL_DIR/src.txz")
if [ "$want" != "$got" ]; then
    echo "ERROR: src.txz sha256 mismatch: want $want got $got" >&2
    exit 1
fi
echo "  src.txz sha256 OK: $got"
if [ ! -f "$REL_DIR/usr/src/Makefile.inc1" ]; then
    echo "  extracting src.txz to $REL_DIR ..."
    tar -xf "$REL_DIR/src.txz" -C "$REL_DIR"
fi
echo "  source tree: $REL_DIR/usr/src"

# ---------------------------------------------------------------------------
echo "== [2/5] FreeBSD $VERSION arm64 VM image =="
VM_BASE="$MIRROR/releases/VM-IMAGES/$VERSION/aarch64/Latest"
if [ ! -f "$VM_DIR/CHECKSUM.SHA256" ]; then
    curl -fL --retry 3 -o "$VM_DIR/CHECKSUM.SHA256" "$VM_BASE/CHECKSUM.SHA256"
fi
if [ ! -f "$VM_DIR/$VM_FILE" ]; then
    curl -fL --retry 3 -C - -o "$VM_DIR/$VM_FILE" "$VM_BASE/$VM_FILE"
fi
# CHECKSUM.SHA256 lists many VM image variants; verify only the one we use.
( cd "$VM_DIR" && grep "($VM_FILE)" CHECKSUM.SHA256 | sha256_check - >/dev/null ) || {
    echo "ERROR: VM image checksum verification failed" >&2
    exit 1
}
echo "  VM image checksum OK: $(grep "($VM_FILE)" "$VM_DIR/CHECKSUM.SHA256")"

# ---------------------------------------------------------------------------
echo "== [3/5] Decompress base VM image =="
BASE_QCOW2="$VM_DIR/freebsd-${MAJOR}-base.qcow2"
if [ ! -f "$BASE_QCOW2" ]; then
    xz -dc "$VM_DIR/$VM_FILE" > "$BASE_QCOW2.tmp"
    mv "$BASE_QCOW2.tmp" "$BASE_QCOW2"
fi
echo "  $BASE_QCOW2 ($(ls -lh "$BASE_QCOW2" | awk '{print $5}'))"

# ---------------------------------------------------------------------------
echo "== [4/5] Create 40 GiB build disk =="
if [ ! -f "$BUILD_DISK" ]; then
    cp "$BASE_QCOW2" "$BUILD_DISK"
    qemu-img resize "$BUILD_DISK" 40G
    echo "  created $BUILD_DISK (qemu-img resize 40G)"
else
    echo "  keeping existing $BUILD_DISK"
    qemu-img info "$BUILD_DISK" | grep -E 'virtual size|disk size' | sed 's/^/  /'
fi

# ---------------------------------------------------------------------------
echo "== [5/5] Done =="
cat <<EOF
Inputs ready:
  VM image base : $BASE_QCOW2
  Build disk    : $BUILD_DISK   (boot with scripts/freebsd_vm_build.py)
  Source mirror : $REL_DIR/usr/src
Next steps:
  make build      # source,kernel,world,export inside the VM
  make install    # installworld/installkernel + reboot into built kernel
EOF
