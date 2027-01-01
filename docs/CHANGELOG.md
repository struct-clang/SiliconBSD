# SiliconBSD — Changelog

All notable changes to SiliconBSD are documented here.
Format: Keep a Changelog style, newest first. Dates are ISO-8601 (local).

## [Unreleased] — 2027-01-01 (Milestone 3: ANS2 DT audit + `apple_ans` foundation, NVMe admin/identify helpers, opt-in RTKit boot/reset and opt-in admin/identify probe)

### Added

* `scripts/audit_ans_dtb.py` + `make check-ans` — host-side static audit of
  the `t8103-j313.dtb` ANS2 NVMe node against `apple_ans` assumptions:
  enabled `/soc/nvme@27bcc0000` simple-bus child with `apple,t8103-nvme-ans2`/
  `apple,nvme-ans2`, `nvme` 0x27bcc0000+0x40000 and `ans` 0x277400000+0x4000
  windows, one 3-cell IRQ, `apple,sart` phandle 0xa4 ->
  `/soc/iommu@27bc50000` (SART, **not** DART), `mboxes` phandle 0xa3 ->
  `/soc/mbox@277408000` (`#mbox-cells=0`, 4 IRQ names), PMGR power domains
  `ans` -> `ans2` (0x79) and `apcie0` -> `apcie_st` (0xa5), PMGR reset 0x79,
  DT order (mbox 63, SART 64, ANS2 65) and required module load order.
  Static DTB check only.
* `drivers/storage/apple_ans/apple_ans.c`, `apple_ans.h`, `Makefile` —
  initial native FreeBSD ANS2 NVMe platform controller foundation,
  independent BSD-2-Clause implementation written from documented hardware
  behaviour/register facts and the NVMe specification (GPL-2.0 Asahi
  `drivers/nvme/host/apple.c` and GPL-2.0+ U-Boot `drivers/nvme/nvme_apple.c`
  consulted as factual references only; no code copied).  Probes
  `apple,t8103-nvme-ans2` / `apple,nvme-ans2`, powers PMGR consumer domains
  with `apple_pmgr_power_on_consumer()`, maps `nvme`/`ans` windows, allocates
  IRQ resource 0 without a handler, resolves SART (not DART) via
  `apple_sart_from_phandle()`, mailbox via `apple_mbox_get(dev, 0)` and PMGR
  reset via `hwreset_get_by_ofw_idx()` (attach never asserts/deasserts it;
  the opt-in boot/reset path below may), registers
  read-only sysctls (`nvme_base`, `nvme_size`, `ans_base`, `ans_size`, `irq`,
  `boot_status`, `coproc_ctrl`, `nvme_cap`), and supplies RTKit
  `shmem_setup`/`shmem_destroy` callbacks using page-aligned coherent
  single-segment busdma memory plus `apple_sart_add_allowed_region()`/
  `apple_sart_remove_allowed_region()`.  `MODULE_DEPEND` on `apple_pmgr`,
  `apple_sart`, `apple_mailbox`, `apple_rtkit`.  **Attach performs no
  RTKit init/boot/wake/shutdown, no reset assert/deassert and no register
  writes** (the explicit opt-in boot/reset and admin/identify probe paths
  below are only triggered by separate sysctl writes); no interrupt
  handler, no IO queue or namespace/disk attachment.  `apple_ans.h` records T8103 offsets
  (`0x44` RUN bit4, `0x1210`, `0x1300 == 0xde71ce55`, `0x1304`, `0x24008`,
  `0x24908`..`0x24910`, `0x28100`..`0x28120`), admin depth 2, combined
  64-tag space, per-queue 64-slot `0x2000` TCB array at 0x80 pitch and the
  statically asserted 128-byte TCB struct; U-Boot's opposite DMA-flag
  naming and its `0x4000`-byte/count-127 TCB allocation are documented and
  not relied upon.
* `drivers/storage/apple_ans/apple_ans_desc.h` — pure, hardware-independent
  ANS2 boot-decision, TCB/queue and NVMe admin/identify helpers (no
  MMIO/bus access): boot status `0xde71ce55` recognition,
  clean-shutdown-before-reset and reset-vs-wake decisions; T8103 setup
  values (`LINEAR_SQ_CTRL`, `MAX_PEND_CMDS_CTRL`, `NVMMU_NUM_TCBS`,
  `AQA`), NVMe `CC` value/disable/shutdown, `CAP` field decode and depth
  check, `CSTS` ready/fatal/shutdown-status decode, SQE/CQ byte sizes,
  completion-ring phase/head tracking with wrap toggle, tag-to-TCB lookup
  bounded to 64 tags, TCB clear and `apple_ans_tcb_prepare()` (opcode 0,
  command id/length/PRP1/PRP2, DMA flags 0 / from-device bit 0 /
  to-device bit 1), `apple_ans_queue_submit()` with admin 0..1 vs IO
  2..63 shared-tag validation and forced `cid`/TCB tag, and
  `apple_ans_cqe_take()` consuming a pending completion; 64-byte SQE and
  16-byte CQE structs with static offset asserts, admin SQE builders
  (identify, create/delete IO CQ/SQ), TCB length mirroring `cdw12[15:0]`,
  host-write opcode classification, one-/two-page `apple_ans_prp_simple()`
  PRP pair builder (larger transfers rejected), minimal Identify
  Controller/Namespace structs with static offset asserts,
  `apple_ans_copy_id_string()` NUL/space trimming, namespace LBA-size/
  capacity parsing and CQE status decode.  `apple_ans.h` gains
  self-contained standard NVMe register offsets/bits (CAP/VS/CC/CSTS/AQA/
  ASQ/ACQ, CC EN/MPS/SHN/IOSQES=6/IOCQES=4, CSTS RDY/CFS/SHST, SQE/CQE/
  identify sizes, admin opcodes, CNS values) with window bounds asserts;
  plus `apple_ans_active_ns_first()` selecting the first active namespace
  id from a CNS=2 list and an acquire fence in `apple_ans_cqe_take()`
  between the phase-bit check and completion reads.  Boot decisions drive
  the opt-in boot path and queue/NVMe helpers drive the opt-in
  admin/identify probe; neither is called by the attach path, and no
  register writes or TCB programming happen at attach.
* Explicit opt-in ANS2 RTKit boot/reset path in `apple_ans.c` — attach
  remains conservative, but writing `1` to `dev.apple_ans.<unit>.boot`
  (reads 1 while RTKit reports running, 0 otherwise; other values rejected)
  lazily calls `apple_rtkit_init()`, rejects crashed RTKit with `EIO`,
  cleanly shuts down a running RTKit instance and clears coprocessor `RUN`,
  then either asserts PMGR reset -> calls `apple_rtkit_reinit()` -> deasserts
  reset -> sets `RUN` (`0x44` bit 4) -> calls `apple_rtkit_boot()`, or calls
  `apple_rtkit_wake()` without reset when CPU `RUN` is already set; polls
  boot status `0x1300` every 1 ms up to 1000 ms for `0xde71ce55`; exposes
  `boot_result` / `last_boot_status`; serializes with an `sx` lock; detach
  shuts down/clears `RUN`/frees any RTKit instance created this way.  No
  interrupt handler, IO queue, namespace/disk attachment or shutdown
  handler; **never triggered by attach and unexecuted in VM or on
  hardware**.  (Admin queue/NVMMU/TCB programming is a separate explicit
  opt-in probe below.)
* Explicit opt-in ANS2 admin queue/controller init and read-only
  Identify Controller/Namespace probe in `apple_ans.c`
  (`dev.apple_ans.<unit>.probe`, never triggered by attach): requires a
  running non-crashed RTKit and boot status `0xde71ce55` (so `boot=1`
  first), rejects writes other than 1 (`EINVAL`) and refuses a controller
  with `CC.EN` or `CSTS.RDY` set (`EBUSY`); checks CAP `MPSMIN==0` and
  admin depth 2 support; allocates coherent zeroed page-aligned
  single-segment busdma buffers for admin SQ (depth 2), admin CQ (depth 2),
  the `0x2000` 64-slot TCB array and a 4096-byte identify buffer,
  registering each in SART; programs `UNKNOWN_CTRL` clear
  `PRP_NULL_CHECK`, `MODESEL=0` (U-Boot T8103 facts; Linux does not write
  these), `LINEAR_SQ_CTRL=1`, `MAX_PEND_CMDS_CTRL=64|64<<16`,
  `NVMMU_NUM_TCBS=63`, `AQA=0x00010001`, 64-bit `ASQ`/`ACQ` and
  `NVMMU_ASQ_TCB_BASE`, then `CC=EN|IOSQES=6|IOCQES=4|MPS=0` and waits for
  `CSTS.RDY` (fatal check, 5 s timeout).  Submits read-only Identify
  Controller (CNS=1), Active Namespace List (CNS=2) and Identify Namespace
  (CNS=0, first active id) via `apple_ans_queue_submit()` with tag 0, SQ/
  TCB DMA sync and `LINEAR_ASQ_DB` doorbell, polls the CQ every 100 us for
  5 s through `apple_ans_cqe_take()`, invalidates the TCB with
  `NVMMU_TCB_INVAL`/reads `NVMMU_TCB_STAT`, rings `ACQ_DB`, checks CID and
  NVMe status, syncs the identify buffer (`PREREAD` before command,
  `POSTREAD` after completion) and parses serial/model/firmware,
  VID/SSVID/NN/SQES/CQES and NSID/NSZE/LBA size/byte capacity into
  read-only sysctls (`nvme_cc`, `nvme_csts`, `probe_result`,
  `last_cqe_status`, `ctrl_cap`, `ctrl_vid`, `ctrl_ssvid`, `ctrl_nn`,
  `ctrl_sqes`, `ctrl_cqes`, `ctrl_serial`, `ctrl_model`, `ctrl_firmware`,
  `nsid`, `ns_nsze`, `ns_lba_size`, `ns_capacity`).  Probe failure, boot
  and detach disable the controller (clear `CC.EN`, wait `CSTS.RDY=0`) and
  remove/free SART+DMA buffers; no interrupt handler, IO queue creation,
  read/write command, namespace/disk attachment or shutdown handler.
  **Never triggered by attach; unexecuted in VM and on hardware.**
