#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
#
# Build the tiny FreeBSD RAM-root image for SiliconBSD native bring-up.
# Runs *inside* a FreeBSD arm64 VM (needs cc, makefs, /rescue/rescue).
#
# Usage: sh build-rootfs.sh <init.c> <out-root.img>
set -eu

INIT_C=${1:?usage: build-rootfs.sh <init.c> <out-root.img>}
OUT=${2:?usage: build-rootfs.sh <init.c> <out-root.img>}
STAGE=/tmp/bringup-rootfs-stage
SIZE=${ROOTFS_SIZE:-32m}

rm -rf "$STAGE"
mkdir -p "$STAGE/sbin" "$STAGE/dev" "$STAGE/rescue" "$STAGE/etc" \
    "$STAGE/tmp" "$STAGE/var/run" "$STAGE/proc"

# Static PID 1 (no dynamic loader paths needed on the root image).
cc -static -O2 -Wall -Wextra -o "$STAGE/sbin/init" "$INIT_C"
chmod 0755 "$STAGE/sbin/init"

# FreeBSD rescue(8) is a statically linked multi-call binary.  Keep one copy
# and expose the applets we need as symlinks (argv[0] selects the applet).
cp /rescue/rescue "$STAGE/rescue/rescue"
chmod 0755 "$STAGE/rescue/rescue"
for cmd in sh mount umount dmesg kenv sysctl ls cat ps sleep poweroff \
    reboot halt ifconfig more date df hostname echo test vi tail head sed \
    camcontrol kldstat kldload mdconfig; do
	if [ -e "/rescue/$cmd" ]; then
		ln -s rescue "$STAGE/rescue/$cmd"
	fi
done

# Empty fstab/rc are harmless; keep the tree self-describing.
cat > "$STAGE/etc/motd" <<'EOF'
SiliconBSD bring-up RAM-root image (FreeBSD 15.2 arm64 userland, rescue shell).
EOF
cat > "$STAGE/etc/fstab" <<'EOF'
# RAM-root image: root is mounted from /dev/md0, /dev is devfs.
EOF

rm -f "$OUT"
makefs -t ffs -o version=2 -B little -s "$SIZE" "$OUT" "$STAGE"
ls -l "$OUT"
sha256 "$OUT"
