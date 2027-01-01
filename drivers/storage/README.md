# drivers/storage/ — Apple ANS2 NVMe platform controller

Native FreeBSD storage drivers for Apple Silicon.  Built out-of-tree by
`scripts/build_drivers_vm.py` (`make vm-drivers`) together with
`drivers/soc/`.

```
drivers/storage/
├── Makefile                  bsd.subdir.mk wrapper (build all storage modules)
└── apple_ans/                ANS2 NVMe platform controller (apple_ans.ko)
    ├── apple_ans.c           attach, opt-in RTKit boot/reset and admin/identify probe, shmem callbacks, sysctls
    ├── apple_ans.h           NVMe/ANS register offsets, TCB layout and geometry
    ├── apple_ans_desc.h      pure boot/TCB/queue/NVMe command+identify helpers (unit-testable)
    └── Makefile
```

| Module | Hardware | Source | Status |
|---|---|---|---|
| `apple_ans` | `apple,t8103-nvme-ans2`, `apple,nvme-ans2` Apple ANS2 NVMe platform controller (T8103) | Independent BSD-2-Clause FreeBSD implementation written from documented hardware behaviour and the NVMe specification; GPL-2.0 Asahi `drivers/nvme/host/apple.c` and GPL-2.0+ U-Boot `drivers/nvme/nvme_apple.c` were consulted for register/bit/descriptor facts only (no code copied) | Compiles; Tested in VM (module load/unload only; fake-register/controller-model helper unit test); not hardware-tested |

## `apple_ans` (foundation + opt-in RTKit boot/reset and read-only admin/identify probe)

The driver matches enabled `apple,t8103-nvme-ans2` / `apple,nvme-ans2`
simple-bus nodes.  Its first version is deliberately conservative:

* **Attach (no register writes):**
  * powers the node's PMGR `power-domains` consumers with
    `apple_pmgr_power_on_consumer(dev)` (`ans` -> `ans2`, `apcie0` ->
    `apcie_st` on `t8103-j313`; domains are not powered off on detach and
    there is no refcounting);
  * maps the two `reg-names` windows `nvme` (minimum `0x40000`) and `ans`
    (`0x4000`);
  * allocates IRQ resource 0 (`RF_ACTIVE | RF_SHAREABLE`) without installing
    a handler — no interrupt is consumed or acknowledged yet;
  * resolves `apple,sart` via `apple_sart_from_phandle()` (ANS2 uses SART,
    not DART), validates `mboxes` via `apple_mbox_get(dev, 0)`, and acquires
    the single PMGR reset handle via `hwreset_get_by_ofw_idx(dev, node, 0)`
    (attach never asserts/deasserts it; only the opt-in boot path may);
  * registers sysctls under `dev.apple_ans.<unit>.*`: read-only
    `nvme_base`, `nvme_size`, `ans_base`, `ans_size`, `irq`, on-demand
    register reads `boot_status` (`0x1300`), `coproc_ctrl` (`0x44` inside
    the `ans` window), `nvme_cap` (NVMe CAP 64-bit, from
    `<dev/nvme/nvme.h>` `struct nvme_registers` offsets), `nvme_cc` and
    `nvme_csts` (read-only controller registers), `boot_result`,
    `last_boot_status`, `probe_result` and `last_cqe_status`, the ident
    fields `ctrl_cap`, `ctrl_vid`, `ctrl_ssvid`, `ctrl_nn`, `ctrl_sqes`,
    `ctrl_cqes`, `ctrl_serial`, `ctrl_model`, `ctrl_firmware`, `nsid`,
    `ns_nsze`, `ns_lba_size` and `ns_capacity`, plus the `boot` and
    `probe` opt-in actions.
* **RTKit shared-memory callbacks (used only by the opt-in boot path):**
  * `shmem_setup` rejects nonzero initial `iova` or zero `size`, allocates
    page-aligned/rounded coherent DMA memory (`BUS_DMA_COHERENT`,
    `BUS_DMA_ZERO`), loads it as one segment (`nsegs == 1`) and registers
    the resulting physical address/size in SART via
    `apple_sart_add_allowed_region()`; returns the physical address as the
    coprocessor `iova` and stores private busdma state in `bfr->private`;
  * `shmem_destroy` removes the SART region, unloads the DMA map, frees the
    coherent memory and destroys the tag (tag destroyed after memory free);
  * the callbacks are provided through `.shmem_setup`/`.shmem_destroy` in
    the ops table, but **no RTKit instance is created at attach**, so
    neither the mailbox IRQ/taskqueue nor any RTKit protocol message starts
    unless the opt-in boot action below is written explicitly.