* `tests/unit/ans_desc_test.c` + `scripts/ans_desc_test_vm.py` +
  `make vm-ans-unit` — userland unit test compiled and run in the FreeBSD
  15.2 build VM against fake NVMe registers, fake admin/IO TCB arrays and
  a small fake admin-queue controller model: 1328 checks covering boot
  status/action decisions, layout/offsets, setup values, TCB
  clear/prepare/DMA flags, per-tag and per-queue isolation, admin
  0..1/IO 2..63 tag ranges, 64-tag bounds, admin depth-2 and IO depth-64
  CQ phase wrap, NVMMU invalidation, NVMe CC/CAP/CSTS helpers, SQE/CQE
  layouts, admin SQE builders, one-/two-page PRP pairs, identify string
  and namespace geometry parsing, active namespace list selection, CQE
  status decode/take, and a simulated
  controller enable/admin queue/identify/create/delete/error sequence with
  CQ doorbell and TCB invalidation; no Apple MMIO, `bus_space`, busdma,
  SART, IRQ or driver path.
* `drivers/storage/Makefile`, top-level `drivers/Makefile` (`SUBDIR= soc
  storage`), `drivers/storage/README.md`; `scripts/build_drivers_vm.py` now
  packs `drivers/` (archive root `drivers/`), builds `soc/` and `storage/`,
  and loads `apple_ans` after `apple_rtkit` (reverse-order unload);
  `drivers/README.md` and `drivers/soc/README.md` updated.
* Documentation corrections/updates: `docs/DRIVER_AUDIT.md` (§2.6/§2.7 fixed
  to state ANS2 uses SART, not DART; records the BSD-2-Clause independent
  implementation decision and initial foundation), `docs/ARCHITECTURE.md`,
  `docs/ROADMAP.md`, `docs/TESTING.md`, `docs/HARDWARE_SUPPORT.md`,
  `docs/BUILDING.md`, `docs/RESEARCH.md`, `docs/INSTALLATION.md`,
  `docs/RECOVERY.md`, `docs/UPSTREAM.md`, `README.md`, `Makefile`.

### Verified

* T32: **PASS** (`make check-ans`,
  `tests/logs/ans-dtb-audit-2027-01-01.log`) — `t8103-j313.dtb` SHA-256
  `75c0fc72…525d`; one enabled `/soc/nvme@27bcc0000`; `nvme`
  0x27bcc0000+0x40000 and `ans` 0x277400000+0x4000; IRQ specifier `0,590,4`;
  `apple,sart` 0xa4 -> `/soc/iommu@27bc50000` (`apple,t8103-sart`,
  0x27bc50000+0x10000); `mboxes` 0xa3 -> `/soc/mbox@277408000`
  (`apple,t8103-asc-mailbox`, `#mbox-cells=0`, 4 IRQ names); PMGR domains
  `ans2` (0x79) and `apcie_st` (0xa5); reset 0x79 (`#reset-cells=0`); DT
  order mbox 63/SART 64 before ANS2 65; no warnings.  Static DTB check only;
  no driver/MMIO/PMGR/SART/mailbox/RTKit/IRQ/queue path executed.
* T33: **PASS** (`scripts/build_drivers_vm.py --log
  tests/logs/drivers-vm-build-ans-2027-01-01.log`, rebuilt after adding the
  opt-in admin queue/controller init and read-only identify probe) — source
  archive SHA-256 `3e3f423a…51c0` (final tree after fixing the identify
  receive buffer DMA sync to `BUS_DMASYNC_PREREAD`; prior probe archives
  `d6347dac…f5cd`, `0d56d99e…b64e`, before that `08348169…4494` after
  pure NVMe admin/identify/PRP helpers and fake-controller model,
  `b1977f1b…88e7` after the opt-in RTKit boot/reset path and boot-decision
  helpers, `d818a77c…2886` after `apple_ans_desc.h`, initial
  `6bca4138…b89b`); all eight modules built with `-Werror`; the seven
  other module hashes unchanged and `apple_ans.ko` now 32,728 bytes
  SHA-256 `ebc54ee0…8543`; all eight loaded in order id=2..9 (`apple_ans`
  id=6 as `simplebus/apple_ans`), unloaded reverse id=9..2 with RC=0 and
  clean poweroff.  **Compile + module registration/load/unload only**:
  QEMU `virt` has no ANS2/SART/mailbox/RTKit/PMGR nodes, so probe/attach,
  PMGR power-on, MMIO mapping, IRQ allocation, SART/mailbox/reset lookup,
  busdma/SART shmem callbacks, the opt-in RTKit/reset/boot path, the opt-in
  admin queue/controller init/identify probe (DMA/SART allocations,
  controller register writes, doorbells, NVMMU invalidation) and all other
  hardware paths are unexecuted; no Apple hardware touched; not
  hardware-tested.
* T34: **PASS** (`make vm-ans-unit`,
  `tests/logs/ans-desc-unit-2027-01-01.log`) — userland boot-decision,
  TCB/queue and NVMe admin/identify helper unit test (`ans_desc_test.c`
  against `apple_ans.h`/`apple_ans_desc.h`, a fake NVMe register/TCB model
  and a fake admin-queue controller model) built with
  `cc -std=gnu11 -O2 -Wall -Wextra -Werror` in the FreeBSD 15.2 build VM;
  source archive SHA-256 `7ea7c3cb…2474` (prior archive `58a76d18…8596`);
  `ANS_DESC_UNIT_RESULT=PASS checks=1328 failures=0`; clean poweroff.
  **Fake-register/controller-model unit test only**: no Apple MMIO,
  `bus_space`, busdma, SART, IRQ, reset or `apple_ans` probe/attach path
  executed; no Apple hardware touched; not hardware-tested.

## [Unreleased] — 2026-12-31 (Milestone 3: SMC child cells + hwmon sensor cell)

### Added

* `apple_smc` (`drivers/soc/apple_smc/`) now provides an `ofw_bus`
  child-device framework: at attach every DT child of the SMC node is
  instantiated as a FreeBSD child device with a per-child
  `struct ofw_bus_devinfo` (freed via `bus_child_deleted`); the bus
  implements the generic OFW getters plus `bus_child_pnpinfo` and
  `bus_get_device_path`, calls `bus_attach_children()`, deletes children
  first on detach, and exports `apple_smc_get_handle()` in
  `apple_smc.h` for child-cell drivers.  The DT cells `apple,smc-gpio`,
  `apple,smc-reboot` and `apple,smc-rtc` are created but remain
  unattached/unimplemented.
* `drivers/soc/apple_smc_hwmon/apple_smc_hwmon.c` and `Makefile` — native
  FreeBSD out-of-tree SMC hwmon sensor child cell for `apple,smc-hwmon`,
  ported from Asahi Linux `drivers/hwmon/macsmc-hwmon.c` under the
  upstream `GPL-2.0-only OR MIT` option (MIT notice retained; SiliconBSD
  code BSD-2-Clause).  Matches `apple,smc-hwmon` children of `apple_smc`
  (`DRIVER_MODULE(apple_smc_hwmon, apple_smc, ...)`,
  `MODULE_DEPEND(apple_smc_hwmon, apple_smc, 1, 1, 1)`) and obtains the
  parent handle via `apple_smc_get_handle()`.  FreeBSD has no hwmon
  midlayer, so each `current-*`/`power-*`/`temperature-*`/`voltage-*`
  DT sensor becomes a sysctl node `dev.apple_smc_hwmon.<unit>.<name>`
  with an optional `label` and read-only `value` in Linux hwmon units
  (mA/uW/m°C/mV); `fan-*` nodes expose read-only `input` and optional
  `minimum`/`maximum`/`target` in RPM.  Reads support only `flt ` (4-byte
  IEEE-754 float) and `ioft` (8-byte 48.16 unsigned fixed point) keys
  with upstream scaling (1000 for temperature/voltage/current, 1,000,000
  for power, 1 for fan) and signed 64-bit saturation; other key types
  return `EOPNOTSUPP`.  Sensor keys come from the DT `apple,key-id`
  property (validated as a NUL-terminated 4-character FourCC); key info is
  queried from the parent at attach, absent keys are skipped, and attach
  returns `ENODEV` if no sensor remains.  Upstream's unsafe `fan_control`
  write path is intentionally not ported; all attributes are read-only.
  Added to `drivers/soc/Makefile` and `scripts/build_drivers_vm.py`
  (load order after `apple_smc`; unloaded in reverse).
* `scripts/audit_smc_dtb.py` + `make check-smc` — extended to validate the
  `apple,smc-hwmon` child, supported sensor name prefixes, 4-character
  `apple,key-id` properties and per-type sensor counts; GPIO/reboot/RTC
  remain reported as unimplemented cells.

### Verified

