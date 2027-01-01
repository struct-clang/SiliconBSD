# SiliconBSD top-level orchestration (host side, macOS + QEMU/HVF).
#
# Run targets from the Project/ directory:  make <target>
# All large artifacts and VM disks live under build/ (git-ignored).

FREESD_VERSION ?= 15.2-RELEASE
MAJOR          ?= 15.2
PYTHON         ?= python3
DISK           ?= build/vm/siliconbsd-build-$(MAJOR).qcow2
BASE_DISK      ?= build/vm/freebsd-$(MAJOR)-base.qcow2
LOG_DIR        ?= tests/logs
MEM            ?= 4096
CPUS           ?= 4
JOBS           ?= 4

BUILD_PY  := scripts/freebsd_vm_build.py
BOOT_PY   := scripts/vm_serial.py

.PHONY: help deps fetch upstream build build-source build-kernel build-world \
        export install vm-test vm-smoke vm-fdt vm-fdt-console clean clean-vm status \
        m1n1 dtb check-dtb simulate-dtb dtbs uboot-vm boot-bin native-image vm-bringup \
        vm-simplefb check-boot clean-image vm-clean-test vm-drivers check-dart \
        check-smc check-ans vm-ans-unit

help:
	@echo "SiliconBSD — host build/test targets"
	@echo ""
	@echo "  make deps        check host prerequisites (scripts/bootstrap.sh)"
	@echo "  make fetch       fetch+verify FreeBSD $(FREESD_VERSION) src.txz + VM image"
	@echo "  make upstream    clone pinned Asahi/m1n1/U-Boot research trees"
	@echo "  make build       source -> buildkernel -> buildworld -> export (in VM)"
	@echo "  make install     installworld/installkernel in VM + reboot into built kernel"
	@echo "  make export      upload build logs/facts from VM to $(LOG_DIR)/"
	@echo "  make vm-smoke    boot pristine base image under QEMU/HVF (snapshot, no writes)"
	@echo "  make vm-test     boot base image, print uname and basic facts"
	@echo "  make vm-fdt      boot QEMU virt with -dtb and acpi=off; verify FDT attach"
	@echo "  make vm-fdt-console  verify hw.fdt.console override with rewritten stdout-path"
	@echo "  make m1n1        build m1n1 on the host (LLVM + local rustup)"
	@echo "  make dtb         compile Apple board DTB (t8103-j313, MacBook Air M1)"
	@echo "  make check-dtb   validate t8103-j313.dtb against FreeBSD boot requirements"
	@echo "  make check-dart  audit DART nodes in t8103-j313.dtb against driver assumptions"
	@echo "  make check-smc   audit SMC node, SRAM and mailbox in t8103-j313.dtb"
	@echo "  make check-ans   audit ANS2 NVMe node, SART, mailbox and PMGR refs in t8103-j313.dtb"
	@echo "  make simulate-dtb  simulate m1n1 + U-Boot DT fixups on t8103-j313 (host only)"
	@echo "  make dtbs        compile all Asahi Apple DTBs into build/dt/apple/"
	@echo "  make uboot-vm    build Asahi U-Boot in a fresh FreeBSD VM"
	@echo "  make boot-bin    assemble m1n1 + Apple DTBs + gzip(U-Boot) boot.bin"
	@echo "  make native-image  build RAM-root + ESP images (host-side, not installed)"
	@echo "  make vm-bringup  boot RAM-root ESP under QEMU virt FDT only (acpi=off)"
	@echo "  make vm-simplefb verify vt(4)/simplefb with synthetic /chosen framebuffer DTB"
	@echo "  make check-boot  static host check of boot.bin and both ESP images"
	@echo "  make clean-image   build clean VM baseline qcow2 + raw from build disk"
	@echo "  make vm-clean-test boot clean qcow2 and raw images (snapshot/read-only)"
	@echo "  make vm-drivers  build + kldload/kldunload drivers/soc+drivers/storage modules in snapshot VM"
	@echo "  make vm-ans-unit  build+run ANS2 descriptor/NVMe helper unit test with fake registers in VM"
	@echo "  make status      show build inputs and captured log files"
	@echo "  make clean-vm    remove VM disks (keeps downloaded archives)"

deps:
	sh scripts/bootstrap.sh

fetch:
	sh scripts/fetch-release.sh

upstream:
	sh scripts/fetch-upstream.sh

build-source:
	$(PYTHON) $(BUILD_PY) --disk $(DISK) --log-dir $(LOG_DIR) --phases source

build-kernel:
	$(PYTHON) $(BUILD_PY) --disk $(DISK) --log-dir $(LOG_DIR) --phases kernel

build-world:
	$(PYTHON) $(BUILD_PY) --disk $(DISK) --log-dir $(LOG_DIR) --phases world