* **Explicit opt-in RTKit boot/reset (`dev.apple_ans.<unit>.boot`):**
  * attach never triggers it; reading returns 1 while RTKit reports running,
    0 otherwise; writing exactly `1` triggers the path, any other value is
    rejected with `EINVAL`; `boot_result` records the last errno and
    `last_boot_status` the last observed boot status;
  * creates the RTKit instance lazily with `apple_rtkit_init()` (starting
    its mailbox receive interrupt/taskqueue);
  * refuses to recover a crashed RTKit (`EIO`, no known recovery without a
    reboot);
  * if RTKit reports running, performs the clean shutdown sequence first
    (`apple_rtkit_shutdown()`, then writes coprocessor `RUN` clear / `0` to
    `ans+0x44`);
  * if the coprocessor `RUN` bit is then clear: asserts the PMGR reset via
    `hwreset_assert()`, calls `apple_rtkit_reinit()` while reset is held,
    deasserts reset via `hwreset_deassert()`, sets `RUN` (`0x44` bit 4) and
    calls `apple_rtkit_boot()`;
  * if the CPU is already running while no RTKit instance is running (for
    example firmware left by an earlier boot stage), it uses
    `apple_rtkit_wake()` and does **not** assert reset underneath it;
  * polls `boot_status` (`0x1300`) every 1 ms up to 1000 ms for
    `0xde71ce55`, returning `ETIMEDOUT` with the last value on failure;
  * detach serializes against the sysctl, cleanly shuts down a running
    RTKit instance, clears `RUN`, and frees RTKit (invoking `shmem_destroy`
    and removing SART regions);
  * all of this is **unexecuted** in QEMU `virt` (no ANS2 node) and on
    hardware.
* **Explicit opt-in admin queue/controller init and read-only
  identify probe (`dev.apple_ans.<unit>.probe`):**
  * never triggered by attach; requires a running, non-crashed RTKit
    instance and boot status `0xde71ce55`, so `boot=1` must have succeeded
    first (`EAGAIN`/`EIO`/`ENODEV` otherwise); reading returns 1 after a
    successful probe and 0 otherwise; only `1` is accepted on write
    (`EINVAL` for other values); `probe_result` records the last errno and
    `last_cqe_status` the last completion status word;
  * refuses to touch a controller whose `CC.EN` is set or whose
    `CSTS.RDY` is already set (`EBUSY`); validates CAP `MPSMIN == 0` and
    that `MQES` can hold admin depth 2 (`ENOTSUP`);
  * allocates coherent, zeroed, page-aligned, single-segment busdma
    buffers for the admin SQ (depth 2 = 128 B, page-rounded), admin CQ
    (depth 2 = 32 B, page-rounded), the 64-slot `0x2000`-byte NVMMU TCB
    array and a 4096-byte identify buffer, registering each in SART via
    `apple_sart_add_allowed_region()`; removes and frees them on probe
    failure and on detach, and disables the controller (clear `CC.EN`,
    wait for `CSTS.RDY == 0`) before freeing;
  * programs the T8103 bring-up registers from the documented U-Boot/
    Linux register facts: clear `PRP_NULL_CHECK` in `UNKNOWN_CTRL`,
    `MODESEL=0` (U-Boot writes these; Linux does not), `LINEAR_SQ_CTRL=1`,
    `MAX_PEND_CMDS_CTRL=64 | (64 << 16)`, `NVMMU_NUM_TCBS=63`, `AQA` for
    depth 2 (`0x00010001`), 64-bit `ASQ`/`ACQ` bases, 64-bit
    `NVMMU_ASQ_TCB_BASE`, then `CC = EN | IOSQES=6 | IOCQES=4 | MPS=0`
    and polls `CSTS.RDY` with the fatal-status check (5 s timeout);
  * submits **read-only** Identify Controller (`CNS=1`, NSID 0), Identify
    Active Namespace List (`CNS=2`, NSID 0) and Identify Namespace
    (`CNS=0`, first active NSID) using the pure helpers: tag 0 (shared
    admin tag range), `apple_ans_queue_submit()` fills the SQE and NVMMU
    TCB, DMAs are synced, the doorbell is written at `LINEAR_ASQ_DB`
    (`0x2490c`), completions are polled every 100 us for up to 5 s via
    `apple_ans_cqe_take()`, TCBs are invalidated through
    `NVMMU_TCB_INVAL`/`NVMMU_TCB_STAT`, and the new CQ head is rung at
    `ACQ_DB` (`0x1004`); CID and NVMe status are checked and the identify
    buffer is synced (`PREREAD` before the command, `POSTREAD` after
    completion) for CPU read;
  * parses controller strings (`ctrl_serial`, `ctrl_model`,
    `ctrl_firmware`), VID/SSVID/NN/SQES/CQES and namespace NSID,
    `NSZE`, LBA size and byte capacity into read-only sysctls; no IO
    queue is created and no read/write disk command is submitted;
  * all of this is **unexecuted** in QEMU `virt` (no ANS2 node) and on
    hardware.