* T29: **PASS** (`make check-smc`) — `t8103-j313.dtb` (SHA-256
  `75c0fc72…525d`) has one `/soc/smc@23e400000` node and one
  `apple,smc-hwmon` child with 11 supported sensors (`current=1`,
  `power=4`, `temp=4`, `voltage=2`; no fan nodes on this fanless model),
  all with valid `apple,key-id`; warnings only for the unimplemented
  `gpio`/`reboot`/`rtc` cells and the SMC-before-mailbox DT order; log
  `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`.  Static DTB check
  only; no driver, RTKit, SRAM, protocol, sysctl or conversion path
  executed.
* T30: **PASS** (initial pre-review build,
  `scripts/build_drivers_vm.py --log
  tests/logs/drivers-vm-build-smc-hwmon-2026-12-31.log`) — source archive
  SHA-256 `fc884fc6…c486`; prior five modules unchanged; `apple_smc.ko`
  27,456 bytes SHA-256 `d7d69278…8587`; `apple_smc_hwmon.ko` 14,528 bytes
  SHA-256 `040bcd0d…3e94`; all seven modules loaded id=2..8
  (`apple_smc` id=7, `apple_smc_hwmon` id=8; `kldstat -v` shows
  `simplebus/apple_smc` and `apple_smc/apple_smc_hwmon`), unloaded
  reverse order, clean poweroff.  Superseded by T31.
* T31: **PASS** (final post-review build,
  `scripts/build_drivers_vm.py --log
  tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`) — source
  archive SHA-256 `9015253c…232b`; prior five modules unchanged
  (`apple_pmgr.ko` 18,872 bytes `ac0c6d2a…7b5c`, `apple_sart.ko` 14,928
  bytes `284fcac5…4a82`, `apple_mailbox.ko` 15,816 bytes `ea9b2922…bc51`,
  `apple_rtkit.ko` 22,400 bytes `462a3423…a3e0`, `apple_dart.ko` 18,632
  bytes `99f1d44a…e1b7`); `apple_smc.ko` 28,008 bytes SHA-256
  `088124a8…901f`; `apple_smc_hwmon.ko` 14,320 bytes SHA-256
  `99dfa911…7548`; all seven modules loaded in order id=2..8, unloaded
  reverse id=8..2 with RC=0 and clean poweroff.  **Compile + module
  registration/load/unload only**: QEMU `virt` has no SMC/mailbox/RTKit/
  PMGR node, so hwmon child attach, sensor registration, sysctl reads,
  key lookups and FLT/IOFT conversion paths are unexecuted; no Apple
  hardware touched; not hardware-tested.

## [Unreleased] — 2026-12-31 (Milestone 3: SMC core driver module)

### Added

* `drivers/soc/apple_smc/apple_smc.c` / `apple_smc.h` / `Makefile` —
  native FreeBSD out-of-tree SMC core driver and first RTKit consumer,
  ported from Asahi Linux `drivers/mfd/macsmc.c` +
  `include/linux/mfd/macsmc.h` under the upstream `GPL-2.0-only OR MIT`
  option (MIT notice retained; SiliconBSD code BSD-2-Clause).  Probes
  `apple,t8103-smc` / `apple,smc`, maps the `smc` and `sram` windows,
  resolves the mailbox via `apple_mbox_get()`, initializes RTKit endpoint
  `0x20` with a `shmem_setup` callback mapping the 0x1000-byte SMC buffer
  inside `sram`, sends `SMC_MSG_INITIALIZE`, reads key count and enables
  notifications via the `NTAP` flag.  Implements key read/write/RW,
  key-by-index enumeration, key info and key-exists API (`apple_smc.h`),
  per-device sysctls (`boot_stage`, `key_count`, `sram_base`, `sram_size`,
  `key`, `key_info`, `value`), sequence-id reply correlation so late replies
  after the 500 ms timeout are discarded, crash completion of pending waits,
  atomic `boot_stage`, and detach that clears the RTKit pointer under the
  command lock.  Core only: child cells (`apple,smc-gpio`, `apple,smc-reboot`,
  `apple,smc-hwmon`, `apple,smc-rtc`), atomic mode and consumer notification
  API are not implemented.  DT-order gap: the target DTB places the SMC node
  before its mailbox sibling and FreeBSD has no deferred probe, so modules
  must be loaded with `apple_mailbox` first (no built-in attach).  Added to
  `drivers/soc/Makefile` and `scripts/build_drivers_vm.py`; module load order
  is `apple_pmgr`, `apple_sart`, `apple_mailbox`, `apple_rtkit`, `apple_dart`,
  `apple_smc`, unloaded in reverse.
* `scripts/audit_smc_dtb.py` + `make check-smc` — host-side static audit of
  the SMC DT node, `smc`/`sram` register windows, mailbox phandle, child
  nodes and DT ordering in `t8103-j313.dtb`.

### Verified

* T27: **PASS** (`make check-smc`) — `/soc/smc@23e400000` (`apple,t8103-smc`,
  `apple,smc`) has `smc` 0x23e400000+0x4000 and `sram`
  0x23fe00000+0x100000, no PMGR/clocks/resets, mailbox phandle 0x89 ->
  `/soc/mbox@23e408000` (`apple,t8103-asc-mailbox`, `apple,asc-mailbox-v4`,
  0x23e408000+0x4000, 4 IRQ names), and children gpio/reboot/hwmon/rtc;
  warnings for DT order (`smc_index=44`, `mbox_index=45`) and unimplemented
  children.  Static DTB check only; log
  `tests/logs/smc-dtb-audit-2026-12-31.log`.
* T28: **PASS** (`scripts/build_drivers_vm.py --log
  tests/logs/drivers-vm-build-smc-2026-12-31.log`) — source archive SHA-256
  `efab8edd515e82f11f6b776dc6df5868bbd27f88d506777de0b5ef0fd96da31b`;
  `apple_smc.ko` 23,456 bytes SHA-256
  `2aedeabd8e51b252395254f306f61a077dfc5178f908e4535046d21ecd1cf9eb`;
  prior five module hashes unchanged (`apple_pmgr.ko` 18,872 bytes
  `ac0c6d2a…7b5c`, `apple_sart.ko` 14,928 bytes `284fcac5…4a82`,
  `apple_mailbox.ko` 15,816 bytes `ea9b2922…bc51`, `apple_rtkit.ko` 22,400
  bytes `462a3423…a3e0`, `apple_dart.ko` 18,632 bytes `99f1d44a…e1b7`).
  Loaded in order id=2..7 (`apple_smc` id=7, `kldstat -v` shows
  `simplebus/apple_smc`), unloaded reverse id=7..2, clean poweroff.
  **Compile + module load/unload only**: QEMU `virt` has no Apple SMC,
  mailbox, RTKit or PMGR nodes, so probe/attach, MMIO, RTKit/SMEM/SRAM
  setup, SMC protocol/key/notification paths and sysctls are all
  unexecuted; no Apple hardware touched; not hardware-tested.

## [Unreleased] — 2026-12-31 (Milestone 3: DART bypass-first driver module)

### Added

* `drivers/soc/apple_dart/apple_dart.c` / `apple_dart.h` / `Makefile` —
  native FreeBSD out-of-tree module for Apple DART IOMMU nodes
  (`apple,t8103-dart`, `apple,t8103-usb4-dart`, `apple,t6000-dart`,
  `apple,t8110-dart`).  Independent BSD-2-Clause reimplementation written
  from the hardware register interface documented by Asahi Linux
  `drivers/iommu/apple-dart.c` (GPL-2.0-only; no code copied).  Implements
  PARAMS1/2 (and T8110 PARAMS3/4) discovery, PMGR power-on during attach
  (`MODULE_DEPEND` on `apple_pmgr`), 16 KiB MMIO check, lock detection
  (locked DARTs never have TCR/TTBR/protect written), unlocked reset (TCR=0,
  clear TTBRs, set global stream-enable words, clear error, invalidate TLB),
  shared fault IRQ ithread with
  T8020/T6000/T8110 fault decoding and `ppsratecheck` logging, exported
  bypass/disable API (`apple_dart_enable_bypass`, `apple_dart_disable_dma`,
  `apple_dart_from_phandle`) and per-device sysctls (`dev.apple_dart.*`,
  including writable `bypass`).  Deliberately bypass/disable-only: no page
  tables, IOMMU/busdma integration, per-consumer stream binding or TLB range
  invalidation yet.  Added to `drivers/soc/Makefile` and
  `scripts/build_drivers_vm.py`; loading on a live system resets unlocked
  DARTs and blocks DMA (TCR=0) on all matched streams until bypass or
  translation is programmed.
* `scripts/audit_dart_dtb.py` + `make check-dart` — host-side static audit
  of DART nodes in `t8103-j313.dtb` against driver assumptions.

### Verified

* T25: **PASS** (`make vm-drivers`) — all five modules rebuild with
  `-Werror` and `kldload`/`kldunload` in QEMU `virt`: `apple_pmgr.ko`
  unchanged (18,872 bytes, SHA-256 `ac0c6d2a…7b5c`), `apple_sart.ko`
  unchanged (14,928 bytes, `284fcac5…4a82`), `apple_mailbox.ko` unchanged
  (15,816 bytes, `ea9b2922…bc51`), `apple_rtkit.ko` unchanged (22,400 bytes,
  `462a3423…a3e0`), `apple_dart.ko` 18,632 bytes SHA-256
  `99f1d44a…e1b7`; loaded order id=2/3/4/5/6, unloaded reverse order
  id=6/5/4/3/2, clean poweroff.  **Compile + module load/unload only**:
  QEMU `virt` has no Apple DART/PMGR/SART/mailbox/RTKit nodes, so DART
  probe/attach, MMIO, PMGR power, reset, fault IRQ and bypass paths are
  all unexecuted; no Apple hardware touched; not hardware-tested.  Log:
  `tests/logs/drivers-vm-build-dart-2026-12-31.log`.
