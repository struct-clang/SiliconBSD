# SiliconBSD — Architecture

Status: living document, last reviewed 2026-12-31.
This describes the intended architecture and the reasons for the key design
decisions. Only the parts marked **implemented** exist today; everything else
is planned.

---

## 1. What SiliconBSD is

SiliconBSD is an independent FreeBSD-based distribution for Apple Silicon:

* The **unmodified upstream FreeBSD kernel** (arm64) with Apple Silicon
  hardware support integrated (first upstream, then via `freebsd/patches`
  where integration is still in progress).
* The **standard FreeBSD userland** (`freebsd-src` world), `pkg`/`pkgbase`
  package management, `rc.d`, `bsdinstall`, `zfs`, `ssh`, etc.
* **No Linux kernel, no Linux userspace, no custom init system, no macOS
  imitation.** Asahi Linux is used as a *hardware reference and source of
  reusable hardware logic*, not as a runtime dependency.
* Two editions sharing one kernel, one driver set, one boot chain and one
  update mechanism:

  * **SiliconBSD Base** (current scope): minimal, TTY-only, text installer,
    SSH, ZFS where available. No X11/Wayland/desktop packages.
  * **SiliconBSD Desktop** (future): adds KDE Plasma, SDDM, Wayland,
    XWayland, Mesa/AGX. Differs from Base only in its **package manifest and
    installation profile**; no separate kernel or driver tree.

---

## 2. Repository layout

```
Project/
├── README.md                 entry point, current status
├── Makefile                  top-level orchestration (host targets)
├── docs/                     research, audits, build/test/install docs
├── platform/
│   ├── apple-silicon/        SoC-family definitions, hardware notes
│   ├── m1/                   MacBook Air M1 (j313 / T8103) specifics
│   ├── device-tree/          DT fragments/overlays and DT helper scripts
│   └── firmware/             firmware provenance/manifest handling (no blobs)
├── boot/
│   ├── m1n1/                 configs + build glue for m1n1 payload
│   ├── u-boot/               Asahi U-Boot build glue + EFI boot assets
│   └── freebsd/              loader.efi config, loader.conf, boot scripts
├── kernel/
│   ├── common/               shared SiliconBSD kernel sources/headers
│   ├── compatibility/        LinuxKPI / abstraction glue (only what is needed)
│   └── configurations/       SILICONBSD kernel configs (Base, debug, ...)
├── drivers/                  SiliconBSD-native driver sources by class
│   ├── storage/  thunderbolt/  usb/  display/  input/  gpu/  power/
├── freebsd/
│   ├── patches/              per-branch patch queues against freebsd-src
│   └── version-specific/     14.x / 15.x / main adapters
├── build/                    (gitignored) source trees, VM disks, obj, logs
├── installer/                text installer profiles and scripts
├── tests/                    test runner + logs/results
├── scripts/                  build/VM automation (host Python + sh)
├── tools/                    small host utilities
└── third_party/              (gitignored) upstream checkouts; revisions in docs/UPSTREAM.md
```

Rules:

* Hardware-specific logic lives in `drivers/` or `platform/` and must not
  depend on a specific FreeBSD major version. Version-specific glue lives in
  `freebsd/`.
* Nothing under `Project/` may assume the machine is a MacBook Air M1 beyond
  `platform/m1/`; SoC-common code goes to `platform/apple-silicon/`.
* Upstream FreeBSD code is never forked wholesale; changes are carried as
  small, documented patch files in `freebsd/patches/<branch>/` targeting
  upstream first.

---

## 3. Boot architecture

```
 iBoot (Apple, untouched)
   │ loads m1n1 from the OS boot container (same mechanism Asahi uses)
   ▼
 m1n1  (GPL-2.0-or-later)  – hardware init: AIC, SMP spin-table, watchdog off,
   │                          optional DCP/framebuffer, DT construction/patching
   │ payload (concatenated or chainloaded)
   ▼
 U-Boot (AsahiLinux/u-boot, UEFI) – EFI services, ESP access,
   │                                 FDT handoff, BOOTAA64.EFI
   ▼
 FreeBSD loader.efi  (/EFI/BOOT/BOOTAA64.EFI on ESP)
   │ loads kernel + modules from the FreeBSD boot partition; passes MODINFOMD_DTBP
   ▼
 FreeBSD arm64 kernel  (FDT attach, Apple drivers)
   │
   ▼
 /sbin/init  → standard FreeBSD rc.d  → TTY (serial UART and/or simplefb vt)
```

Decisions:

