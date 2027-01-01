# drivers/soc/ — Apple SoC shared cores

Native FreeBSD kernel modules for Apple Silicon SoC infrastructure.  These
are built out-of-tree against the FreeBSD 15.2 source tree with
`scripts/build_drivers_vm.py` (`make vm-drivers`) and remain separate from
the stock FreeBSD `GENERIC` kernel until they are tested on hardware.

The sibling `drivers/storage/` directory contains the `apple_ans` ANS2
consumer that uses SART, mailbox, RTKit shmem and PMGR helpers (its README
is `drivers/storage/README.md`).

Layout:

```
drivers/soc/
├── Makefile                  bsd.subdir.mk wrapper (build all modules)
├── apple_sart/               DMA address filter (apple_sart.ko)
├── apple_mailbox/            ASC/M3 coprocessor mailbox (apple_mailbox.ko)
├── apple_rtkit/              RTKit coprocessor IPC core (apple_rtkit.ko)
├── apple_pmgr/               PMGR power-state/reset controller (apple_pmgr.ko)
├── apple_dart/               DART IOMMU foundation (apple_dart.ko)
├── apple_smc/                SMC core key protocol (apple_smc.ko)
└── apple_smc_hwmon/          SMC read-only hwmon sensor cell (apple_smc_hwmon.ko)
```

| Module | Hardware | Source | Status |
|---|---|---|---|
| `apple_sart` | `apple,t8015-sart`, `apple,t8103-sart`, `apple,t6000-sart` DMA address filter | Port of Asahi Linux `drivers/soc/apple/sart.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_mailbox` | `apple,asc-mailbox-v4`, `apple,t8015-asc-mailbox`, `apple,m3-mailbox-v2` 64+32-bit FIFO mailbox | Port of Asahi Linux `drivers/soc/apple/mailbox.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_rtkit` | RTKit IPC core on top of `apple_mailbox` (ANS2, DCP, ACIO, SEP) | Port of Asahi Linux `drivers/soc/apple/rtkit.c` + `rtkit-internal.h` + `rtkit-crashlog.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_pmgr` | `apple,t8103-pmgr-pwrstate`, `apple,pmgr-pwrstate` power-state/reset registers inside the PMGR syscon/simple-mfd block | Port of Asahi Linux `drivers/pmdomain/apple/pmgr-pwrstate.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_dart` | `apple,t8103-dart`, `apple,t8103-usb4-dart`, `apple,t6000-dart`, `apple,t8110-dart` DART IOMMU (bypass/disable foundation only, no page tables yet) | Independent FreeBSD reimplementation from the hardware register interface documented by Asahi `drivers/iommu/apple-dart.c` (GPL-2.0-only; no code copied) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_smc` | `apple,t8103-smc`, `apple,smc` SMC core over RTKit/ASC mailbox; SRAM shared memory; key read/write/info/enumeration; `ofw_bus` child cells | Port of Asahi `drivers/mfd/macsmc.c` + `include/linux/mfd/macsmc.h` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; child bus instantiates DT children, only hwmon cell has a driver (RTC/reboot/GPIO cells not implemented); not hardware-tested |
| `apple_smc_hwmon` | `apple,smc-hwmon` SMC sensor child cell: DT sensors become read-only `dev.apple_smc_hwmon.<unit>.*` sysctl nodes (temp/voltage/current/power/fan) | Port of Asahi `drivers/hwmon/macsmc-hwmon.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; no fan control writes (upstream `fan_control` not ported); no SMC node in VM so attach/sensor sysctls unexecuted; not hardware-tested |

## `apple_sart`

`apple_sart` powers on the PMGR power domain(s) listed in its DT node's
`power-domains` property (the SART sits in `ps_ans2` on T8103) during attach
by calling `apple_pmgr_power_on_consumer(dev)`; `MODULE_DEPEND(apple_sart,
apple_pmgr, 1, 1, 1)` makes `kldload apple_sart` pull in `apple_pmgr`.  There
is no runtime PM/refcounting.  Domains are not powered off on detach because
they may be shared (for example with the ANS2 mailbox), and the attach-time
power-on path is **unexecuted** in QEMU `virt` (no SART or PMGR node).  The VM
build/load test does not exercise hardware registers.