* T26: **PASS** (`make check-dart`) — static DTB audit found 22
  `apple,t8103-dart` nodes in `t8103-j313.dtb` (16 enabled, 6 disabled);
  14 enabled are `/soc` simple-bus children with supported compatible,
  0x4000 MMIO, IRQ, `#iommu-cells` 1/5 and no clocks/`apple,dma-range`;
  8 distinct PMGR pwrstate phandles resolve with 0 cells; 2 enabled DARTs
  are nested under `/soc/cio@...` ACIO nodes and are not reachable by
  `DRIVER_MODULE(apple_dart, simplebus, ...)` yet.  Host-side static check
  only; log `tests/logs/dart-dtb-audit-2026-12-31.log`.

## [Unreleased] — 2026-12-31 (PMGR consumer wiring for SART/mailbox)

### Changed

* `drivers/soc/apple_sart/apple_sart.c`, `drivers/soc/apple_mailbox/apple_mailbox.c` —
  attach now calls `apple_pmgr_power_on_consumer(dev)` to power on any PMGR
  `power-domains` listed on the device node, and both modules declare
  `MODULE_DEPEND(..., apple_pmgr, 1, 1, 1)`.  No runtime PM/refcounting is
  added: domains are not powered off on detach because they may be shared.
  `apple_rtkit` remains a library with no own PMGR handling (consumers must
  power their coprocessor domains first).
* `drivers/soc/Makefile` and `scripts/build_drivers_vm.py` — load/visit
  `apple_pmgr` first, then `apple_sart`, `apple_mailbox`, `apple_rtkit`;
  unload in reverse.

### Verified

* T24: **PASS** (`make vm-drivers`) — all four modules rebuild in the
  FreeBSD 15.2 VM: `apple_pmgr.ko` unchanged (18,872 bytes, SHA-256
  `ac0c6d2a…7b5c`), `apple_sart.ko` 14,928 bytes SHA-256
  `284fcac5…4a82`, `apple_mailbox.ko` 15,816 bytes SHA-256
  `ea9b2922…bc51`, `apple_rtkit.ko` unchanged (22,400 bytes, SHA-256
  `462a3423…a3e0`).  Loaded in order id=2/3/4/5 (`apple_pmgr` refcount
  reached 3 after SART and mailbox loaded), unloaded reverse id=5/4/3/2,
  clean poweroff.  **Compile + module load/unload only**: QEMU `virt` has
  no Apple PMGR/SART/mailbox node, so the attach-time PMGR power-on calls,
  probe/attach, MMIO/IRQ/FIFO and PMGR syscon power/reset paths are all
  unexecuted; no hardware touched; not hardware-tested.  Log:
  `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`.

## [Unreleased] — 2026-12-31 (Milestone 3: PMGR power-state/reset module)

### Added

* `drivers/soc/apple_pmgr/apple_pmgr.c` / `apple_pmgr.h` / `Makefile` —
  native FreeBSD out-of-tree kernel module for Apple PMGR device power states
  and resets, ported from Asahi Linux `drivers/pmdomain/apple/pmgr-pwrstate.c`
  under the upstream MIT option (attribution retained; project header
  BSD-2-Clause).  Implements the PMGR pwrstate register layout and policy
  (active/clock-gated/power-gated targets, `AUTO_ENABLE`, `apple,min-state`,
  force-disable/force-reset pre-actions, always-on attach handling,
  externally-clocked active tolerance, 100 x 1 us polling with `DELAY(1)`),
  multi-parent `power-domains` recursion (up to 8 parents; 74 of 140
  `t8103-j313` nodes declare parents, up to 4), OFW `hwreset(4)` provider
  registration, phandle helpers and consumer `power-domains` helpers in
  `apple_pmgr.h`.  FreeBSD adaptations: no Linux `genpd`/refcounting/device
  links; registers accessed through the parent `simple-mfd` `syscon` handle
  using the child `reg` offset (avoiding the 15.2 `simple_mfd` child resource
  quirk); per-domain spin mutex; positive errno; parent lookup deferred to
  power-on (returns `ENODEV` until attached).  `apple-pmgr-misc.c` was not
  ported (compatibles only t6000/t6020, not M1; `MODULE_LICENSE("GPL")`).
* `drivers/soc/Makefile` builds `apple_sart`, `apple_mailbox`, `apple_rtkit`
  and `apple_pmgr`; `scripts/build_drivers_vm.py` loads them in dependency
  order and unloads them in reverse.

### Verified

* T23: **PASS** (`make vm-drivers`) — `apple_sart.ko` (14,392 bytes,
  SHA-256 `17a65c73…ec8a`, unchanged), `apple_mailbox.ko` (15,256 bytes,
  SHA-256 `d34f642f…eaa`, unchanged), `apple_rtkit.ko` (22,400 bytes,
  SHA-256 `462a3423…a3e0`, unchanged) and `apple_pmgr.ko` (18,872 bytes,
  SHA-256 `ac0c6d2a…7b5c`) compile cleanly with `-Werror` and
  `kldload`/`kldunload` in dependency order in QEMU `virt` (`kldstat -v`
  shows `simplebus/apple_sart`, `simplebus/apple_mailbox`, `apple_rtkit`,
  `simplebus/apple_pmgr`; unloaded reverse order; clean poweroff).
  **Compile + module load/unload only**: QEMU `virt` has no Apple
  SART/mailbox/RTKit/PMGR nodes and no Apple hardware was touched;
  probe/attach/MMIO/IRQ/FIFO, RTKit protocol/shmem/crash handling, and all
  PMGR syscon power/reset/parent-recursion paths are unexercised; no consumer
  is wired to `apple_pmgr`; not hardware-tested.  Log:
  `tests/logs/drivers-vm-build-pmgr-2026-12-31.log`.

## [Unreleased] — 2026-12-31 (Milestone 3: RTKit IPC core module + mailbox RX rework)

### Added

* `drivers/soc/apple_rtkit/apple_rtkit.c` / `apple_rtkit.h` / `Makefile` —
  native FreeBSD out-of-tree kernel module for the Apple RTKit coprocessor
  IPC core, ported from Asahi Linux `drivers/soc/apple/rtkit.c`,
  `rtkit-internal.h` and `rtkit-crashlog.c` under the upstream MIT option
  (attribution retained; project header BSD-2-Clause). Implements RTKit
  protocol v11-v12 management (HELLO/EPMAP/STARTEP, AP/IOP power states),
  endpoint bitmap, syslog/OSLOG/ioreport/crashlog endpoints and crashlog
  dump, ordered RX via a single-thread taskqueue with an embedded `rx_task`
  and spin-locked message FIFO, mutex/condvar completions with 1000 ms
  timeout, and `apple_rtkit_ops` callbacks (`crashed`, `recv_message`,
  `recv_message_early`, `shmem_setup`, `shmem_destroy`).  FreeBSD adaptations:
  `shmem_setup` is required (no DMA-coherent fallback), `iomem` is a
  `bus_space` mapping, errors are positive errno, no PMGR/reset handling,
  and `rtkit-helper` + consumers (ANS2, DCP, ACIO, SMC) are not ported.
* `drivers/soc/Makefile` now builds `apple_sart`, `apple_mailbox` and
  `apple_rtkit`; `scripts/build_drivers_vm.py` loads modules in dependency
  order, unloads them in reverse order, and accepts library modules without
  a `simplebus` device entry (`apple_rtkit` is listed by its module name).

### Changed

* `apple_mailbox` RX drain now reads up to 8 FIFO messages per batch and
  invokes the registered callback after releasing the receive spin mutex,
  allowing `apple_rtkit` to enqueue taskqueue work from the callback; the
  mailbox module hash changed accordingly (T22).

### Verified

* T22: **PASS** (`make vm-drivers`) — `apple_sart.ko` (14,392 bytes,
  SHA-256 `17a65c73…ec8a`, unchanged), `apple_mailbox.ko` (15,256 bytes,
  SHA-256 `d34f642f…eaa`) and `apple_rtkit.ko` (22,400 bytes, SHA-256
  `462a3423…a3e0`) compile cleanly with `-Werror` and `kldload`/`kldunload`
  in dependency order in QEMU `virt` (`kldstat -v` shows
  `simplebus/apple_sart`, `simplebus/apple_mailbox`, `apple_rtkit`; clean
  poweroff). **Compile + module load/unload only**: QEMU `virt` has no
  Apple SART/mailbox/RTKit nodes and no Apple hardware was touched;
  probe/attach/MMIO/IRQ/FIFO and all RTKit protocol/shmem/crash paths are
  unexercised. Log: `tests/logs/drivers-vm-build-rtkit-2026-12-31.log`.

## [Unreleased] — 2026-12-31 (Host-side post-m1n1/U-Boot DTB fixup simulation)

### Added

* `scripts/simulate_apple_dtb.py` + `make simulate-dtb` (T21): host-only
  simulation of m1n1 `dt_set_memory`, `dt_set_fb` and CPU spin-table
  `cpu-release-addr` fixups on the compiled Asahi `t8103-j313.dtb`, producing
  `build/dt/apple-sim/t8103-j313-post-m1n1.dtb` (passes
  `check-apple-dtb.sh --stage ready`) and a modelled U-Boot
  `ft_board_setup()` `stdout-path=/chosen/framebuffer` variant (fails
  `ready` as expected). Log: `tests/logs/apple-dtb-sim-2026-12-31.log`.
  Values are synthetic; m1n1/U-Boot are not executed and no hardware, disk,
  ESP, NVRAM or boot setting is touched.

