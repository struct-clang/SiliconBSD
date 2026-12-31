#!/bin/sh
# Fetch the upstream research checkouts at the revisions audited in
# docs/UPSTREAM.md.  These are read-only references for driver work; nothing
# from them is built as part of the FreeBSD base build.
#
# Everything lands in Project/third_party/ (git-ignored).
# Usage: ./scripts/fetch-upstream.sh
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")
TP="$PROJECT/third_party"
mkdir -p "$TP"

M1N1_REV=90426ccbd32c8b1b734a3f51fb1acb5187c971f1
UBOOT_REV=b33034a515a068381c4aa28831fb709e91300cd1
ASAHI_REV=8488d50bbc52ada419f972adb8625a20d0d096a5
DOCS_REV=91f1406b16b0cd0d2ff9c08d9f3cabc041b33e47

clone_pin() {
    name=$1 url=$2 rev=$3
    dir="$TP/$name"
    if [ -d "$dir/.git" ]; then
        echo "== $name: present at $(git -C "$dir" rev-parse HEAD)"
        return
    fi
    echo "== $name: cloning $url"
    git clone --filter=blob:none --no-checkout "$url" "$dir"
    git -C "$dir" checkout --detach "$rev"
}

clone_pin m1n1 https://github.com/AsahiLinux/m1n1.git "$M1N1_REV"
clone_pin u-boot https://github.com/AsahiLinux/u-boot.git "$UBOOT_REV"
clone_pin asahi-docs https://github.com/AsahiLinux/docs.git "$DOCS_REV"

# Large kernel tree: sparse checkout of the paths relevant to the audit.
if [ -d "$TP/asahi-linux/.git" ]; then
    echo "== asahi-linux: present at $(git -C "$TP/asahi-linux" rev-parse HEAD)"
else
    echo "== asahi-linux: sparse clone of $ASAHI_REV"
    git clone --filter=blob:none --sparse --branch asahi \
        https://github.com/AsahiLinux/linux.git "$TP/asahi-linux"
    git -C "$TP/asahi-linux" checkout --detach "$ASAHI_REV"
    git -C "$TP/asahi-linux" sparse-checkout set \
        drivers/nvme drivers/pci/controller drivers/thunderbolt drivers/usb \
        drivers/phy/apple drivers/iommu drivers/irqchip drivers/mfd \
        drivers/spmi drivers/pinctrl drivers/watchdog drivers/clk drivers/reset \
        drivers/rtc drivers/hwmon drivers/nvmem drivers/spi drivers/hid \
        drivers/gpu/drm/apple drivers/gpu/drm/asahi drivers/soc/apple \
        drivers/cpufreq drivers/pmdomain/apple drivers/mailbox \
        arch/arm64/boot/dts/apple include include/dt-bindings
fi

echo
echo "Pinned upstream checkouts (see docs/UPSTREAM.md):"
for d in m1n1 u-boot asahi-linux asahi-docs; do
    printf '  %-14s %s\n' "$d" "$(git -C "$TP/$d" rev-parse HEAD)"
done
