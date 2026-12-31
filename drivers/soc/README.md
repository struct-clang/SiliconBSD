# drivers/soc/ — Apple SoC shared cores

Native FreeBSD kernel modules for Apple Silicon SoC infrastructure.  These
are built out-of-tree against the FreeBSD 15.2 source tree with
`scripts/build_drivers_vm.py` (`make vm-drivers`) and remain separate from
the stock FreeBSD `GENERIC` kernel until they are tested on hardware.

Layout:

```
drivers/soc/
├── Makefile                  bsd.subdir.mk wrapper (build all modules)
├── apple_sart/               DMA address filter (apple_sart.ko)
├── apple_mailbox/            ASC/M3 coprocessor mailbox (apple_mailbox.ko)
├── apple_rtkit/              RTKit coprocessor IPC core (apple_rtkit.ko)
└── apple_pmgr/               PMGR power-state/reset controller (apple_pmgr.ko)
```

| Module | Hardware | Source | Status |
|---|---|---|---|
| `apple_sart` | `apple,t8015-sart`, `apple,t8103-sart`, `apple,t6000-sart` DMA address filter | Port of Asahi Linux `drivers/soc/apple/sart.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_mailbox` | `apple,asc-mailbox-v4`, `apple,t8015-asc-mailbox`, `apple,m3-mailbox-v2` 64+32-bit FIFO mailbox | Port of Asahi Linux `drivers/soc/apple/mailbox.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_rtkit` | RTKit IPC core on top of `apple_mailbox` (ANS2, DCP, ACIO, SEP) | Port of Asahi Linux `drivers/soc/apple/rtkit.c` + `rtkit-internal.h` + `rtkit-crashlog.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |
| `apple_pmgr` | `apple,t8103-pmgr-pwrstate`, `apple,pmgr-pwrstate` power-state/reset registers inside the PMGR syscon/simple-mfd block | Port of Asahi Linux `drivers/pmdomain/apple/pmgr-pwrstate.c` (GPL-2.0-only OR MIT, reused under MIT) | Compiles; module load/unload in VM; not hardware-tested |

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
* `rtkit-helper` (SRAM/DMA `apple,rtk-helper-asc4`) and all consumers (ANS2,
  DCP, ACIO, SMC) are **not** ported yet.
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
  `apple_rtkit` is a library with no device attach and relies on its future
  consumers.  No PCIe/USB/DCP/ANS consumer exists yet.  The SART/mailbox
  attach-time power-on calls have **not executed** because those DT nodes are
  absent in QEMU `virt`, and domains are not powered off on detach (no
  refcounting).  Load order for module testing is `apple_pmgr`, `apple_sart`,
  `apple_mailbox`, `apple_rtkit`; `MODULE_DEPEND` pulls in `apple_pmgr` for
  SART/mailbox even if loaded individually; unload in reverse.
* Only compile + `kldload`/`kldunload` are tested in QEMU `virt` (T24, log
  `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`; T23 original PMGR
  log `tests/logs/drivers-vm-build-pmgr-2026-12-31.log`). QEMU `virt` has no
  Apple PMGR `simple-mfd` node, so probe/attach, syscon access, power-state
  transitions, parent recursion and the `hwreset` provider have never
  executed; not hardware-tested.