API: `apple_sart.h` (`apple_sart_add_allowed_region`,
`apple_sart_remove_allowed_region`, `apple_sart_from_phandle`).
Consumers resolve the `apple,sart = <&sart>` phandle with
`apple_sart_from_phandle()` and must depend on the `apple_sart` module.
The ANS2 driver (`drivers/storage/apple_ans/`) resolves the
`apple,sart` phandle and wires `apple_sart_add_allowed_region()` /
`apple_sart_remove_allowed_region()` into its RTKit shared-memory
callbacks and its opt-in admin/identify probe's DMA buffers; neither path
has executed because no RTKit instance is created at attach, and the
opt-in `dev.apple_ans.<unit>.boot=1` and `probe=1` paths have not been run
in QEMU `virt` or on hardware.

## `apple_mailbox`

`apple_mailbox` is a native FreeBSD port of the Asahi mailbox driver.  It
implements the SART-independent mailbox FIFO protocol: 96-bit messages
(`msg0` 64-bit, `msg1` 32-bit), ASC / T8015 / M3 register layouts,
receive FIFO draining through the `recv-not-empty` interrupt (ITHREAD), and
transmit with a 500 ms polled timeout on the A2I `full` bit.

FreeBSD port adaptations and caveats:

* No runtime PM / `device_link` / generic mailbox framework.  Attach powers
  on any PMGR power domain(s) listed in the mailbox node's own
  `power-domains` property via `apple_pmgr_power_on_consumer(dev)`
  (`MODULE_DEPEND(apple_mailbox, apple_pmgr, 1, 1, 1)`); domains are not
  powered off on detach (no refcounting; domains may be shared).  This
  attach-time power-on path is **unexecuted** in QEMU `virt` (no mailbox or
  PMGR node); domains belonging to a separate consumer device (e.g. the
  ANS2 node's `ans`/`apcie0` domains) remain that consumer's responsibility.
  `apple_mbox_start()` still does not itself touch PMGR.
* Only the `recv-not-empty` interrupt is requested and (for M3) unmasked at
  the mailbox level.  The level-triggered `send-empty` interrupt is not
  used because FreeBSD has no public per-IRQ disable/enable API; TX FIFO
  readiness is polled instead.  This is a behavioral difference from the
  Linux driver and has not been validated on hardware.
* Receive callback (`apple_mbox_set_rx`) runs in the interrupt ithread (or
  from `apple_mbox_poll()`) with the receive spin mutex **not** held; it
  must not sleep and may queue work.  `apple_mbox_drain()` reads the FIFO in
  batches of up to 8 messages and invokes callbacks after unlocking the spin
  mutex, so consumers such as `apple_rtkit` can enqueue taskqueue work
  safely.
* `apple_mbox_start()`/`apple_mbox_stop()` install/teardown the IRQ handler;
  they are not serialized against concurrent callers yet.
* No hardware probe/attach/register/IRQ path has run: QEMU `virt` has no
  `apple,asc-mailbox*` node.  Only compile + `kldload`/`kldunload` is
  covered by T19/T20, T22 and the combined T24 log
  (`tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`).

API: `apple_mailbox.h` (`apple_mbox_get`, `apple_mbox_get_byname`,
`apple_mbox_set_rx`, `apple_mbox_start`, `apple_mbox_stop`,
`apple_mbox_poll`, `apple_mbox_send`).  Consumers resolve `mboxes` /
`mbox-names` phandles from their own DT node and must depend on the
`apple_mailbox` module.

## `apple_rtkit`

`apple_rtkit` is the native FreeBSD port of the Asahi Linux RTKit IPC core
(`rtkit.c`, `rtkit-internal.h`, `rtkit-crashlog.c`) under the MIT option.
RTKit is the management protocol spoken over an Apple mailbox by
coprocessors (ANS2, DCP, ACIO, SEP, SMC variants): endpoint discovery and
startup, power-state transitions (quiesce/wake/shutdown/poweroff/idle),
syslog/iOS-log/crashlog endpoints, and consumer endpoints at `0x20..0xff`.

Public API (`apple_rtkit.h`): `apple_rtkit_init`, `apple_rtkit_free`,
`apple_rtkit_reinit`, `apple_rtkit_boot`, `apple_rtkit_quiesce`,
`apple_rtkit_wake`, `apple_rtkit_shutdown`, `apple_rtkit_poweroff`,
`apple_rtkit_idle`, `apple_rtkit_is_running`, `apple_rtkit_is_crashed`,
`apple_rtkit_start_ep`, `apple_rtkit_send_message`, `apple_rtkit_poll`,
`apple_rtkit_has_endpoint`, plus `struct apple_rtkit_ops` callbacks
(`crashed`, `recv_message`, `recv_message_early`, `shmem_setup`,
`shmem_destroy`) and `struct apple_rtkit_shmem`.

FreeBSD port adaptations and caveats:

* Ordered RX workqueue -> a single-thread FreeBSD taskqueue (`rx_task`
  embedded in the instance); per-message nodes are queued on a spin-locked
  FIFO and freed by the task or by `apple_rtkit_rx_flush()` after the
  mailbox is stopped and drained.
* Completion waits use `mutex`/`condvar` with a 1000 ms timeout
  (`ETIMEDOUT`); upstream's 1000 ms timeout is preserved.
* No `dma_alloc_coherent()` fallback: `ops->shmem_setup` is **required**
  for any coprocessor buffer request (the module logs `failed buffer
  request` and resets the request otherwise).  `iomem` is a `bus_space`
  mapping (`iomem_tag`/`iomem_handle`), not a pointer.
* Errors are positive FreeBSD `errno` values; `apple_rtkit_send_message()`
  drops the unused Linux `completion` parameter (the mailbox send is
  synchronous).  No `devm_*` helpers: call `apple_rtkit_free()`.
* No own PMGR power-domain or reset handling: `apple_rtkit` is a library
  bound to a consumer driver, so the consumer must power up the
  coprocessor's domains (e.g. with `apple_pmgr_power_on_consumer()`) before
  `apple_rtkit_init()`/`wake()`.  (`apple_mailbox` attach only powers domains
  declared on the mailbox node itself.)
* `rtkit-helper` (SRAM/DMA `apple,rtk-helper-asc4`) is **not** ported.
  The SMC core driver (`apple_smc`) is the first consumer wired to this
  core; the ANS2 driver in `drivers/storage/apple_ans/` provides the RTKit
  ops (`shmem_setup`/`shmem_destroy`) and an **opt-in** boot/reset path
  that calls `apple_rtkit_init()`/`reinit()`/`boot()`/`wake()`/`shutdown()`
  only after an explicit write to `dev.apple_ans.<unit>.boot` (never at
  attach; unexecuted in VM/hardware), plus an **opt-in** read-only
  admin/identify probe (`dev.apple_ans.<unit>.probe`) that requires a
  running non-crashed RTKit instance and boot status OK (unexecuted).
  DCP and ACIO consumers do not exist.
* Only compile + `kldload`/`kldunload` are tested in QEMU `virt` (T22, log
  `tests/logs/drivers-vm-build-rtkit-2026-12-31.log`).  There is no RTKit
  mailbox node in QEMU `virt`, so management messages, completions,
  endpoints, syslog/crashlog, buffer requests and crash handling have never
  executed; not hardware-tested.  `apple_rtkit` is a library module and has
  `MODULE_DEPEND(apple_rtkit, apple_mailbox, 1, 1, 1)`.


## `apple_pmgr`

`apple_pmgr` is the native FreeBSD port of the Asahi Linux PMGR device
power-state/reset driver (`drivers/pmdomain/apple/pmgr-pwrstate.c`) under the
MIT license option. Each DT node compatible with
`apple,t8103-pmgr-pwrstate` or `apple,pmgr-pwrstate` describes one 32-bit
register inside the parent PMGR `syscon`/`simple-mfd` block. On the target
`t8103-j313` DTB there are 140 such nodes; 74 declare one or more parent
domains via `power-domains` (up to four), 31 are `apple,always-on`, 3 are
`apple,force-disable`, 2 are `apple,force-reset`, 6 are
`apple,externally-clocked` and 2 carry `apple,min-state` (`disp0_cpu0`,
`dispext_cpu0`, value `0x4`).

The driver implements the upstream register bits and policy: active /
clock-gated / power-gated targets, `AUTO_ENABLE`, `PS_MIN` programming,
force-disable/force-reset pre-actions for off transitions, auto-PM enable on
active domains, always-on domains powered up at attach (with a warning if
inactive), externally-clocked domains accepting clock-gated as good enough
for active, and 100 x 1 us busy-wait polling (`DELAY(1)`).

Public API (`apple_pmgr.h`):

* Per-domain operations: `apple_pmgr_power_on`, `apple_pmgr_power_off`,
  `apple_pmgr_is_active`, `apple_pmgr_reset_assert`,
  `apple_pmgr_reset_deassert`, `apple_pmgr_reset`,
  `apple_pmgr_reset_status`, `apple_pmgr_get_name`.
* Phandle helpers: `apple_pmgr_from_phandle`,
  `apple_pmgr_power_on_phandle`, `apple_pmgr_power_off_phandle`,
  `apple_pmgr_is_active_phandle`.
* Consumer helpers: `apple_pmgr_power_on_consumer(dev)` /
  `apple_pmgr_power_off_consumer(dev)`, parsing the consumer's
  `power-domains` property.

The driver also registers each pwrstate node as a FreeBSD `hwreset(4)` OFW
provider (`#reset-cells = <0>`, mapped to reset id 0), so consumers using
`resets = <&ps_...>` can use `hwreset_get_by_ofw_*`.

FreeBSD port adaptations and caveats:

* No Linux `genpd`: there is no reference counting, no automatic power-off
  when consumers detach, and no device-link framework. Callers (or the
  consumer helpers) explicitly power domains on and off.
* Registers are accessed through the parent PMGR `struct syscon` obtained
  with `syscon_get_by_ofw_node(dev, OF_parent(node), ...)`, using the child
  node's own `reg` offset. This avoids the FreeBSD 15.2 `simple_mfd` child
  resource-list quirk (child resources are built from the parent's `reg`).
* Parent domains declared in a pwrstate node's `power-domains` property
  (up to 8) are resolved at power-on time through the OFW xref registered by
  `hwreset_register_ofw_provider()`, and all are powered on recursively
  before the child. If a parent is not attached yet the operation returns
  `ENODEV`; there is no deferred attach. The 3 always-on domains that have
  parents (`apcie_gp`, `debug_usb`, `debug_auth`) are switched on directly
  at attach without recursing, matching upstream's attach behavior.
* Per-domain serialization uses a spin mutex (the syscon layer has its own
  spin lock); all waits use `DELAY(1)` busy polling and the operations must
  not sleep. Errors are positive FreeBSD errno values.
* `apple-pmgr-misc.c` was not ported: its compatibles are only
  `apple,t6000-pmgr-misc` and `apple,t6020-pmgr-misc` (not T8103) and it sets
  `MODULE_LICENSE("GPL")` despite the dual-licensed source header.
* `apple_sart` and `apple_mailbox` call `apple_pmgr_power_on_consumer(dev)`
  during attach and declare `MODULE_DEPEND(..., apple_pmgr, 1, 1, 1)`;
  `apple_rtkit` is a library with no device attach and relies on its consumers
  (`apple_smc` is the first; it calls `apple_pmgr_power_on_consumer()` but its
  DT node has no `power-domains`, so that call is a no-op there).  The ANS2
  foundation in `drivers/storage/apple_ans/` is also a PMGR consumer: it
  powers its `ans`/`apcie0` domains and acquires its PMGR reset handle at
  attach (attach never asserts/deasserts reset; only the explicit opt-in
  boot path may; domains not powered off on detach), and has a
  `MODULE_DEPEND` on `apple_pmgr`.  No PCIe/USB/DCP consumer exists yet.
  The SART/mailbox/ANS2 attach-time power-on calls have **not executed**
  because those DT nodes are absent in QEMU `virt`, and domains are not
  powered off on detach (no refcounting).
  Load order for module testing is `apple_pmgr`, `apple_sart`,
  `apple_mailbox`, `apple_rtkit`, `apple_ans`, `apple_dart`, `apple_smc`,
  `apple_smc_hwmon`; `MODULE_DEPEND` pulls in `apple_pmgr` for
  SART/mailbox/ANS2/DART/SMC (and `apple_mailbox`/`apple_rtkit` for SMC and
  ANS2, `apple_sart` for ANS2, `apple_smc` for hwmon) even if loaded
  individually; unload in reverse.
* Only compile + `kldload`/`kldunload` are tested in QEMU `virt`
  (T24/T25/T28/T30/T31/T33, logs
  `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`,
  `tests/logs/drivers-vm-build-dart-2026-12-31.log`,
  `tests/logs/drivers-vm-build-smc-2026-12-31.log`,
  `tests/logs/drivers-vm-build-smc-hwmon-2026-12-31.log`, final
  `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log` and the
  combined `drivers/soc`+`drivers/storage` log
  `tests/logs/drivers-vm-build-ans-2027-01-01.log`; T23 original PMGR log
  `tests/logs/drivers-vm-build-pmgr-2026-12-31.log`). QEMU `virt`
  has no
  Apple PMGR `simple-mfd` node, so probe/attach, syscon access, power-state
  transitions, parent recursion and the `hwreset` provider have never
  executed; not hardware-tested.  `make check-dart`
  (`tests/logs/dart-dtb-audit-2026-12-31.log`) is a separate static DTB
  audit (T26), also not driver execution.

See also `drivers/storage/README.md` for the `apple_ans` ANS2 consumer.


## `apple_dart`

`apple_dart` is a native FreeBSD driver for Apple DART IOMMU nodes,
implemented from the documented register interface (it does not copy the
GPL-2.0-only Linux `apple-dart.c` source; the Linux driver was used only as a
register/behaviour reference).  It probes enabled `apple,t8103-dart`,
`apple,t8103-usb4-dart`, `apple,t6000-dart` and `apple,t8110-dart` nodes,
powers their PMGR `power-domains` through `apple_pmgr_power_on_consumer()`,
maps the 16 KiB MMIO window, reads DART parameters, installs a shared fault
IRQ handler that logs and clears translation faults, resets unlocked DARTs
on attach/detach by writing TCR=0 on every stream (DMA blocked until bypass
or translation is programmed), clearing old TTBRs/errors and setting the
global stream-enable bits (as the reference reset does), and never changes
translation configuration of a firmware-locked DART (`CONFIG_LOCK` bit 15 /
T8110 `PROTECT` bit 0 `PROTECT_TTBR_TCR`; locked DARTs are only read and
their fault status cleared).

This first version is deliberately **bypass-first**: there is no IOMMU
page-table code, no `iommu`/`busdma` integration, and no automatic consumer
binding.  It exports `apple_dart_from_phandle()`, `apple_dart_enable_bypass()`
and `apple_dart_disable_dma()` in `apple_dart.h`, plus per-device read-only
sysctls (`dev.apple_dart.<unit>.{params1,params2,params3,params4,page_shift,
ias,oas,streams,supports_bypass,four_level,locked}`) and a writable `bypass`
sysctl (1 = program bypass on all streams, 0 = disable all streams; refused
on locked DARTs or DARTs without bypass support).  A DART node has one stream
map per `#iommu-cells` entry; consumers are not wired yet.

Limitations / caveats:

* **Bypass-only**: translation (TTBR/TCR programming, locked DART page-table
  handoff, IOVA mapping, TLB invalidation of ranges) is not implemented.
  A consumer that uses the bypass sysctl/API must ensure its DMA addresses
  are acceptable to the DART and that no other user shares the DART.
* **Live-system warning**: loading this module on hardware resets every
  unlocked DART it attaches to and leaves every stream in TCR=0 (DMA
  blocked) until bypass is enabled or a translation driver is added.  Do not
  load it on a live system whose devices rely on those DARTs; it is not yet
  safe as a generic loadable IOMMU driver.
* `apple_dart` calls `apple_pmgr_power_on_consumer(dev)` during attach and
  declares `MODULE_DEPEND(apple_dart, apple_pmgr, 1, 1, 1)`; domains are not
  powered off on detach (no refcounting).  No clocks/resets are handled
  beyond PMGR power.
* The fault IRQ handler is an ithread; it logs via `ppsratecheck` and clears
  the error status.  It has never run.
* The pinned Asahi source match table contains only t8103, t8103-usb4,
  t6000 and t8110 (no t6020 compatible); only those four are matched here.
* **DTB static audit (T26)**: `make check-dart`
  (`scripts/audit_dart_dtb.py`, log
  `tests/logs/dart-dtb-audit-2026-12-31.log`) finds 22
  `apple,t8103-dart` nodes in `t8103-j313.dtb`: 16 enabled, 6 disabled; all
  have a 0x4000-byte MMIO window, an interrupt, `#iommu-cells` 1 or 5, and
  no clocks/`apple,dma-range`.  14 enabled DARTs are direct `/soc`
  simple-bus children (8 distinct PMGR pwrstate phandles, two DARTs without
  `power-domains`); the other 2 enabled DARTs are nested under
  `/soc/cio@...` ACIO nodes with no `simple-bus` compatible, so
  `DRIVER_MODULE(apple_dart, simplebus, ...)` will not see them until an
  ACIO/simple-bus bridge exists.  This is a host-side static check only, not
  driver execution.
* **No hardware path has executed**: QEMU `virt` has no DART or PMGR nodes,
  so probe/attach, MMIO register reads, PMGR power-on, reset, IRQ delivery,
  fault decoding and bypass programming are all untested.  Only compile +
  `kldload`/`kldunload` in QEMU `virt` (T25, log
  `tests/logs/drivers-vm-build-dart-2026-12-31.log`) and the static DTB
  audit (T26) have run.

## `apple_smc`

`apple_smc` is the native FreeBSD port of the Asahi Linux SMC core
(`drivers/mfd/macsmc.c`, `include/linux/mfd/macsmc.h`) under the MIT
option, and the first RTKit consumer.  It probes `apple,t8103-smc` /
`apple,smc` nodes, maps the `smc` and `sram` register windows, obtains the
`mboxes` mailbox (`apple_mbox_get`), initializes RTKit with a shared-memory
callback mapping `SMC_SHMEM_SIZE` (`0x1000`, upstream value) inside the
`sram` region, starts endpoint `0x20`, sends `SMC_MSG_INITIALIZE`, and waits
for the init reply on the RTKit RX taskqueue.  The core protocol implements
key read/write/combined RW, key-by-index enumeration, key info
(`{size, type, flags}`) and key-exists, exported through `apple_smc.h`
(`apple_smc_read`, `apple_smc_write`, `apple_smc_rw`,
`apple_smc_get_key_by_index`, `apple_smc_get_key_info`,
`apple_smc_key_exists`, `apple_smc_get_handle`, `SMC_KEY`,
`struct apple_smc_key_info`).

The module also provides per-device sysctls
(`dev.apple_smc.<unit>.{boot_stage,key_count,sram_base,sram_size}` read-only;
`key` writable FourCC, default `NTAP`; `key_info` and `value` read-only,
with `value` shown as hex bytes).

The driver now implements an `ofw_bus` child-device framework: at attach it
instantiates every DT child of the SMC node as a child device (with a
per-child `struct ofw_bus_devinfo` allocated in the SMC driver and freed via
`bus_child_deleted`), provides the generic `ofw_bus` getters plus
`bus_child_pnpinfo` and `bus_get_device_path`, and calls
`bus_attach_children()`.  Each DT child cell is matched by a separate child
module.  Currently only `apple,smc-hwmon` has a driver (`apple_smc_hwmon`,
below); the `gpio`, `reboot` and `rtc` child devices are created but remain
unattached.  `apple_smc_detach()` deletes children before shutting down the
SMC transport.

FreeBSD port differences and caveats:

* Only the hwmon child cell is implemented (`apple_smc_hwmon`); the DT
  children `apple,smc-gpio`, `apple,smc-reboot` and `apple,smc-rtc` are
  **not implemented**.  There is no consumer notification API yet
  (notifications are rate-limited and logged), and atomic mode
  (`enter_atomic`/`write_atomic`, needed for clean shutdown/reboot) is not
  implemented.
* Errors are positive FreeBSD errno values; successful API calls return 0
  after internal reply-size validation.  Command replies are matched to the
  outstanding sequence id so a late reply after a 500 ms timeout is
  discarded rather than completing the next command; `boot_stage` uses
  `machine/atomic.h`.  Crash handling completes the pending init/command
  waits.  Detach deletes children, disables notifications, clears the RTKit
  pointer under the command lock, quiesces RTKit and frees resources.
* No deferred probe: the target DTB places `/soc/smc@23e400000` before its
  mailbox sibling `/soc/mbox@23e408000`, so a built-in attach in DT order
  would fail to find the mailbox xref.  As loadable modules, load
  `apple_mailbox` before `apple_smc`; `MODULE_DEPEND` pulls in
  `apple_pmgr`, `apple_mailbox` and `apple_rtkit`, but the mailbox must have
  attached/registered its xref.  The SMC node has no `power-domains`,
  clocks or resets; its attach calls `apple_pmgr_power_on_consumer()` as a
  no-op.  The mailbox node has its own PMGR domain, powered on by
  `apple_mailbox` attach (unexecuted in VM).
* **DTB static audit (T27/T29)**: `make check-smc` (`scripts/audit_smc_dtb.py`,
  logs `tests/logs/smc-dtb-audit-2026-12-31.log` and
  `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`) finds one
  `/soc/smc@23e400000` node (`apple,t8103-smc`, `apple,smc`) with `smc`
  0x23e400000+0x4000 and `sram` 0x23fe00000+0x100000 windows, mailbox
  phandle 0x89 -> `/soc/mbox@23e408000` (`apple,t8103-asc-mailbox`,
  `apple,asc-mailbox-v4`, 0x23e408000+0x4000, four IRQ names), the
  `gpio`/`reboot`/`hwmon`/`rtc` children (only `apple,smc-hwmon` has a
  driver), 11 hwmon sensors on `t8103-j313` (`current=1`, `power=4`,
  `temp=4`, `voltage=2`; no fan nodes on j313), and the DT-order warning
  above.  Static check only.
* **No hardware path has executed**: QEMU `virt` has no SMC, mailbox, PMGR
  or RTKit node, so probe/attach, MMIO, RTKit setup, SRAM mapping, child
  device creation/attachment, the SMC command/notification protocol, key
  reads/writes and sysctls have never run.  Only compile +
  `kldload`/`kldunload` in QEMU `virt` (T28, log
  `tests/logs/drivers-vm-build-smc-2026-12-31.log`; final T31 log
  `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`) and the
  static DTB audits (T27/T29) have run.

## `apple_smc_hwmon`

`apple_smc_hwmon` is the native FreeBSD port of Asahi Linux
`drivers/hwmon/macsmc-hwmon.c` under the MIT option, implemented as an
SMC child cell.  It probes child devices compatible with `apple,smc-hwmon`
below an `apple_smc` parent (`DRIVER_MODULE(apple_smc_hwmon, apple_smc,
...)`, `MODULE_DEPEND(apple_smc_hwmon, apple_smc, 1, 1, 1)`) and gets the
parent's handle with `apple_smc_get_handle()`.

FreeBSD has no hwmon midlayer, so each supported DT sensor child becomes a
sysctl node `dev.apple_smc_hwmon.<unit>.<sanitized-node-name>` (characters
outside `[A-Za-z0-9_]` become `_`):

* `current-*`, `power-*`, `temperature-*` and `voltage-*` sensors expose an
  optional `label` (if the DT property is present and non-empty) and a
  read-only `value` in Linux hwmon units: mA, uW, milli-degrees C and mV
  respectively.
* `fan-*` sensors expose `input` (RPM), optional read-only `minimum`,
  `maximum` and `target` (from `apple,fan-minimum`, `apple,fan-maximum`,
  `apple,fan-target`), and `label`.  `apple,fan-mode` is validated for key
  existence like upstream but is not exposed, and **no fan control writes
  are implemented** — upstream's unsafe `fan_control` module parameter is
  intentionally not ported; every attribute is read-only.
* Sensor keys come from the DT `apple,key-id` property, which must be a
  NUL-terminated 4-character FourCC string (5 bytes including NUL).  Sensor
  metadata is queried from the parent SMC with
  `apple_smc_get_key_info()` during attach; sensors whose keys are absent
  are skipped, and if no supported sensors remain the driver returns
  `ENODEV` from attach.
* Values are read with `apple_smc_read()` and converted exactly as upstream:
  `flt ` (4-byte IEEE-754 float) or `ioft` (8-byte 48.16 unsigned fixed
  point) only; other key types return `EOPNOTSUPP`.  The key metadata size
  must be 4 bytes (`flt `) or 8 bytes (`ioft`).  Scaling is 1000 for
  temperature/voltage/current, 1,000,000 for power and 1 for fan; signed
  64-bit saturation matches upstream's `long` clamping on 64-bit.  Values
  are returned through `CTLTYPE_S64` / format `Q` (handled in native
  endianness by the kernel).

Limitations / caveats:

* There is no fan control, no hwmon midlayer integration (no Linux-style
  `hwmon` class or `sensors(1)` database), and no event/notification
  delivery for sensor updates.
* **Only static audit and compile/load have run**: `make check-smc` (T29,
  log `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`) statically validates
  the 11 hwmon sensor children in `t8103-j313.dtb`; the module builds with
  `-Werror` and `kldload`/`kldunload`s after `apple_smc` in QEMU `virt`
  (T31, final log `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`;
  initial T30 log `drivers-vm-build-smc-hwmon-2026-12-31.log`).  QEMU `virt`
  has no SMC node, so the hwmon child device never appears: probe/attach,
  sensor registration, sysctl creation/reads, key lookups and FLT/IOFT
  conversion paths are all unexecuted, and nothing has been tested on
  hardware.