* **D-BOOT-1: m1n1 + Asahi U-Boot, not a custom bootloader.**
  m1n1 is the only mature way to initialise M1 hardware and is what Asahi
  uses; U-Boot supplies UEFI, which `loader.efi` already supports. We do not
  write a new bootloader.
* **D-BOOT-2: no Linux intermediate at runtime.** m1n1 and U-Boot are
  boot-time firmware/bootloader components only; no Linux kernel or Linux
  userland runs.
* **D-BOOT-3: FreeBSD loader.efi is the last stage.** The DTB passed to the
  kernel is the U-Boot/EFI-provided one; `loader.conf` may use the `fdt`
  commands if DT fixups are needed before handoff.
* **D-BOOT-4: boot assets are reproducible.** `scripts/` builds m1n1, U-Boot
  and the DTBs from pinned revisions (see `docs/UPSTREAM.md`), assembles
  `boot.bin` (`m1n1.bin + dtbs + u-boot-nodtb.bin.gz`) and the ESP tree.
  Nothing is installed to the physical Mac's boot container without explicit
  user approval.

Open item: exact DT source for FreeBSD. Asahi's Linux DTBs describe the
hardware; FreeBSD's FDT bus ignores unknown nodes. Where U-Boot hands over its
own DT (with EFI/chosen fixups), verify `cpu-release-addr`, `/chosen/stdout-path`,
`/chosen/simple-framebuffer` and reserved-memory entries.

### 3.1 Measured FreeBSD loader/kernel FDT handoff (QEMU `virt`, 2026-12-31)

Validated in `make vm-fdt` (`scripts/vm_fdt_test.py`,
`tests/logs/vm-fdt-15.2.log`) using a QEMU-generated `virt` DTB and
`acpi=off` — this proves the FreeBSD plumbing, not Apple hardware or an
Apple DT:

1. EDK2 exposes the DTB through the EFI configuration table (`FDT_TABLE_GUID`,
   `stand/efi/fdt/efi_fdt.c`). With `-dtb` but ACPI left on, the QEMU EDK2
   build did not expose it to the loader (FreeBSD booted via ACPI); with
   `-M virt,acpi=off` the table is present.
2. `loader.efi` prints `Using DTB provided by EFI at 0x47def000.` and
   `fdt_setup_fdtp()` selects it; `stand/common/metadata.c` copies the FDT
   into kernel metadata as `MODINFOMD_DTBP` and passes the pointer.
3. The arm64 kernel's `try_load_dtb()` installs it as the OFW FDT. Device
   attach then runs through `ofwbus0` → `simplebus0` (plus direct OFW
   children): `psci0`, `cpulist0`, GICv3, `generic_timer0`, PL011 `uart0`
   and `pcib0`/`pci0: <OFW PCI bus>`, with `acpi_count=0`. If both ACPI and
   FDT are available, `bus_probe()` prefers ACPI unless `kern.cfg.order`
   (kernel env / loader tunable) orders `fdt` first.
4. The QEMU DTB must match the VM topology (`-smp`, `-m`, accelerator);
   a mismatched DTB makes EDK2's `FdtPciHostBridgeLib` assert before boot.

On Apple hardware the same loader/kernel path is expected once U-Boot
publishes the DT via EFI; the remaining unknowns are the Apple DT fixups and
whether U-Boot/EDK2 handoff exposes the FDT without disabling ACPI (or whether
`kern.cfg.order="fdt"` is needed). Those require hardware validation with
explicit user approval.

### 3.2 Apple boot-chain handoff details from source (not yet booted)

Source review of the pinned m1n1 (`90426cc`) and Asahi U-Boot (`b33034a`)
trees establishes the following; none of it has been observed on Apple
hardware yet.

* **m1n1 EL and payload jump.** m1n1 enters at EL2 (or drops EL3→EL1) and
  calls `next_stage.entry(...)` directly at its own EL (`src/main.c`); it
  does not drop to EL1 for U-Boot. U-Boot's
  `arch/arm/mach-apple/board.c:board_fdt_blob_setup()` takes its control DT
  from `fw_dtb_pointer` (the DT prepared/passed by m1n1), and
  `ft_board_setup()` early-returns only when `current_el() == 1`. On a
  normal MacBook Air M1 standalone boot (`iBoot -> m1n1 -> U-Boot`), U-Boot
  therefore most likely runs at EL2 and executes its DT fixups; the exact EL
  must be confirmed from a hardware log.