build: 
	$(PYTHON) $(BUILD_PY) --disk $(DISK) --log-dir $(LOG_DIR) \
		--mem $(MEM) --cpus $(CPUS) --jobs $(JOBS) \
		--phases source,kernel,world,export

export:
	$(PYTHON) $(BUILD_PY) --disk $(DISK) --log-dir $(LOG_DIR) --phases export

install:
	$(PYTHON) $(BUILD_PY) --disk $(DISK) --log-dir $(LOG_DIR) \
		--mem $(MEM) --cpus $(CPUS) --jobs $(JOBS) --phases install --allow-pkgbase

vm-smoke:
	$(PYTHON) $(BOOT_PY) --disk $(BASE_DISK) --log $(LOG_DIR)/vm-boot-$(MAJOR)-smoke.log \
		--timeout 300 \
		--cmd 'uname -a' --cmd 'sysctl -n hw.model; sysctl -n hw.ncpu; uname -m'

vm-test:
	$(PYTHON) $(BOOT_PY) --disk $(DISK) --log $(LOG_DIR)/vm-test-$(MAJOR).log \
		--timeout 300 \
		--cmd 'uname -a' --cmd 'uname -v' --cmd 'sha256 /boot/kernel/kernel' \
		--cmd 'sysctl -n hw.model; sysctl -n hw.ncpu; uname -m' --cmd 'df -h / | tail -1'

m1n1:
	sh scripts/build-m1n1.sh

dtb:
	sh scripts/build-dtb.sh t8103-j313 build/dt/t8103-j313.dtb

check-dtb: dtb
	sh scripts/check-apple-dtb.sh --stage preboot build/dt/t8103-j313.dtb

check-dart: dtb
	$(PYTHON) scripts/audit_dart_dtb.py --dtb build/dt/t8103-j313.dtb

check-smc: dtb
	$(PYTHON) scripts/audit_smc_dtb.py --dtb build/dt/t8103-j313.dtb

check-ans: dtb
	$(PYTHON) scripts/audit_ans_dtb.py --dtb build/dt/t8103-j313.dtb

simulate-dtb: dtb
	$(PYTHON) scripts/simulate_apple_dtb.py \
		--log $(LOG_DIR)/apple-dtb-sim-$(shell date -u +%Y-%m-%d).log

dtbs:
	sh scripts/build-dtb-all.sh

uboot-vm:
	$(PYTHON) scripts/uboot_vm_build.py --mem $(MEM) --cpus $(CPUS) --jobs $(JOBS)

boot-bin:
	sh scripts/build-boot-bin.sh

vm-fdt:
	$(PYTHON) scripts/vm_fdt_test.py --mem 2048 --cpus 2

vm-fdt-console:
	$(PYTHON) scripts/vm_fdt_console_test.py --mem 2048 --cpus 2

native-image:
	$(PYTHON) scripts/build_native_image.py

vm-bringup:
	$(PYTHON) scripts/vm_bringup_test.py --mem 2048 --cpus 2

vm-simplefb:
	$(PYTHON) scripts/vm_simplefb_test.py --mem 2048 --cpus 2

check-boot:
	$(PYTHON) scripts/validate-boot-artifacts.py

clean-image:
	$(PYTHON) scripts/build_vm_image.py --mem $(MEM) --cpus $(CPUS)

vm-clean-test:
	$(PYTHON) scripts/vm_clean_test.py --kind qcow2 --mem $(MEM) --cpus $(CPUS)
	$(PYTHON) scripts/vm_clean_test.py --kind raw --mem $(MEM) --cpus $(CPUS)

vm-drivers:
	$(PYTHON) scripts/build_drivers_vm.py --mem 2048 --cpus 2 \
		--log $(LOG_DIR)/drivers-vm-build-$(shell date -u +%Y-%m-%d).log

vm-ans-unit:
	$(PYTHON) scripts/ans_desc_test_vm.py --mem 2048 --cpus 2 \
		--log $(LOG_DIR)/ans-desc-unit-$(shell date -u +%Y-%m-%d).log

status:
	@echo "Inputs:"
	@ls -lh build/vm/freebsd-$(MAJOR)-base.qcow2 build/vm/siliconbsd-build-$(MAJOR).qcow2 \
		build/vm/siliconbsd-15.2-clean.qcow2 build/vm/siliconbsd-15.2-clean.raw \
		build/freebsd/release-$(MAJOR)/src.txz 2>/dev/null || true
	@echo "Logs in $(LOG_DIR):"
	@ls -lh $(LOG_DIR) 2>/dev/null || true

clean-vm:
	rm -f build/vm/siliconbsd-build-$(MAJOR).qcow2 build/vm/test-boot.qcow2 \
		build/vm/freebsd-$(MAJOR)-base.qcow2

clean:
	rm -rf build/vm build/freebsd build/logs
