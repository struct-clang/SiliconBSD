# drivers/storage/ — Apple ANS2 NVMe platform controller

Native FreeBSD storage drivers for Apple Silicon.  Built out-of-tree by
`scripts/build_drivers_vm.py` (`make vm-drivers`) together with
`drivers/soc/`.

```
drivers/storage/
├── Makefile                  bsd.subdir.mk wrapper (build all storage modules)
└── apple_ans/                ANS2 NVMe platform controller (apple_ans.ko)
    ├── apple_ans.c           attach, opt-in RTKit boot/reset, shmem callbacks, sysctls
    ├── apple_ans.h           NVMe/ANS register offsets, TCB layout and geometry
    ├── apple_ans_desc.h      pure boot/TCB/queue/NVMe command+identify helpers (unit-testable)
    └── Makefile
```

| Module | Hardware | Source | Status |
|---|---|---|---|
| `apple_ans` | `apple,t8103-nvme-ans2`, `apple,nvme-ans2` Apple ANS2 NVMe platform controller (T8103) | Independent BSD-2-Clause FreeBSD implementation written from documented hardware behaviour and the NVMe specification; GPL-2.0 Asahi `drivers/nvme/host/apple.c` and GPL-2.0+ U-Boot `drivers/nvme/nvme_apple.c` were consulted for register/bit/descriptor facts only (no code copied) | Compiles; Tested in VM (module load/unload only; fake-register/controller-model helper unit test); not hardware-tested |

## `apple_ans` (foundation + opt-in RTKit boot/reset)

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
    the `ans` window) and `nvme_cap` (NVMe CAP 64-bit, from
    `<dev/nvme/nvme.h>` `struct nvme_registers` offsets), `boot_result`
    and `last_boot_status`, plus the `boot` opt-in action.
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
* **Deliberately not implemented:**
  * automatic RTKit init/boot at attach, reset assert/deassert at attach,
    or any register write at attach;
  * NVMe queue/NVMMU setup: no writes to `LINEAR_SQ_CTRL` (`0x24908`),
    `MAX_PEND_CMDS_CTRL` (`0x1210`), `MODESEL` (`0x1304`), `UNKNOWN_CTRL`
    (`0x24008`), linear doorbells (`0x2490c`/`0x24910`), NVMMU registers
    (`0x28100`..`0x28120`) or NVMe CC/AQA/ASQ/ACQ;
  * queue allocation, NVMMU TCB programming, NVMe admin/IO command
    submission, interrupt handler, namespaces/disk attachment, shutdown
    handler.

`apple_ans.h` records the T8103 register offsets, boot-status value, queue
geometry (admin depth 2, combined 64-tag space shared by admin and one IO
queue, 128-byte TCB at `0x80` pitch) and the TCB layout.  Each queue has a
64-slot NVMMU TCB array (`64 * 0x80 = 0x2000` bytes) and the zero-based
NVMMU count is 63; U-Boot instead allocates `0x4000` bytes per queue and
programs count 127, while the Linux driver and m1n1 tracer address 64 tags
at `0x80` pitch — this driver follows the 64-slot/`0x2000` layout and
records the discrepancy.  U-Boot's shorter TCB also names the DMA
permission bits in the opposite order (WRITE=bit0, READ=bit1); the header
follows the T8103 bit0=from-device/bit1=to-device definition for future
queue work and no TCB is programmed on hardware yet.

`apple_ans_desc.h` contains pure, hardware-independent helpers:
the explicit RTKit boot/reset decision (`apple_ans_boot_status_ok()`,
`apple_ans_boot_needs_shutdown()`, `apple_ans_boot_action()` choosing
reset-with-clean-shutdown versus wake-without-reset); the planned queue
path (T8103 setup values `LINEAR_SQ_CTRL`, `MAX_PEND_CMDS_CTRL`,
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
LBA-size/capacity parsing, and CQE status decoding).  The boot decision
helpers are used by the opt-in boot path; the queue and NVMe helpers are
**not** wired into any hardware path yet.  All are exercised by the
userland unit test below.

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
  (24,448 bytes, SHA-256 `3523b61d…4e40`) loads as `simplebus/apple_ans`
  (id=6) and unloads cleanly.  **Compile + module registration/load/unload
  only:** QEMU `virt` has no ANS2/PMGR/SART/mailbox nodes, so probe/attach,
  PMGR power-on, MMIO mapping, IRQ allocation, SART/mailbox/reset lookup,
  the busdma/SART shmem callbacks and the opt-in RTKit boot/reset path are
  unexecuted; no Apple hardware was touched and no disk/namespace exists.
* `make vm-ans-unit` (`scripts/ans_desc_test_vm.py`) — compiles
  `apple_ans.h` + `apple_ans_desc.h` + `tests/unit/ans_desc_test.c` in the
  FreeBSD 15.2 build VM and runs the userland unit test against a fake NVMe
  register block, fake TCB arrays, simulated completion rings and a small
  fake admin-queue controller model (T34,
  `tests/logs/ans-desc-unit-2027-01-01.log`): 1323 checks pass for boot
  status/action decisions (clean-shutdown-before-reset, reset vs wake),
  register setup values, TCB layout/clearing/DMA flags, per-tag/per-queue
  isolation, admin/IO tag ranges, 64-tag bounds, admin depth-2 and IO
  depth-64 completion phase wrap, NVMMU invalidation, NVMe CC/CAP/CSTS
  helpers, SQE builders and PRP pairs, identify string/namespace parsing,
  and a simulated controller enable/admin-queue sequence (Identify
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
4. Admin queue/controller init and read-only identify/namespace probe in
   `apple_ans.c` (pure helpers and fake-controller model done; driver path
   not wired yet), then IO queue, NVMMU TCB submission, interrupt handling,
   and only later disk attachment and writable root.