## [Unreleased] — 2026-12-31 (Milestone 3: ASC/M3 mailbox module + multi-module build)

### Added

* `drivers/soc/apple_mailbox/apple_mailbox.c` / `apple_mailbox.h` — native
  FreeBSD out-of-tree kernel module for the Apple ASC/T8015/M3 coprocessor
  mailbox, ported from Asahi Linux `drivers/soc/apple/mailbox.c` under its
  MIT license option (attribution retained; project header BSD-2-Clause).
  Implements the 96-bit mailbox message protocol, ASC/T8015/M3 register
  layouts, A2I/I2A FIFOs, `recv-not-empty` interrupt ithread handler,
  receive callback registration, and a 500 ms polled TX full-bit wait.
  FreeBSD port notes: no runtime PM/device links (consumer must enable the
  PMGR power domain first); only `recv-not-empty` IRQ requested (avoids the
  level-triggered `send-empty` IRQ because FreeBSD lacks a public per-IRQ
  disable/enable API); RX callback runs under a spin mutex and must not
  sleep; start/stop are not yet serialized against concurrent callers.
* `drivers/soc/` restructured into subdirectories (`apple_sart/`,
  `apple_mailbox/`, recursive `Makefile`) so `scripts/build_drivers_vm.py`
  builds and tests every module in one snapshot VM run; `Makefile` target
  `vm-drivers` now logs to `tests/logs/drivers-vm-build-<UTC date>.log`
  and uploads all `.ko` files to `build/drivers-out/`.
* Docs updated: `docs/DRIVER_AUDIT.md` (mailbox row + §2.13 details),
  `docs/ROADMAP.md` (mailbox ported, RTKit next), `docs/TESTING.md` (T20),
  `docs/HARDWARE_SUPPORT.md`, `docs/BUILDING.md` §7.2, `README.md`,
  `drivers/soc/README.md`.

### Verified

* T20: **PASS** (`make vm-drivers`) — `apple_sart.ko` (14,392 bytes,
  SHA-256 `17a65c73…ec8a`, unchanged) and `apple_mailbox.ko` (15,040 bytes,
  SHA-256 `102f1026…5b7c`) build cleanly with `-Werror` and both
  `kldload`/`kldunload` in QEMU `virt` (`kldstat -v` shows
  `simplebus/apple_sart`, `simplebus/apple_mailbox`; clean poweroff).
  **Compile + module load/unload only**: QEMU `virt` has no Apple SART or
  mailbox nodes and no Apple hardware was touched; probe/attach/MMIO/IRQ/FIFO
  paths are unexercised.

## [Unreleased] — 2026-12-31 (Milestone 3 start: SART DMA filter module)

### Added

* `drivers/soc/apple_sart.c` / `apple_sart.h` (now moved to
  `drivers/soc/apple_sart/`) — native FreeBSD out-of-tree
  kernel module for the Apple SART DMA address filter, ported from Asahi
  Linux `drivers/soc/apple/sart.c` under its MIT license option (upstream
  attribution retained; SiliconBSD files BSD-2-Clause). Supports the
  SART v0/v2/v3 register layouts (`apple,t8015-sart`, `apple,t8103-sart`,
  `apple,t6000-sart`), preserves bootloader-protected entries, clears
  consumer entries on shutdown, and exports `apple_sart_add_allowed_region`,
  `apple_sart_remove_allowed_region` and `apple_sart_from_phandle`.
  No PMGR/power-domain handling yet.
* `drivers/soc/Makefile`, `drivers/soc/README.md` — out-of-tree module build
  against FreeBSD 15.2 `SYSDIR`/`KERNBUILDDIR`.
* `scripts/build_drivers_vm.py` / `make vm-drivers` — boots
  `siliconbsd-build-15.2.qcow2` with `-snapshot`, fetches a hash-verified
  `drivers/soc` tarball over host HTTP, builds with the kernel's `-Werror`
  flags, runs `kldload`/`kldstat`/`kldunload`, uploads the `.ko` to
  `build/drivers-out/`, and records the transcript.
* Docs updated: `docs/DRIVER_AUDIT.md` (SART row split/added, §2.13),
  `docs/ROADMAP.md` (Milestone 3 in progress), `docs/TESTING.md` (T19),
  `docs/HARDWARE_SUPPORT.md`, `docs/BUILDING.md` §7.2, `README.md`.

### Verified

* T19: **PASS** (`make vm-drivers`) — `apple_sart.ko` 14,392 bytes SHA-256
  `17a65c735eba7664f270abfaf66f6fd544ea30cfa2f128fbd0c7c2f3ba16ec8a`
  builds cleanly and `kldload`s/`kldunload`s in QEMU `virt`
  (`tests/logs/driver-sart-vm-build-2026-12-31.log`). **Compile + module
  load/unload only**: QEMU `virt` has no SART device and no Apple hardware
  was touched; probe/MMIO is unexercised.

## [Unreleased] — 2026-12-31 (Milestone 2: recovery + serial-capture plans)

### Added

* `docs/RECOVERY.md` — approval-gated recovery plan for MacBook Air M1
  (`j313`): protected partitions (System Recovery `Apple_APFS_Recovery`,
  iBoot System Container, existing macOS), macOS/Startup Options/recoveryOS/
  1TR/DFU recovery paths, backup/restore of existing `m1n1/boot.bin`,
  preconditions + approval checklist, failure decision tree. Draft only;
  no physical disk/ESP/NVRAM/boot configuration was read or changed.
* `docs/SERIAL_CAPTURE.md` — serial capture plan: source constraints
  (Apple debug UART on the DFU USB-C port with 1.2 V logic; m1n1 release
  proxy backdoor virtual UART over USB; U-Boot `stdout-path` rewrite;
  `serial@235200000`), capture options (m1n1 proxy tools including the
  upstream `proxyclient/tools/freebsd.py` research lead, `macvdmtool`/
  SuperSpeed cable, Central Scrutinizer/DIY USB-PD, QEMU PL011 baseline),
  and required approved-test capture procedure.
* Linked both plans from `README.md`, `docs/ROADMAP.md` Milestone 2,
  `docs/TESTING.md` §6 and `docs/INSTALLATION.md` §3.4.

## [Unreleased] — 2026-12-31 (Milestone 1: clean VM baseline qcow2 + raw)

### Added

* `scripts/build_vm_image.py` / `make clean-image` — boots a disposable
  overlay of the build disk (source disk untouched), removes `/usr/src`
  (1.7 GiB), `/usr/obj` (10 GiB), build logs and temp files, zeroes free
  blocks, and exports standalone sparse qcow2 and raw VM baselines under
  `build/vm/`.
* `scripts/vm_clean_test.py` / `make vm-clean-test` — snapshot boots both
  clean images under QEMU/HVF and verifies the locally built kernel SHA-256,
  absence of `/usr/src` and `/usr/obj`, `/root` contents and clean disk
  usage, ending with guest `poweroff`.
* Evidence: `tests/logs/vm-clean-image-2026-12-31.log`,
  `tests/logs/vm-clean-manifest.txt`, `tests/logs/vm-clean-qcow2-15.2.log`,
  `tests/logs/vm-clean-raw-15.2.log` (T18).

### Verified

* Clean VM baseline build + boot tests: **PASS** — qcow2 (2,886,008,832 bytes,
  sparse) and raw (40 GiB virtual, sparse ~3 GiB physical) both reach login,
  report kernel SHA-256 `402af02a…d50b3`, show `/usr/src`/`/usr/obj` absent
  (`CLEAN_OK`), 2.5 GiB used on 38 GiB root, and shut down cleanly.
  Caveat: this is a VM test/development baseline with a stale pkgbase DB,
  not a SiliconBSD Base installer and not an Apple boot artifact.

## [Unreleased] — 2026-12-31 (Milestone 2: boot-chain audit — GNU ld U-Boot + static validator)

### Added