* **Deliberately not implemented:**
  * automatic RTKit init/boot at attach, reset assert/deassert at attach,
    or any register write at attach;
  * interrupt handler (admin completions are polled), IO queues
    (`CREATE/DELETE IO CQ/SQ` are built by helpers but never issued),
    NVMe read/write commands, namespaces/disk attachment or writable root,
    shutdown handler and suspend/resume;
  * queue/NVMMU/TCB paths outside the opt-in admin/identify probe; attach
    itself still writes no registers.

`apple_ans.h` records the T8103 register offsets, boot-status value, queue
geometry (admin depth 2, combined 64-tag space shared by admin and one IO
queue, 128-byte TCB at `0x80` pitch) and the TCB layout.  Each queue has a
64-slot NVMMU TCB array (`64 * 0x80 = 0x2000` bytes) and the zero-based
NVMMU count is 63; U-Boot instead allocates `0x4000` bytes per queue and
programs count 127, while the Linux driver and m1n1 tracer address 64 tags
at `0x80` pitch — this driver follows the 64-slot/`0x2000` layout and
records the discrepancy.  U-Boot's shorter TCB also names the DMA
permission bits in the opposite order (WRITE=bit0, READ=bit1); the header
follows the T8103 bit0=from-device/bit1=to-device definition for IO queue
work; no TCB has been programmed on hardware yet (the opt-in probe is
unexecuted).

`apple_ans_desc.h` contains pure, hardware-independent helpers:
the explicit RTKit boot/reset decision (`apple_ans_boot_status_ok()`,
`apple_ans_boot_needs_shutdown()`, `apple_ans_boot_action()` choosing
reset-with-clean-shutdown versus wake-without-reset); the TCB/queue and
NVMe path (T8103 setup values `LINEAR_SQ_CTRL`, `MAX_PEND_CMDS_CTRL`,
`NVMMU_NUM_TCBS`, `AQA`; NVMe `CC`/`CAP`/`CSTS` configuration and
capability decoding; completion-ring phase/head tracking; tag-to-TCB
lookup; `apple_ans_tcb_prepare()` with opcode 0, command-id/tag, length,
PRP1/PRP2 and DMA flags: 0 without PRP1, bit 1 to-device for host writes,
bit 0 from-device for host reads; `apple_ans_queue_submit()` validating
admin tags 0..1 versus IO tags 2..63 and forcing `cid`/TCB to the tag;
`apple_ans_cqe_take()` consuming a pending completion and returning the
new CQ head); and the NVMe admin/identify subset (64-byte SQE and 16-byte
CQE structs with static offset asserts, `apple_ans_sqe_init_identify()`,
create/delete IO CQ/SQ builders, TCB length mirroring `cdw12[15:0]`,
host-write opcode classification, one-/two-page `apple_ans_prp_simple()`
PRP builder, minimal Identify Controller/Namespace structures with
offset asserts, `apple_ans_copy_id_string()` NUL/space trimming, namespace
LBA-size/capacity parsing, `apple_ans_active_ns_first()` active namespace
list selection, and CQE status decoding with an acquire fence after the
phase-bit check).  The boot decision
helpers drive the opt-in boot path, and the queue/NVMe helpers drive the
opt-in admin/identify probe (T8103 setup values, CC/CAP/CSTS checks, SQE
builders, queue submit, PRP pair, identify parsing and CQE take/status).
The device/queue/NVMMU paths are still unexecuted on hardware; all helpers
are exercised by the userland unit test below.

### Prerequisites and load order

FreeBSD has no deferred probe, so the provider modules must be loaded in
this order before `apple_ans` (and unloaded in reverse):

```
apple_pmgr, apple_sart, apple_mailbox, apple_rtkit, apple_ans
```