* **U-Boot `/chosen/stdout-path` rewrite.** `ft_board_setup()` rewrites
  `/chosen/stdout-path` to `/chosen/framebuffer` when all of these hold: not
  at EL1 (not under the m1n1 hypervisor), a keyboard device exists, the
  `stdout` env contains `vidconsole` (Apple's `mac.env` default is
  `vidconsole,serial`), and `/chosen/framebuffer` is enabled. FreeBSD's
  `uart_bus_fdt.c:uart_cpu_fdt_probe()` would then follow a non-serial
  `stdout-path` and not select a UART console. **Mitigation:** set
  `hw.fdt.console="/soc/serial@235200000"` in `/boot/loader.conf`; the loader
  exports it as `kenv` (`stand/common/modinfo.c:md_copyenv()`) and
  `uart_cpu_fdt_probe()` checks that variable first. Measured on QEMU `virt`
  with a rewritten `stdout-path` in `make vm-fdt-console`
  (`tests/logs/vm-fdt-console-15.2.log`): the override restores the PL011
  console, while without it the loader hands off the DT but the kernel emits
  no serial banner (`vm-fdt-console-negative-15.2.log`). This is console
  selection logic only, not an Apple DT/hardware check.
* **U-Boot EFI FDT exposure.** In `lib/efi_loader/efi_helper.c:efi_install_fdt()`,
  `CONFIG_GENERATE_ACPI_TABLE` selects the ACPI path (DT ignored except for
  memory reservation). In the built `apple_m1_defconfig`,
  `build/uboot/u-boot.cfg` has `CONFIG_SUPPORT_ACPI 1` but **no**
  `CONFIG_ACPI` and **no** `CONFIG_GENERATE_ACPI_TABLE`, so U-Boot should
  copy the FDT, call `image_setup_libfdt()`, carve out DT reservations and
  install `efi_guid_fdt` in the EFI configuration table. FreeBSD's loader
  reads that table (T12). This still needs confirmation on Apple hardware.
* **m1n1 framebuffer and reservations.** With m1n1's display/framebuffer
  support enabled, `kboot.c:dt_set_fb()` fills the existing
  `/chosen/framebuffer` node (Asahi DTB `apple,simple-framebuffer`,
  `simple-framebuffer`) with `reg`, `width`, `height`, `stride` and `format`
  (`x8r8g8b8`, `x2r10g10b10` or `r5g6b5`), and deletes `status`. It also
  creates `/reserved-memory/framebuffer@<base>` (compatible `framebuffer`,
  `no-map`); the ISP heap is filled only if ISP is initialized. FreeBSD
  `simplefb` requires an enabled direct `/chosen` child with those
  properties, and `fdt_common.c` only excludes `/reserved-memory` children
  that have both `no-map` and `reg`. FreeBSD's `vt_simplefb` attach with a
  synthetic equivalent of this node was validated in QEMU `virt`
  (`make vm-simplefb`, T16: `VT(simplefb): resolution 1280x800`,
  `/dev/ttyv0`, no ACPI; `tests/logs/vm-simplefb-15.2.log`). The real
  Apple display framebuffer from m1n1 still requires hardware validation.
* **U-Boot image format for m1n1.** `apple_m1_defconfig` enables
  `CONFIG_LINUX_KERNEL_IMAGE_HEADER`, so m1n1's scanner identifies the
  decompressed U-Boot as a kernel by the `ARMd` magic at offset 0x38 and
  `load_kernel()` asserts `size <= image_size`. U-Boot must be linked with
  GNU ld rather than FreeBSD `ld.lld`: `ld.lld` mis-linked the
  `.bss ADDR(.rela.dyn) (OVERLAY)` script (`.bss` at address 0) and emitted
  `image_size=0x80000` for a 695,136-byte image; GNU ld 2.44 places `.bss` at
  the `.rela.dyn` overlay address and emits `image_size=0x11c110` for a
  698,072-byte image. `scripts/build-boot-bin.sh` and
  `scripts/validate-boot-artifacts.py` check this host-side (T17), but the
  image has not been handed from m1n1 to U-Boot yet.
* **First physical boot limits.** FreeBSD 15.2 has no functional Apple ANS2
  storage driver (the out-of-tree `apple_ans` foundation has unvalidated
  opt-in RTKit boot/reset and read-only admin/identify probe paths, but no
  IO queue or namespace/disk attachment yet, and there is no Apple
  PCIe/DWC3/USB driver yet),
  so a native boot can at
  best load `loader.efi`/kernel from a firmware-readable ESP and then will
  not find a root filesystem (expected `mountroot` panic). Standalone
  m1n1/U-Boot also have no host-side serial console; the m1n1 proxy/hypervisor
  can provide a USB virtual UART, while a standalone boot only exposes the
  internal display (`simplefb`). The RAM-root ESP image in §3.3 removes the
  root-storage dependency in principle by preloading a small root image from
  the ESP; it is validated only under QEMU `virt`. A physical console/root
  strategy and a recovery plan must be settled before any hardware test.

