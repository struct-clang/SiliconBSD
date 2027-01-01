# drivers/storage/ — Apple ANS2 NVMe platform controller

Native FreeBSD storage drivers for Apple Silicon.  Built out-of-tree by
`scripts/build_drivers_vm.py` (`make vm-drivers`) together with
`drivers/soc/`.

```
drivers/storage/
├── Makefile                  bsd.subdir.mk wrapper (build all storage modules)
└── apple_ans/                ANS2 NVMe platform controller (apple_ans.ko)
    ├── apple_ans.c           conservative attach, RTKit shmem callbacks, sysctls
    ├── apple_ans.h           register offsets, TCB layout and geometry
    ├── apple_ans_desc.h      pure TCB/queue descriptor helpers (unit-testable)
    └── Makefile
```

| Module | Hardware | Source | Status |
|---|---|---|---|
| `apple_ans` | `apple,t8103-nvme-ans2`, `apple,nvme-ans2` Apple ANS2 NVMe platform controller (T8103) | Independent BSD-2-Clause FreeBSD implementation written from documented hardware behaviour and the NVMe specification; GPL-2.0 Asahi `drivers/nvme/host/apple.c` and GPL-2.0+ U-Boot `drivers/nvme/nvme_apple.c` were consulted for register/bit/descriptor facts only (no code copied) | Compiles; Tested in VM (module load/unload only); not hardware-tested |

## `apple_ans` (initial foundation)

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
    (acquired only, never asserted or deasserted);
  * registers read-only sysctls under `dev.apple_ans.<unit>.*`:
    `nvme_base`, `nvme_size`, `ans_base`, `ans_size`, `irq`, and on-demand
    register reads `boot_status` (`0x1300`), `coproc_ctrl` (`0x44` inside
    the `ans` window) and `nvme_cap` (NVMe CAP 64-bit, from
    `<dev/nvme/nvme.h>` `struct nvme_registers` offsets).
* **RTKit shared-memory callbacks (prepared, not invoked yet):**
  * `shmem_setup` rejects nonzero initial `iova` or zero `size`, allocates
    page-aligned/rounded coherent DMA memory (`BUS_DMA_COHERENT`,
    `BUS_DMA_ZERO`), loads it as one segment (`nsegs == 1`) and registers
    the resulting physical address/size in SART via
    `apple_sart_add_allowed_region()`; returns the physical address as the
    coprocessor `iova` and stores private busdma state in `bfr->private`;
  * `shmem_destroy` removes the SART region, unloads the DMA map, frees the
    coherent memory and destroys the tag (tag destroyed after memory free);
  * the callbacks are provided through `.shmem_setup`/`.shmem_destroy` in
    the ops table, but **no RTKit instance is created** in this version, so
    neither the mailbox IRQ/taskqueue nor any RTKit protocol message is
    started.
* **Deliberately not implemented:**
  * `apple_rtkit_init()`, `apple_rtkit_boot()`, `apple_rtkit_wake()`,
    `apple_rtkit_shutdown()` and reset assert/deassert;
  * any write to ANS/ASC or NVMe registers, including coprocessor `RUN`
    (`0x44` bit 4), boot status polling (`0x1300 == 0xde71ce55`),
    `MAX_PEND_CMDS_CTRL` (`0x1210`), `MODESEL` (`0x1304`),
    `UNKNOWN_CTRL` (`0x24008`), linear SQ/NVMMU registers (`0x24908`,
    `0x28100`..`0x28120`);
  * queue allocation, NVMMU TCB programming, NVMe admin/IO command
    submission, interrupt handling, namespaces/disk attachment, shutdown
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

`apple_ans_desc.h` contains pure, hardware-independent helpers for the
planned queue path: T8103 setup values (`LINEAR_SQ_CTRL`,
`MAX_PEND_CMDS_CTRL`, `NVMMU_NUM_TCBS`, `AQA`), completion-ring phase/head
tracking, tag-to-TCB lookup and `apple_ans_tcb_prepare()` (opcode 0,
command-id/tag, length, PRP1/PRP2 and DMA flags: 0 without PRP1, bit 1
to-device for host writes, bit 0 from-device for host reads).  These
helpers are **not** called by the hardware attach path yet; they are
exercised only by the userland unit test below.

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
  (19,432 bytes, SHA-256 `9a9c2572…410e`) loads as `simplebus/apple_ans`
  (id=6) and unloads cleanly.  **Compile + module registration/load/unload
  only:** QEMU `virt` has no ANS2/PMGR/SART/mailbox nodes, so probe/attach,
  PMGR power-on, MMIO mapping, IRQ allocation, SART/mailbox/reset lookup and
  the busdma/SART shmem callbacks are unexecuted; no Apple hardware was
  touched and no disk/namespace exists.
* `make vm-ans-unit` (`scripts/ans_desc_test_vm.py`) — compiles
  `apple_ans.h` + `apple_ans_desc.h` + `tests/unit/ans_desc_test.c` in the
  FreeBSD 15.2 build VM and runs the userland unit test against a fake NVMe
  register block, fake TCB arrays and simulated completion rings (T34,
  `tests/logs/ans-desc-unit-2027-01-01.log`): 871 checks pass for register
  setup values, TCB layout/clearing/DMA flags, per-tag/per-queue isolation,
  64-tag bounds, admin depth-2 and IO depth-64 completion phase wrap and
  NVMMU invalidation.  **Unit test with fake registers only** — no Apple
  MMIO, `bus_space`, busdma, SART, IRQ or hardware path executed.

### Next steps

1. ~~VM unit harness for queue/TCB descriptor construction with a fake
   register window (L3, no hardware).~~ Done (T34).
2. Explicit RTKit boot/reset path (clean shutdown before reset, PMGR reset
   assert/reinit/deassert, coprocessor `RUN`, boot-status polling), keeping
   writes behind explicit opt-in until validated.
3. Admin queue, IO queue, NVMMU TCB submission and interrupt handling,
   then read-only identify/namespace probe, and only later disk attachment
   and writable root.