`MODULE_DEPEND` declarations pull in `apple_pmgr`, `apple_sart`,
`apple_mailbox` and `apple_rtkit`.  On `t8103-j313` the DT order already
places the mailbox and SART siblings before the ANS2 node, but the drivers
still require attached providers.

### Testing and evidence

* `make check-ans` (`scripts/audit_ans_dtb.py`) — static host-side audit of
  `build/dt/t8103-j313.dtb` (T32, `tests/logs/ans-dtb-audit-2027-01-01.log`).
  Verifies one enabled `/soc/nvme@27bcc0000` node, both `nvme`/`ans`
  windows, one IRQ specifier, SART phandle `0xa4` -> `/soc/iommu@27bc50000`
  (not DART), mailbox phandle `0xa3` -> `/soc/mbox@277408000`, PMGR domains
  `ans` (`ans2`) and `apcie0` (`apcie_st`), PMGR reset phandle `0x79`, and
  reports DT order.  Static DTB check only.
* `make vm-drivers` — builds all `drivers/` modules with the kernel's
  `-Werror` flags and `kldload`/`kldunload`s them in dependency order in a
  QEMU `virt` snapshot (T33,
  `tests/logs/drivers-vm-build-ans-2027-01-01.log`).  `apple_ans.ko`
  (32,728 bytes, SHA-256 `ebc54ee0…8543`) loads as `simplebus/apple_ans`
  (id=6) and unloads cleanly.  **Compile + module registration/load/unload
  only:** QEMU `virt` has no ANS2/PMGR/SART/mailbox nodes, so probe/attach,
  PMGR power-on, MMIO mapping, IRQ allocation, SART/mailbox/reset lookup,
  the busdma/SART shmem callbacks, the opt-in RTKit boot/reset path and the
  opt-in admin queue/identify probe (controller MMIO writes, DMA/SART
  buffers, queue submission, doorbells, NVMMU invalidation) are unexecuted;
  no Apple hardware was touched and no disk/namespace exists.
* `make vm-ans-unit` (`scripts/ans_desc_test_vm.py`) — compiles
  `apple_ans.h` + `apple_ans_desc.h` + `tests/unit/ans_desc_test.c` in the
  FreeBSD 15.2 build VM and runs the userland unit test against a fake NVMe
  register block, fake TCB arrays, simulated completion rings and a small
  fake admin-queue controller model (T34,
  `tests/logs/ans-desc-unit-2027-01-01.log`, source archive SHA-256
  `7ea7c3cb…2474`): 1328 checks pass for boot
  status/action decisions (clean-shutdown-before-reset, reset vs wake),
  register setup values, TCB layout/clearing/DMA flags, per-tag/per-queue
  isolation, admin/IO tag ranges, 64-tag bounds, admin depth-2 and IO
  depth-64 completion phase wrap, NVMMU invalidation, NVMe CC/CAP/CSTS
  helpers, SQE builders and PRP pairs, identify string/namespace parsing,
  active namespace list selection, and a simulated controller
  enable/admin-queue sequence (Identify
  Controller, Identify Namespace, create CQ/SQ, delete SQ/CQ, error
  completion) with CQ doorbell and TCB invalidation.  **Unit test with
  fake registers only** — no Apple MMIO, `bus_space`, busdma, SART, IRQ or
  hardware path executed.

### Next steps

1. ~~VM unit harness for TCB/queue and NVMe admin/identify helper
   construction with a fake register window and small fake controller
   model (L3, no hardware).~~ Done (T34).
2. ~~Explicit RTKit boot/reset path (clean shutdown before reset, PMGR
   reset assert/reinit/deassert, coprocessor `RUN`, boot-status polling),
   behind explicit opt-in.~~ Implemented in code (write 1 to
   `dev.apple_ans.<unit>.boot`); **unexecuted in VM and on hardware**.
3. Validate the opt-in RTKit boot/reset path on physical M1 with user
   approval and serial capture (read-only, no disk writes).
4. ~~Admin queue/controller init and read-only identify/namespace probe in
   `apple_ans.c` using the pure helpers.~~ Implemented behind the explicit
   opt-in `dev.apple_ans.<unit>.probe=1` write (requires `boot=1`); **not
   executed in VM or on hardware**.  Next: validate the opt-in RTKit boot
   and read-only admin/identify probe on physical M1 with user approval,
   then IO queue creation, NVMMU TCB IO submission, interrupt handling,
   disk attachment and writable root.