### 3.3 RAM-root bring-up image (QEMU-validated 2026-12-31)

To make a first native diagnostic boot independent of Apple storage, the
bring-up image is a self-contained ESP with a RAM root (host-side artifact;
nothing installed to a Mac):

```
ESP (GPT, FAT32, 128 MiB host-side image)
  /EFI/BOOT/BOOTAA64.EFI      FreeBSD 15.2 loader.efi
  /boot/kernel/kernel         FreeBSD 15.2 arm64 GENERIC (locally built)
  /boot/root.img              32 MiB UFS2 image (makefs -t ffs -o version=2)
  /boot/loader.conf           mdroot_load/type/name + vfs.root.mountfrom +
                              hw.fdt.console + kern.cfg.order="fdt"
  /boot/lua/*.lua             Lua loader scripts
  /boot/defaults/loader.conf  loader defaults
  /m1n1/boot.bin              Apple variant only (m1n1 + DTBs + U-Boot)
```

Boot flow: `loader.efi` parses `loader.conf`, loads the kernel, then loads
`/boot/root.img` with type `md_image`. The kernel's built-in `md(4)` driver
(`std.arm64` has `options MD_ROOT`, `FFS`, `MSDOSFS`; `std.dev` has
`device md`) registers the preloaded module as `/dev/md0`, and
`vfs.root.mountfrom="ufs:/dev/md0"` mounts it as `/` (the test shows it
mounted read-only). `root.img` contains:

* `/sbin/init` — static PID 1 built from `boot/freebsd/bringup/init.c`
  (mounts `devfs` on `/dev`, opens `/dev/console`, prints
  `SILICONBSD_BRINGUP_READY`, runs `/rescue/sh -i` in a loop, handles
  SIGUSR1/SIGUSR2/SIGINT for halt/poweroff/reboot; no `rc.d`, no network);
* `/rescue/rescue` — FreeBSD static multi-call rescue binary with symlinks
  for the applets the shell needs (sh, mount, df, dmesg, kenv, sysctl, ...).

Two variants are built by `scripts/build_native_image.py`:

* **QEMU `virt`:** `hw.fdt.console="/pl011@9000000"`, no Apple payload.
  `make vm-bringup` boots it under `-M virt,acpi=off -dtb <QEMU DTB>` and
  verifies the full chain (`tests/logs/vm-bringup-15.2.log`, T15):
  loader `Using DTB provided by EFI`, `ofwbus0`/PL011 console with no ACPI,
  `md0: Preloaded image </boot/root.img>`, read-only `/dev/md0` root,
  static init and rescue shell commands, clean `poweroff`.
* **Apple `j313`:** `hw.fdt.console="/soc/serial@235200000"` and
  `/m1n1/boot.bin` added. **Host-side only; not booted in a VM or on a Mac
  and not installed anywhere.** `make check-boot` verifies its GPT/FAT32
  contents, `loader.conf` values and that `/m1n1/boot.bin` matches the
  current `boot.bin` (which embeds the apple,j313 DTB selected by m1n1 and
  the GNU-ld U-Boot with a valid ARM64 Image header). It exists to have a hash-verified artifact
  ready for an approved physical test. Remaining unknowns are firmware
  access to the ESP FAT partition, the actual m1n1/U-Boot DT fixups and
  serial node path, and display output; none of this is validated by the
  QEMU `virt` test, which uses a QEMU DT and PL011 UART.

---

## 4. Kernel and driver architecture

### 4.1 Upstream first

FreeBSD 15.2 already has native Apple support for AIC v1, UART, watchdog,
GPIO and the arm64 infrastructure (FIQs, spin-table, nonposted MMIO, CPU IDs).
These are used as-is. New work is developed as small, reviewable patches
against `freebsd-src` branches and carried in `freebsd/patches/<branch>/`
until upstreamed.

### 4.2 Driver modules (native unless noted)

