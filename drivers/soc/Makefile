# SiliconBSD out-of-tree Apple SoC kernel modules.
#
# Build inside a FreeBSD arm64 VM against the FreeBSD source tree:
#   make SYSDIR=/usr/src/sys \
#        KERNBUILDDIR=/usr/obj/usr/src/arm64.aarch64/sys/GENERIC all
#
# See scripts/build_drivers_vm.py for the automated VM build/load test.
SUBDIR=	apple_pmgr apple_sart apple_mailbox apple_rtkit apple_dart apple_smc apple_smc_hwmon

.include <bsd.subdir.mk>
