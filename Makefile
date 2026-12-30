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
        export install vm-test vm-smoke clean clean-vm status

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
		--mem $(MEM) --cpus $(CPUS) --jobs $(JOBS) --phases install

vm-smoke:
	$(PYTHON) $(BOOT_PY) --disk $(BASE_DISK) --log $(LOG_DIR)/vm-boot-$(MAJOR)-smoke.log \
		--timeout 300 \
		--cmd 'uname -a' --cmd 'hw.model; hw.ncpu; hw.machine_arch'

vm-test:
	$(PYTHON) $(BOOT_PY) --disk $(DISK) --log $(LOG_DIR)/vm-test-$(MAJOR).log \
		--timeout 300 \
		--cmd 'uname -a' --cmd 'uname -v' --cmd 'sha256 /boot/kernel/kernel' \
		--cmd 'hw.model; hw.ncpu; hw.machine_arch' --cmd 'df -h / | tail -1'

status:
	@echo "Inputs:"
	@ls -lh build/vm/freebsd-$(MAJOR)-base.qcow2 build/vm/siliconbsd-build-$(MAJOR).qcow2 \
		build/freebsd/release-$(MAJOR)/src.txz 2>/dev/null || true
	@echo "Logs in $(LOG_DIR):"
	@ls -lh $(LOG_DIR) 2>/dev/null || true

clean-vm:
	rm -f build/vm/siliconbsd-build-$(MAJOR).qcow2 build/vm/test-boot.qcow2 \
		build/vm/freebsd-$(MAJOR)-base.qcow2

clean:
	rm -rf build/vm build/freebsd build/logs