| Module | Type | Depends on | Notes |
|---|---|---|---|
| `apple_aic` | in 15.2 upstream | — | AIC v1 IRQs/IPIs/FIQ timers |
| `apple_uart` (`exynos_uart`) | in 15.2 upstream | — | `apple,s5l-uart` |
| `apple_wdog` | in 15.2 upstream | — | watchdog + reset |
| `apple_pinctrl` | in 15.2 upstream | — | GPIO (IRQ support to add) |
| `apple_pmgr` (power states / reset) | native out-of-tree module (`drivers/soc/apple_pmgr/`, MIT option of Asahi `pmgr-pwrstate.c`); **Compiles; Tested in VM (module load/unload only)** | syscon/hwreset (15.2 built-ins) | PMGR pwrstate on/off/status, auto-PM, min-state, force flags, always-on, externally-clocked, multi-parent recursion, `hwreset` OFW provider and phandle/consumer helpers; no Linux genpd/refcounting; no PMGR node in VM, so probe/syscon/power/reset paths are unexercised; `apple_sart`/`apple_mailbox` attach call the power helper (unexecuted, no power-off on detach); not hardware-tested |
| `apple_mailbox`, `apple_rtkit`, `apple_sart` | native out-of-tree modules (`drivers/soc/`, MIT option of Asahi code); **Compiles; Tested in VM (module load/unload only)** | PMGR module (`apple_sart`/`apple_mailbox` attach call `apple_pmgr_power_on_consumer()`, unexecuted in VM); consumer `shmem_setup`; SMC core is the first RTKit consumer | Coprocessor mailbox, RTKit firmware protocol and SART DMA filter; used by ANS, DCP, ACIO and SMC.  No probe/MMIO/IRQ/protocol path has run; SART/mailbox attach call the PMGR power helper (unexecuted); `rtkit-helper` not ported; ANS2 supplies ops/shmem callbacks and creates an RTKit instance only after an explicit opt-in `dev.apple_ans.<unit>.boot=1` write (unexecuted), DCP/ACIO consumers not ported |
| `apple_dart` | native out-of-tree module (`drivers/soc/apple_dart/`, independent BSD-2-Clause reimplementation; GPL-2.0-only Asahi source used only as register reference); **Compiles; Tested in VM (module load/unload only)** | PMGR module (attach calls `apple_pmgr_power_on_consumer()`, unexecuted in VM); no iommu/busdma integration yet | Bypass/disable foundation, parameter/lock detection, unlocked reset, shared fault IRQ logging, exported bypass/disable API and sysctls; no page tables; no DART/PMGR node in VM so probe/MMIO/PMGR/reset/IRQ/bypass paths are unexercised; static DTB audit (T26) covers 14 enabled `/soc` simple-bus DARTs and notes 2 nested ACIO DARTs unreachable by simplebus; not hardware-tested |
| `apple_ans` (storage) | native out-of-tree module (`drivers/storage/apple_ans/`, independent BSD-2-Clause reimplementation; GPL-2.0 Asahi `apple.c` and GPL-2.0+ U-Boot `nvme_apple.c` used only as register/protocol facts, no code copied); **Compiles; Tested in VM (module load/unload only)** | `apple_pmgr`, `apple_sart`, `apple_mailbox`, `apple_rtkit` (`MODULE_DEPEND`; provider attach order required, no deferred probe); no DART dependency (ANS2 uses SART) | Foundation with explicit opt-in boot/reset and read-only admin/identify probe: conservative attach powers PMGR domains (`ans2`/`apcie_st`), maps `nvme`/`ans` windows, allocates IRQ resource without handler, resolves SART/mailbox/PMGR reset handle, exposes diagnostic sysctls (`nvme_base`, `nvme_size`, `ans_base`, `ans_size`, `irq`, `boot_status`, `coproc_ctrl`, `nvme_cap`, `nvme_cc`, `nvme_csts`, `boot_result`, `last_boot_status`, `probe_result`, `last_cqe_status`, `ctrl_cap`, `ctrl_vid`, `ctrl_ssvid`, `ctrl_nn`, `ctrl_sqes`, `ctrl_cqes`, `ctrl_serial`, `ctrl_model`, `ctrl_firmware`, `nsid`, `ns_nsze`, `ns_lba_size`, `ns_capacity`, `boot`, `probe`), and provides RTKit `shmem_setup`/`shmem_destroy` callbacks via coherent single-segment busdma + SART allow-list. Writing 1 to `dev.apple_ans.<unit>.boot` performs the opt-in path: lazy `apple_rtkit_init()`, reject crashed RTKit, clean `apple_rtkit_shutdown()` + clear `RUN` if running, PMGR reset assert -> `apple_rtkit_reinit()` -> deassert -> set `RUN` -> `apple_rtkit_boot()`, or `apple_rtkit_wake()` without reset when CPU `RUN` is already set; polls boot status (`0xde71ce55`) every 1 ms up to 1000 ms; detach cleans up RTKit/`RUN`. Writing 1 to `dev.apple_ans.<unit>.probe` (requires running non-crashed RTKit and boot status OK; refuses enabled controller) allocates coherent page-aligned busdma admin SQ depth 2, admin CQ depth 2, `0x2000` TCB array and 4096-byte identify buffers registered in SART, programs `UNKNOWN_CTRL` clear `PRP_NULL_CHECK`, `MODESEL=0`, `LINEAR_SQ_CTRL=1`, `MAX_PEND_CMDS_CTRL=64|64<<16`, `NVMMU_NUM_TCBS=63`, `AQA=0x00010001`, ASQ/ACQ and NVMMU ASQ TCB bases, `CC=EN|IOSQES=6|IOCQES=4|MPS=0`, waits `CSTS.RDY` (fatal check, 5 s), then issues read-only Identify Controller (CNS=1), Active Namespace List (CNS=2) and Identify Namespace (CNS=0, first active id) via the pure helpers with tag 0, DMA sync, `LINEAR_ASQ_DB` doorbell, polled CQ (100 us/5 s), `NVMMU_TCB_INVAL`/`TCB_STAT` invalidation, `ACQ_DB`, CID/status checks and sysctl parsing; failure/detach/boot disables the controller and frees SART/DMA buffers. Attach never calls RTKit or writes registers. `apple_ans_desc.h` supplies pure boot-decision, TCB/queue and NVMe admin/identify helpers (T8103 setup values, CC/CAP/CSTS decode, CQ phase ring, tag-to-TCB lookup, TCB prepare, shared-tag submit, SQE/CQE builders, one-/two-page PRP builder, identify string/namespace parsing and first active namespace selection); boot helpers drive boot and queue/NVMe helpers drive the opt-in probe. No interrupt handler, IO queue creation, read/write disk commands, namespace/disk attachment or shutdown handler; static DT audit T32 (`make check-ans`, `tests/logs/ans-dtb-audit-2027-01-01.log`), VM compile/load/unload T33 (`tests/logs/drivers-vm-build-ans-2027-01-01.log`) and userland fake-register/controller-model helper unit test T34 (`make vm-ans-unit`, `tests/logs/ans-desc-unit-2027-01-01.log`, 1328 checks) only; opt-in RTKit/reset/boot, admin/identify probe and all hardware paths unexecuted; not hardware-tested |
| `apple_pcie` | planned native | pmgr, pinctrl, phy, AIC, MSI | ECAM-compatible host bridge after init; creates PCI domain |
| `apple_dwc3` + `apple_atcphy` | planned native | dwc3, pmgr, pinctrl, AIC | USB3 on Type-C ports; ATC combo PHY |
| `apple_spi` + `spi_hid` | planned native | spibus/hidbus, pmgr | Internal keyboard & trackpad |
| `apple_smc` | native out-of-tree module (`drivers/soc/apple_smc/`, MIT option of Asahi `macsmc.c`/`macsmc.h`); **Compiles; Tested in VM (module load/unload only)** | `apple_mailbox`, `apple_rtkit`, `apple_pmgr` (`MODULE_DEPEND`); mailbox xref must be attached before SMC attach (no deferred probe); child cell `apple_smc_hwmon` | Core SMC key protocol over RTKit endpoint `0x20` + `sram` shared memory: init, key read/write/RW, key-by-index enumeration, key info, key-exists, notifications logging, sysctls (`boot_stage`, `key_count`, `sram_base`, `sram_size`, `key`, `key_info`, `value`), exported API in `apple_smc.h` (`apple_smc_get_handle` for child cells) and an `ofw_bus` child-device framework (per-child devinfo, generic OFW getters, `bus_child_pnpinfo`/`bus_get_device_path`, `bus_attach_children`, child deletion in detach). DT children `gpio`/`reboot`/`rtc` remain unattached/unimplemented; no consumer notification API or atomic mode. DT order gap: SMC precedes its mailbox sibling; load `apple_mailbox` before `apple_smc`. No SMC/RTKit node in VM, so probe/MMIO/RTKit/SRAM/protocol/child-attach paths are unexercised; static audits T27/T29 and VM load/unload T28/T31 only; not hardware-tested |
| `apple_smc_hwmon` | native out-of-tree child-cell module (`drivers/soc/apple_smc_hwmon/`, MIT option of Asahi `macsmc-hwmon.c`); **Compiles; Tested in VM (module load/unload only)** | `apple_smc` (`MODULE_DEPEND`; attaches as an `apple,smc-hwmon` child of `apple_smc`) | Read-only sensor cell: DT `current-*`/`power-*`/`temperature-*`/`voltage-*`/`fan-*` children become `dev.apple_smc_hwmon.<unit>.<name>` sysctl nodes with optional `label` and read-only `value` (mA/uW/m°C/mV) or fan `input`/`minimum`/`maximum`/`target` (RPM), using `flt `/`ioft` conversion; sensors with absent keys skipped; no fan-control writes (upstream `fan_control` not ported), no hwmon midlayer. Static audit T29 finds 11 sensors on `t8103-j313` (current=1, power=4, temp=4, voltage=2; no fans); no SMC node in VM so child attach, sensor registration/sysctl reads and conversions are unexercised; not hardware-tested |
| `apple_spmi` | planned native | — | PMIC access |
| `apple_dcp` (phase 2) | planned native | rtkit, iomfb endpoint protocol | Display; phase 1 uses `simple-framebuffer` from m1n1 |
| `xhci`/`generic_xhci` | in 15.2 upstream | — | External USB via PCIe/USB controllers |
| `nvme` | in 15.2 upstream | apple_pcie | External NVMe over Thunderbolt/USB4 (future) |
| Wi-Fi (brcmfmac) | future via LinuxKPI | apple_pcie, firmware | Not Base-critical |
| AGX GPU | future (see GPU_ROADMAP) | DRM / kernel Rust problem | Not Base scope |