* `scripts/validate-boot-artifacts.py` / `make check-boot` — host-only
  static validator (`L1`) for the assembled `boot.bin` and both RAM-root ESP
  images. It emulates m1n1's payload scanner: walks `m1n1.bin + 51 Apple DTBs
  + gzip(U-Boot)`, selects the DTB whose root compatible is `apple,j313`
  (`t8103-j313.dtb`, 70,043 bytes, model `Apple MacBook Air (M1, 2020)`),
  decompresses U-Boot, and enforces the m1n1 `load_kernel()` check
  `size <= image_size` plus ARM64 Image `ARMd` magic. It also verifies each
  ESP's protective MBR, primary/backup GPT headers and CRCs, single EFI
  System Partition at LBA 2048..262110, FAT32 contents (loader, kernel,
  RAM root, defaults, all 16 Lua files), `/boot/loader.conf` values
  (including variant `hw.fdt.console`), `/m1n1/boot.bin` presence/hash only
  in the Apple variant, and consistency with `native-bringup-manifest.txt`.
  Log: `tests/logs/boot-chain-static-2026-12-31.log` (T17).
* `tests/logs/uboot-gnu-ld-inspect-2026-12-31.log` — FreeBSD VM serial
  inspection of the GNU-ld-linked U-Boot ELF (`readelf` sections/symbols,
  GNU ld 2.44, `_kernel_size_le_lo32=0x11c110`, `__bss_start=0x9c110`,
  `__bss_end=0x9f4f0`).

### Fixed

* **U-Boot `ld.lld` link produced an image m1n1 cannot load.** The earlier
  695,136-byte `u-boot-nodtb.bin` (SHA-256 `6f2d94ad…61f2`) had its ARM64
  Image header `image_size=0x80000` (< file size `0xa9b60`); m1n1
  `payload.c:load_kernel()` asserts `size <= kernel->image_size`. FreeBSD
  `ld.lld` also mis-linked U-Boot's `.bss ADDR(.rela.dyn) (OVERLAY)` script
  (`.bss` at address 0, `__bss_start=0`). `scripts/uboot_vm_build.py` now
  installs `aarch64-none-elf-binutils` in the build VM, links with
  `LD=/usr/local/bin/aarch64-none-elf-ld` (GNU ld 2.44), and rejects any
  uploaded image whose `image_size < file size` or missing `ARMd` magic.
  `scripts/build-boot-bin.sh` performs the same header check on its
  U-Boot input.
* Rebuilt `u-boot-nodtb.bin` / `u-boot.bin`: 698,072 bytes, SHA-256
  `70b1abfa802e30962b607d42393e559c423e603965c7387f2299beb9fed4a2a9`,
  `image_size=0x11c110 >= 0xaa6d8`; GNU ld honoured the BSS overlay
  (`.bss` at `.rela.dyn` address `0x9c110`, `__bss_end=0x9f4f0`,
  `_end=0xaa6d8`). `u-boot.dtb` unchanged (52,320 bytes, SHA-256
  `1f608438…f9b4`).
* Rebuilt `boot.bin`: 9,604,294 bytes, SHA-256
  `8696e451e07296772e10f21164b6d0d58d50929c34ac5e8a58949684e0512e09`
  (51 DTBs + gzip(698,072 → 328,658 bytes) + m1n1 5,046,272 bytes).
  Rebuilt both host-side ESP images and refreshed
  `tests/logs/native-bringup-manifest.txt`: `root.img`
  `a0445664…548d` (hash varies with in-image timestamps),
  `esp-qemu-virt.img` `0f759b14…47a5`, `esp-apple-j313.img`
  `b59628ea…714e`.

### Verified

* GNU-ld U-Boot build in the FreeBSD 15.2 arm64 VM: **PASS** `rc=0`;
  artifacts, compile log and ELF inspection archived
  (`tests/logs/uboot-vm-build-2026-12-31.log`,
  `uboot-build-2026-12-31.log`, `uboot-gnu-ld-inspect-2026-12-31.log`).
  Compile/link and static validation only — U-Boot still not booted.
* `make check-boot`: **PASS** (T17) — payload scanner emulation selected
  `apple,j313`, U-Boot gzip/header checks passed, both ESP images passed
  GPT/FAT32/loader.conf/content checks, manifest hashes matched
  (`tests/logs/boot-chain-static-2026-12-31.log`).
* Re-ran `make vm-bringup` on the rebuilt `esp-qemu-virt.img`: **PASS**
  (`rc=0`, QEMU `virt` FDT-only boot through loader → kernel → `/dev/md0`
  root → `SILICONBSD_BRINGUP_READY` → `/rescue/sh`; `tests/logs/vm-bringup-15.2.log`).
  The Apple `esp-apple-j313.img` remains **host-side only, not booted or
  installed**; no Apple hardware or boot configuration was touched.

## [Unreleased] — 2026-12-31 (Milestone 2/4: vt(4) simplefb validated with synthetic framebuffer DT)

### Added

* `scripts/vm_simplefb_test.py` / `make vm-simplefb` — QEMU `virt` test of
  FreeBSD's upstream `vt_simplefb`: dumps a matching QEMU DTB, adds a
  synthetic `/chosen/framebuffer@70000000` node (compatible
  `apple,simple-framebuffer`, `simple-framebuffer`; 1280x800, stride 5120,
  format `x8r8g8b8`; `reg` 0x70000000+4 MiB) and a matching
  `/reserved-memory/framebuffer@70000000` `no-map` region — the shape m1n1
  `kboot.c:dt_set_fb()` produces — and boots a disposable disk copy with
  `-M virt,acpi=off -dtb <modified DTB>`.
* `docs/TESTING.md` T16 + transcript entry; duplicate `make check-dtb`
  paragraph removed; roadmap/README/hardware matrix/architecture updated.

### Verified

* `vt(4)`/simplefb attach in QEMU `virt` (**PASS**, T16): synthetic
  framebuffer properties confirmed with `fdtget`; loader reports
  `Using DTB provided by EFI at 0x47def000.`; kernel logs
  `VT(simplefb): resolution 1280x800`, creates `/dev/ttyv0` and
  `/dev/ttyv1`, keeps `ofwbus0` + PL011 `uart0` console, `acpi_count=0`,
  and no longer logs `VT: init without driver.`; guest powers off cleanly.
  **Synthetic QEMU `virt` DT only** — proves FreeBSD's simplefb probe/init
  path, not the Apple DCP/display framebuffer, m1n1's real fixup, or an
  Apple display.

## [Unreleased] — 2026-12-31 (Milestone 2: RAM-root ESP bring-up image validated in QEMU virt)

### Added

* `boot/freebsd/bringup/init.c` — static PID 1 for a RAM-root diagnostic
  environment: mounts `devfs`, attaches `/dev/console`, prints
  `SILICONBSD_BRINGUP_READY`, runs `/rescue/sh -i` on the console and
  restarts it; handles SIGUSR1/SIGUSR2/SIGINT to call
  `reboot(RB_HALT/RB_POWEROFF/RB_AUTOBOOT)` so guest `poweroff` works. Not
  a general `init(8)` (no `rc.d`, networking or other mounts).
* `boot/freebsd/bringup/build-rootfs.sh` — in-VM build of the 32 MiB UFS2
  RAM root with `cc -static`, `/rescue/rescue` + applet symlinks and
  `makefs -t ffs -o version=2 -B little`.
* `scripts/build_native_image.py` / `make native-image` — host-side
  orchestrator using two disposable VM snapshots: builds `root.img` in the
  official base VM, exports `/boot/defaults/loader.conf` and `/boot/lua`,
  downloads `/boot/kernel/kernel` (verified SHA-256 `402af02a…d50b3`) and
  `/boot/loader.efi` from the build VM, and assembles two 128 MiB GPT/FAT32
  ESP images with `mtools` and a Python GPT writer:
  `esp-qemu-virt.img` and `esp-apple-j313.img` (the latter also contains
  `/m1n1/boot.bin`, `hw.fdt.console="/soc/serial@235200000"`).
  Artifacts stay in git-ignored `build/native-bringup/`; small manifest at
  `tests/logs/native-bringup-manifest.txt`.
* `scripts/vm_bringup_test.py` / `make vm-bringup` — dumps a matching QEMU
  `virt` DTB, boots the QEMU ESP with `-M virt,acpi=off -dtb ...` (raw disk)
  and verifies EDK2 → `loader.efi` → locally built kernel → preloaded
  `md_image` `/boot/root.img` as `/dev/md0` (mounted read-only) → static
  init → `/rescue/sh`; checks FDT attach (`ofwbus0`, PL011 console, no
  `acpi0`), `kenv` values, `md0` preloaded line, shell commands and clean
  guest `poweroff`. Log: `tests/logs/vm-bringup-15.2.log`.
* `docs/INSTALLATION.md` rewritten for the current state: VM usage,
  RAM-root bring-up artifact/layout, what QEMU proves vs. does not prove,
  recovery prerequisites and staged physical bring-up plan (approval
  required); `docs/TESTING.md` T15 + reproduction/logs; `docs/ARCHITECTURE.md`
  §3.3; `docs/BUILDING.md` §7.1; `docs/ROADMAP.md`, `README.md`,
  `docs/HARDWARE_SUPPORT.md`, `boot/README.md` updated.

### Fixed

* `scripts/vm_serial.py`: added `disk_format` parameter for raw images and
  made `sendline()` return `send()`'s status.

### Verified

* RAM-root ESP bring-up in QEMU `virt` with a QEMU DTB and `acpi=off`
  (**PASS**, T15): loader reports `Using DTB provided by EFI at
  0x47def000.`; kernel attaches `ofwbus0`, GICv3 and PL011 `uart0` console
  with no ACPI; `md0: Preloaded image </boot/root.img>` (33,554,432 bytes);
  `Trying to mount root from ufs:/dev/md0 []...`; root mounted read-only;
  static init prints `SILICONBSD_BRINGUP_READY`; `/rescue/sh` runs
  `sysctl`, `kenv` (shows `hw.fdt.console="/pl011@9000000"`,
  `kern.cfg.order="fdt"`, `vfs.root.mountfrom="ufs:/dev/md0"`), `mount`,
  `df`, `ls`, `dmesg` and `echo userland-ok`; `poweroff` reaches clean
  shutdown (`Uptime: 17s`). Manifest records kernel `402af02a…d50b3`,
  `root.img` `a7ab6b4f…510e` (rebuilt after the init shutdown-handler
  change), `loader.efi` `2b8e2ce0…ae9e`, QEMU image `97355955…5b2f` and
  Apple image `53f5fd5a…689e`.
* **Not verified:** the Apple `esp-apple-j313.img` was assembled on the host
  only — it has not been booted in a VM or on a Mac, has not been installed
  to an ESP, and the m1n1/U-Boot chain, Apple DT handoff, Apple UART node,
  storage, display and input remain untested on hardware.

## [Unreleased] — 2026-12-31 (Milestone 2: FDT console override validated; handoff source audit)

### Added

* `scripts/vm_fdt_console_test.py` / `make vm-fdt-console` — simulates
  Asahi U-Boot `ft_board_setup()` rewriting `/chosen/stdout-path` from the
  UART to a non-serial node by editing a QEMU `virt` DTB
  (`/pl011@9000000` → `/pl031@9010000`); boots disposable disk copies with
  and without `hw.fdt.console="/pl011@9000000"` in `/boot/loader.conf`.
  Logs: `tests/logs/vm-fdt-console-15.2.log` (override PASS: kenv set,
  `ofwbus0` + PL011 `uart0` console, `acpi_count=0`) and
  `tests/logs/vm-fdt-console-negative-15.2.log` (no override: loader hands
  off DT, kernel emits no serial banner). QEMU `virt` only.
* `docs/ARCHITECTURE.md` §3.2 and `docs/RESEARCH.md` §5–6 — source-confirmed
  Apple handoff details: m1n1 jumps to payload at its own EL; U-Boot
  `ft_board_setup()` rewrite conditions; `apple_m1_defconfig` has no
  `CONFIG_GENERATE_ACPI_TABLE` (verified in `build/uboot/u-boot.cfg`), so
  `efi_install_fdt()` should expose the m1n1-provided FDT via EFI config
  table; m1n1 `dt_set_fb()` framebuffer/reserved-memory behavior; physical
  first-boot console/root-storage limitations.

### Verified

* `hw.fdt.console` override in QEMU `virt` with a rewritten `stdout-path`
  (**PASS**, T14 in `docs/TESTING.md`): override reaches kernel `kenv` and
  restores the PL011 UART console; negative control reaches loader DT
  handoff without kernel serial output. This proves FreeBSD console
  selection logic, not the Apple `/soc/serial@235200000` path or hardware.

## [Unreleased] — 2026-12-31 (Milestone 2: U-Boot built, boot.bin assembled)

### Added

* `scripts/check-apple-dtb.sh` / `make check-dtb` — static preflight of Apple
  DTBs for FreeBSD requirements (`preboot`/`ready` stages); validates serial
  alias/`stdout-path`, `/chosen` simple-framebuffer node, spin-table CPUs,
  memory, `no-map` reserved memory, AIC/pinctrl/watchdog. Preflight PASS on
  `t8103-j313.dtb`, synthetic ready PASS, negative check for U-Boot's
  `stdout-path=/chosen/framebuffer` rewrite; log
  `tests/logs/apple-dtb-preflight-2026-12-31.log`. Static check only.
* `scripts/vm_fdt_test.py` / `make vm-fdt` — QEMU `virt` FDT handoff test:
  dumps a matching QEMU DTB, configures a disposable copy of the FreeBSD
  15.2 base image, boots with `-M virt,acpi=off -dtb ...`, and verifies
  `Using DTB provided by EFI`, `ofwbus0`, `simplebus0`, GICv3, PL011 UART
  on `ofwbus0`, OFW PCI and zero ACPI devices.
* `tests/logs/vm-fdt-15.2.log` — captured serial log of the FDT boot test.
* `scripts/build-dtb-all.sh` / `make dtbs` — compile all 51 Apple Mac DTBs
  (`t6*`, `t81*`; old iPhone/T2 SoCs excluded) from the pinned Asahi Linux
  tree into `build/dt/apple/`.
* `tests/logs/uboot-vm-build-2026-12-31.log` +
  `tests/logs/uboot-build-2026-12-31.log` — U-Boot build record (FreeBSD VM
  facts, attempt/fix history, artifact hashes, complete compile log).
* `tests/logs/boot-bin-assembly-2026-12-31.log` +
  `tests/logs/boot-bin-manifest-2026-12-31.txt` — `boot.bin` inputs, hashes
  and manifest of all embedded Apple DTBs.

### Verified

* FreeBSD `loader.efi` + 15.2 arm64 `GENERIC` kernel FDT handoff in QEMU
  `virt` (**PASS**, `tests/logs/vm-fdt-15.2.log`): loader reported
  `Using DTB provided by EFI at ...`; kernel attached `ofwbus0` /
  `simplebus0`, `psci0`, `cpulist0`, GICv3, `generic_timer0`, PL011 `uart0`
  (console 115200), `pcib0` + `pci0: <OFW PCI bus>`, and virtio-net via
  OFW PCI; `acpi_count=0`. Test uses a QEMU-generated `virt` DTB, not an
  Apple DT. Findings: QEMU's DTB must match the `-smp`/`-m`/accelerator
  topology (mismatch makes EDK2 `FdtPciHostBridgeLib` assert); `-dtb` with
  ACPI enabled still leaves FreeBSD on ACPI, so `acpi=off` is required to
  exercise the EFI FDT table path.
* Source review of FreeBSD 15.2 `uart_bus_fdt.c`, `fdt_common.c`,
  `machdep.c` and Asahi U-Boot `b33034a` `arch/arm/mach-apple/board.c`
  found three Apple DT handoff details: (1) FreeBSD `simplefb` needs a direct
  `/chosen` child compatible with `simple-framebuffer` and enabled with
  `reg`/`width`/`height`/`stride`/`format`; (2) U-Boot `ft_board_setup()`
  can rewrite `/chosen/stdout-path` to `/chosen/framebuffer` when a keyboard
  is present and not under m1n1 (EL1) — FreeBSD then needs
  `hw.fdt.console="/soc/serial@235200000"` or an `fdt` fixup to keep the UART
  console; (3) FreeBSD excludes only `/reserved-memory` children with both
  `no-map` and `reg`, while non-`no-map` reservations rely on the EFI memory
  map. Not yet verified on hardware.
* Asahi U-Boot `b33034a` `apple_m1_defconfig` built in a FreeBSD
  15.2-RELEASE arm64 VM (**PASS** `rc=0`): `u-boot-nodtb.bin` /
  `u-boot.bin` 695,136 bytes SHA-256
  `6f2d94ad8e8407949d486becb791a886be90e5a67d889b3916f5f32e26c661f2`,
  `u-boot.dtb` 52,320 bytes SHA-256
  `1f60843880303d1cfa6555bf75fe0ba1cabed00800d1fb5b3531b5ddeda4f9b4`.
  Compile/link only — U-Boot has not been booted.
* `boot.bin` assembled with real U-Boot (`scripts/build-boot-bin.sh`):
  9,609,367 bytes SHA-256
  `4904c5bbc0bad8802318c6d4a2df769c06f4c75975f76637fc66e7b8ad21b8e3`;
  payload stream validated (m1n1 prefix + 51 DTBs + gzip round-trip).
  Host artifact only — not installed to an ESP/disk and not booted.

### Fixed

* `scripts/uboot_vm_build.py`: install `gmake swig pkgconf bison flex
  gnutls bash` in the VM; add `KCFLAGS=-idirafter\ /usr/include` for
  FreeBSD's `stdbool.h`; override `CLANG_FLAGS=--target=aarch64-linux-gnu`
  so clang uses its integrated assembler instead of missing
  `aarch64-linux-gnu-as`.
* `scripts/build-boot-bin.sh`: select Apple Mac DTBs (`t6*`/`t81*`) and
  require `t8103-j313.dtb` for the default DTB directory.

### Status

* Milestone 2 in progress: boot assets build deterministically, are
  structurally validated, and the FreeBSD `loader.efi`/kernel FDT attach
  path is validated in QEMU `virt` with a QEMU DTB. Next: Apple DT fixup
  and handoff details, then boot-chain documentation. Physical hardware
  testing still requires explicit user approval.

## [Unreleased] — 2026-12-31 (Milestone 1 complete: world + install + VM boot)

### Verified

* Clean `make -j4 buildworld` in the FreeBSD 15.2-RELEASE arm64 VM:
  **PASS** `rc=0`, make time 5527 s (~92 min), 293,267 log lines.
  `buildkernel`: make time 386 s (~401 s wall), 50,042 lines.
  Complete logs (11 MB / 74 MB) archived under git-ignored
  `build/vm/raw-logs/`; sizes and SHA-256 in
  `tests/logs/freebsd-15.2-build-logs-summary.txt`.
* `make installworld installkernel KERNCONF=GENERIC` in the disposable build
  VM: **PASS** `rc=0` with `ALLOW_PKGBASE_INSTALLWORLD=yes
  ALLOW_PKGBASE_INSTALLKERNEL=yes` (the official VM image is
  pkgbase-installed; first attempt was blocked by FreeBSD's safety check,
  documented in `vm-build-session-install.log`).  Kernel install took 9 s.
* Rebooted into the locally built kernel:
  `FreeBSD 15.2-RELEASE GENERIC`, `/boot/kernel/kernel` SHA-256
  `402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3`
  (19,073,968 bytes) equals `/usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel`
  (`vm-artifact-verify-15.2.log`).
* Snapshot boot of the installed build disk (`make vm-test`): **PASS**
  (`vm-test-15.2.log`).

### Fixed

* `scripts/freebsd_vm_build.py`: `--allow-pkgbase` flag for the disposable
  build VM; corrected object path `arm64.aarch64` in `collect_facts()`;
  post-reboot facts use `sysctl -n hw.model`/`hw.ncpu`/`uname -m`.
* `Makefile`: `install` passes `--allow-pkgbase`; `vm-test`/`vm-smoke` use
  `sysctl -n hw.model` instead of nonexistent `hw.model` command.
* `tests/logs/freebsd-15.2-build-facts.txt` rewritten from actual VM
  evidence after the auto-exported file missed the kernel hash fields.

### Status

* Milestone 1 acceptance criteria met (reproducible build env, unmodified
  kernel + world build, bootable qcow2 build VM image boots locally built
  FreeBSD, serial logs captured, docs+infra in Git).  Remaining optional:
  minimal clean image and raw export.
* Milestone 2 in progress: m1n1 + Apple DTBs built on host; U-Boot built
  in a FreeBSD VM (see entry above).

## [Unreleased] — 2026-12-30 (Milestone 1 clean rebuild + Milestone 2 host assets)

### Added

* `scripts/build-dtb.sh` — compile Apple board DTBs from Asahi Linux or FreeBSD
  DTS sources with the C preprocessor + dtc; verifies `/chosen/stdout-path`
  and `/chosen/framebuffer` compatibility. Built `t8103-j313.dtb` (MacBook
  Air M1 2020, board J313 / MacBookAir10,1) from both sources; hashes and
  details in `tests/logs/host-boot-assets-build-2026-12-30.log`.
* `scripts/uboot_vm_build.py` — build Asahi U-Boot (`apple_m1_defconfig`) in
  a fresh FreeBSD 15.2 arm64 VM from a pinned `git archive`; uploads
  `u-boot-nodtb.bin`, `u-boot.bin`, Apple DTBs and facts (not run yet).
* `tests/logs/vm-fsck-recovery-summary.log` and recovery/repair session logs
  documenting UFS corruption after host sleep and the clean-disk recovery.
* Host tooling documented in `docs/UPSTREAM.md`: gmake 4.4.1, SWIG 4.5.1,
  pkgconf 3.0.11, rustc/cargo 1.101.0 in local `build/toolchain/rust`,
  Rust target `aarch64-unknown-none-softfloat`, dtc notes.

### Verified

* m1n1 (`90426cc`) built on macOS host with Homebrew LLVM 23.1.6 + rustc
  1.101.0: `m1n1.bin` 5,046,272 bytes sha256
  `85bf608682fb0d1e59e87b91ababffecb27ad287bebcfe18894e3cd92dbeb68d`.
  Host build only; not booted on hardware.
* Asahi Linux `t8103-j313.dts` compiled to 70,043-byte DTB sha256
  `75c0fc721e8c987d67edf8176a05e8dceb4e8cc9221125ed9fc5a4ce4b8c525d`;
  FreeBSD 15.2 imported DTS compiled to 39,232-byte DTB sha256
  `ca9aeeb3c57105a27eb129c81e06a5e46c7a4a754a1dbf1da199ae4696aba75f`.
  Note: `t8103-j274` is Mac mini M1; MacBook Air M1 is `t8103-j313`
  (corrected across docs).
* Clean unmodified FreeBSD 15.2 arm64 `GENERIC` kernel build in VM: `rc=0`,
  ~401 s (previous run: ~432 s).
* QEMU `virt`/HVF host-sleep incident documented: UFS root fsck recovery,
  zero-byte `.depend.*` failure on resume, `/usr/obj` wiped and clean rebuild
  started 2026-12-30 under `caffeinate -dimsu`.

### Added (boot asset helpers, continued)

* `scripts/build-m1n1.sh` — reproducible host m1n1 build (local rustup
  toolchain + Homebrew LLVM), copies/hashes `m1n1.bin` to
  `build/boot-assets/`.
* `scripts/build-boot-bin.sh` — assemble and validate
  `m1n1.bin + Apple Silicon DTBs + gzip(u-boot-nodtb.bin)` -> `boot.bin`
  with manifest; tested with a synthetic U-Boot payload only.
* `Makefile` targets `m1n1`, `dtb`, `uboot-vm`, `boot-bin`;
  `docs/BUILDING.md` §7 documents the boot-asset workflow.

### Changed

* `scripts/fetch-upstream.sh` sparse checkout now also includes
  `include/dt-bindings` for the Asahi Linux tree.
* Board ID corrections for MacBook Air M1 (`j313`) in README/architecture/
  driver audit/hardware support/research/testing docs.

### Pending at that time (completed 2026-12-31 for world/install/vm-test)

* Clean `buildworld`, `installworld/installkernel` + reboot, log export and
  final `make vm-test`; U-Boot build in FreeBSD VM (still running).

## [Unreleased] — 2026-12-28 (Milestone 0–1)

### Added

* Project repository under `Project/` with `.gitignore`, BSD-2-Clause
  `LICENSE`, and untouched official logo `Branding/icon.png`.
* Documentation set:
  * `docs/RESEARCH.md` — primary-source research: host inventory, FreeBSD
    15.2/arm64 state, Asahi kernel/m1n1/U-Boot audit, boot chain, licensing,
    open questions.
  * `docs/DRIVER_AUDIT.md` — 23-row hardware/driver audit with FreeBSD
    baseline, Asahi reference, LinuxKPI feasibility and chosen approach.
  * `docs/ARCHITECTURE.md` — boot/driver/build architecture, editions,
    design decisions, risks.
  * `docs/ROADMAP.md` — Milestones 0–6 + future Desktop with checkboxes.
  * `docs/GPU_ROADMAP.md` — AGX GPU findings (Rust driver, ~20.5k lines),
    prerequisites, strategies and recommendation.
  * `docs/BUILDING.md` — reproducible build environment, checksums, QEMU
    command line, phase details, manual reproduction, troubleshooting.
  * `docs/TESTING.md` — test levels, Milestone 1 test matrix, log inventory,
    physical-hardware testing policy.
  * `docs/HARDWARE_SUPPORT.md` — per-hardware support matrix using the
    project status vocabulary.
  * `docs/INSTALLATION.md` — current VM usage and future MacBook Air M1
    installation design (not yet available).
  * `docs/UPSTREAM.md` — pinned upstream revisions, commits and licenses.
  * `docs/CHANGELOG.md` — this file.
* Host automation (macOS + QEMU/HVF, Python 3 stdlib only):
  * `scripts/vm_serial.py` — QEMU `virt`/EDK2/HVF serial console driver
    library + CLI (`--cmd`, snapshot mode, log capture).
  * `scripts/freebsd_vm_build.py` — resumable in-VM FreeBSD 15.2 build
    orchestrator with phases `source`, `kernel`, `world`, `install`,
    `export`; host HTTP server (127.0.0.1:8099) for `src.txz`, guest→host
    upload sink (10.0.2.2:8097) for logs/facts, SHA-256 verification.
  * `scripts/bootstrap.sh` — host prerequisite check and build layout.
  * `scripts/fetch-release.sh` — verified download of FreeBSD 15.2-RELEASE
    arm64 VM image and `src.txz`, base image decompression, 40 GiB build
    disk creation.
  * `scripts/fetch-upstream.sh` — pinned checkouts of m1n1, Asahi U-Boot,
    Asahi Linux (sparse), Asahi docs.
  * `Makefile` — `deps`, `fetch`, `upstream`, `build`, `install`, `export`,
    `vm-smoke`, `vm-test`, `status`, `clean-vm`, `clean`.
* Directory skeleton with README placeholders under `platform/`, `boot/`,
  `kernel/`, `drivers/`, `freebsd/`, `installer/`, `tests/`, `tools/`.

### Verified (VM only — no physical hardware testing)

* Official FreeBSD 15.2-RELEASE arm64 UFS VM image boots under QEMU 11.1.3
  `virt` + HVF + EDK2 to a login prompt; serial console captured
  (`tests/logs/vm-boot-15.2-smoke.log`, `vm-inspect-15.2.log`).
* First boot of the 40 GiB build disk grows the UFS root to 38 GiB; guest
  reaches host HTTP server and the internet (`vm-build-resize-check.log`).
* Guest fetches official `src.txz`, verifies SHA-256
  `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d`,
  extracts 120,808 entries (`vm-build-session.log`).
* Unmodified FreeBSD 15.2-RELEASE arm64 `GENERIC` kernel builds in the VM
  (`make -j4 buildkernel`, rc=0, ~432 s).
* Remaining world build / install / reboot verification results are recorded
  in `tests/logs/` and summarized in `docs/TESTING.md` §3.

### Fixed

* Background-job quoting bug in `scripts/freebsd_vm_build.py` that left the
  first source extraction waiting on stdin (evidence in
  `tests/logs/vm-debug-src.log`); now uses strict POSIX single-quoting,
  separate fetch/verify/extract steps, and `< /dev/null` redirection.
* `scripts/fetch-release.sh` verifies only the VM image variant actually
  downloaded, not every entry in the official `CHECKSUM.SHA256`.

### Notes

* The FreeBSD VM is a generic QEMU `virt` machine. `hw.model` inside the VM
  reflects QEMU's virtual CPU MIDR, not Apple hardware. None of the
  Apple-specific FreeBSD drivers have been exercised on a Mac.
* `src.txz` is verified against the release `MANIFEST` because
  `CHECKSUM.SHA256` for 15.2-RELEASE does not list it.
* ~~`simplefb`/`vt_simplefb` is not in arm64 `GENERIC` (needs
  `options vt_simplefb`)~~ **(corrected 2026-12-31)**:
  `sys/arm64/conf/std.dev` contains `device vt_simplefb` and arm64 `GENERIC`
  includes `std.dev`, so stock 15.2 `GENERIC` already has `vt_simplefb`.
  FreeBSD `loader.efi` obtains the DTB from the UEFI `FDT_TABLE_GUID`
  config table (verified from source and in QEMU `make vm-fdt`).