### 4.3 LinuxKPI policy

* LinuxKPI is used only where a concrete driver needs it and the
  native-FreeBSD alternative is worse (primarily Wi-Fi and, later, GPU).
* LinuxKPI code is compiled as loadable kernel modules (`linuxkpi`,
  `linuxkpi_wlan`, ...), never as core kernel dependencies for Base boot.
* Platform drivers (AIC, PCIe, ANS, DWC3 glue, SMC, etc.) are native
  FreeBSD/newbus drivers; LinuxKPI cannot model Apple's platform devices well.

### 4.4 Licensing and provenance

* New SiliconBSD code: BSD-2-Clause.
* Imported code keeps its original license and notices; each file records
  upstream repository, commit and original license in `docs/UPSTREAM.md`.
* Files dual-licensed `GPL-2.0-only OR MIT` (e.g. `macsmc`,
  `macsmc-hwmon`, `apple_wdt`, `rtkit`, `sart`, DCP/IOMFB, AGX) may be
  reused under MIT with attribution; the SMC core port (`apple_smc`) and
  hwmon child port (`apple_smc_hwmon`) keep the upstream MIT notices in
  `apple_smc.c` / `apple_smc_hwmon.c` and are BSD-2-Clause for SiliconBSD
  additions.
* Files licensed `GPL-2.0` only are either ported as clearly separated
  GPL-2.0 kernel modules with full source + attribution, or reimplemented
  natively from documented hardware behaviour. No license text is changed.
  `drivers/storage/apple_ans/` follows the second path: independent
  BSD-2-Clause code written from documented register/protocol facts; the
  GPL-2.0-only Asahi `drivers/nvme/host/apple.c` (and GPL-2.0+ U-Boot
  `nvme_apple.c`) were consulted for facts only, with no code copied.

---

## 5. FreeBSD version compatibility

* Primary build target: **15.2-RELEASE** (validated in this repository).
* Secondary: **stable/15** (tracks 15.x fixes) and **14.5-RELEASE**.
* Future: `main` once it stabilizes.
* Strategy:
  1. Hardware code in `drivers/`/`platform/` uses only stable kernel
     interfaces (newbus, OFW, busdma, bus_space, intr, kobj, sysctl).
  2. Any API drift is isolated in `freebsd/version-specific/<major>/`.
  3. `freebsd/patches/<branch>/` holds patches generated from the same source
     files (quilt-style queue) so a single codebase builds on 14.x and 15.x.
  4. CI-style script `scripts/build-all-branches.sh` (planned) builds every
     supported branch in the VM; success is recorded per branch. Unbuilt
     branches are never claimed as supported.
* FreeBSD release source is pinned by release tag + `src.txz` SHA-256;
  the build VM records `uname -v` of built artifacts.

---

## 6. Editions and package profiles

| Profile | Manifests | Contents |
|---|---|---|
| Base | `installer/profiles/base.pkglist` | FreeBSD base system, `pkg`, `ca_root_nss`, `sudo`? (no; use `doas`/`su`), SSH enabled, standard tools, no X11/Wayland, no desktop |
| Desktop (future) | `installer/profiles/desktop.pkglist` | Base + KDE Plasma, SDDM, Wayland, XWayland, Mesa/AGX userspace, KDE apps |

Both profiles install the same kernel, drivers, boot chain and update
infrastructure. Hardware support is never gated on the edition.

---

## 7. Installation and disk layout (target for Milestone 6)

Text installer (TTY), built on FreeBSD's `bsdinstall` framework with a
SiliconBSD profile (not a graphical installer for Base):

* Target: an APFS-free GPT slice in free space (created by the user from
  macOS, never automatically), or an external USB/Thunderbolt disk.
* Proposed layout: small FAT32 ESP (FreeBSD `loader.efi`, m1n1/U-Boot
  `boot.bin` for native boot, DTBs), optional swap partition, ZFS root pool
  (mirrored or single-disk) with `zroot/ROOT/default`, or UFS for small media.
* No partition is resized, erased or repartitioned automatically. Existing
  partitions are preserved.
* `macOS` stays untouched on its own container; the installer only writes to
  the partition explicitly selected by the user.
* Native boot setup (installing `boot.bin` through m1n1's OS-container
  mechanism) is a separate, explicitly confirmed step (Milestone 6+), after
  recovery procedures exist.

---

## 8. Build and test architecture

* **Build host**: FreeBSD arm64 VM in QEMU/HVF (see `docs/BUILDING.md`).
  Reproducible from a pinned release image, with `src.txz` served from the
  host and verified.
* **Artifacts** (gitignored): VM disks, build logs in `tests/logs/`,
  provenance in `docs/UPSTREAM.md`.
* **Testing**: `scripts/vm-test.sh` boots images, captures serial output,
  checks `uname`, kernel config (`kern.conftxt`? `sysctl -n kern.version`,
  `kldstat`), services, and runs regression commands. Physical-hardware
  results are recorded separately and only with user approval.
* **What VMs prove**: kernel/world compilation, arm64 boot, userland, TTY
  serial, installer logic, package management, FDT plumbing (virtual DT),
  `simplefb` with synthetic DT nodes. **Not** proven: any physical M1 hardware
  (ANS, AIC, DCP, keyboard, USB4, SMC, power).

---

## 9. Key decisions and trade-offs

| ID | Decision | Alternatives | Why |
|---|---|---|---|
| D1 | Build world/kernel inside a FreeBSD arm64 VM on QEMU/HVF | Cross-build on macOS with bmake (unsupported); TCG-only VM (slow); FreeBSD on Apple Virtualization.framework (`vz`) | First-party toolchain, no host hacks, near-native speed, already validated. Virtualization.framework might work too (Darwin has `Virtualization.framework`; FreeBSD 15 supports it? untested) and can be evaluated later for faster/cleaner VM lifecycle |
| D2 | m1n1 + Asahi U-Boot → `loader.efi` | custom loader; direct Linux-style kernel boot; kexec from Linux | Reuses the only working M1 bring-up stack and FreeBSD's existing EFI+FDT path; no Linux at runtime |
| D3 | Native FreeBSD drivers for platform blocks | LinuxKPI ports of Linux platform drivers | LinuxKPI cannot model Apple platform/OF/power-domain/RTKit stack; native drivers fit newbus and avoid a large compatibility layer |
| D4 | `simplefb` TTY before any DCP driver | DCP DRM-style driver first; AGX | Fastest path to TTY; m1n1/U-Boot can hand over a framebuffer; no GPU dependency |
| D5 | Upstream-first patch queues per FreeBSD branch | Forking `freebsd-src` | Keeps SiliconBSD maintainable across releases and makes hardware support reusable |
| D6 | Release tarball source pinned by SHA + upstream repos by commit | floating branches | Reproducibility and provenance |
| D7 | UFS VM root for build VM; ZFS for installed system (where supported) | ZFS for build VM | Official VM image uses UFS and is simplest; ZFS validation is a separate test item |
| D8 | Python host automation over the serial console | SSH/password tooling, expect | No extra host packages needed; serial log is the canonical evidence; SSH can be added later via keys |

---

## 10. Known architectural risks

* FreeBSD's Apple platform support upstream is partial; some pieces (DART,
  PCIe, ANS, PMGR) may be large enough that upstreaming lags and SiliconBSD
  must carry them in `freebsd/patches/` for a long time.
* Thunderbolt/USB4 has no FreeBSD subsystem at all.
* The DCP/AGX display path is complex; TTY support depends on m1n1's
  framebuffer handoff working with FreeBSD's `simplefb`.
* Hardware testing requires changing the Mac's boot configuration, which is
  explicitly gated on user approval and recovery planning.
* Rust-in-kernel (AGX) has no FreeBSD equivalent; the GPU path may need years
  or a different approach (userspace command submission over a thin kernel
  driver).
