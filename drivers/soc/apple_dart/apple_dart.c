/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple DART (Device Address Resolution Table) driver for FreeBSD.
 *
 * This is a clean reimplementation written for FreeBSD from the documented
 * DART register interface and device-tree bindings.  No source code from the
 * GPL-2.0-only Linux apple-dart driver is included; only hardware register
 * facts (offsets, bit positions, stream/TLB semantics) were used as
 * reference, in the same way as a hardware datasheet.
 *
 * Scope of this first version ("bypass first"):
 *  - probes enabled "apple,*dart" device-tree nodes (T8103/T6000/T8110
 *    register layouts), powers their PMGR domains, maps MMIO, installs the
 *    shared translation-fault interrupt handler and reports parameters;
 *  - resets unlocked DARTs at attach/detach to TCR=0 on every stream (DMA
 *    blocked until bypass or translation is programmed) with the global
 *    stream-enable bits set, clearing old TTBRs/errors as the reference
 *    reset does;
 *  - exposes an exported bypass/disable API and a per-device "bypass" sysctl
 *    for future consumers; no IOMMU page-table translation or busdma
 *    integration is implemented yet;
 *  - never changes translation configuration (TCR/TTBR/protect) of a
 *    firmware-locked DART; its fault IRQ handler still clears error status.
 *
 * WARNING: attaching this module on a live system resets and blocks DMA on
 * every unlocked DART it matches.  Do not load it on hardware with active,
 * driver-managed DART consumers until IOMMU/busdma integration exists.
 *
 * FreeBSD integration differences from the Linux driver:
 *  - no Linux IOMMU/io-pgtable framework, runtime PM, clock framework or
 *    device links; PMGR domains are powered on during attach via
 *    apple_pmgr_power_on_consumer() and not powered off on detach;
 *  - the fault interrupt is an ithread handler (shared IRQ) that disables
 *    nothing and only logs/clears the fault, matching the reference driver;
 *  - no ability to attach devices or map IOVA ranges yet.
 *
 * QEMU virt has no Apple DART node, so only compilation and module
 * load/unload have been exercised; none of the MMIO/IRQ/power paths have run
 * on hardware.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/sysctl.h>
#include <sys/time.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "apple_dart.h"
#include "apple_pmgr.h"

/* Common registers. */
#define	DART_PARAMS1			0x000
#define	DART_PARAMS1_PAGE_SHIFT(x)	(((x) >> 24) & 0xf)
#define	DART_PARAMS2			0x004
#define	DART_PARAMS2_BYPASS		(1U << 0)

/* T8020 / T6000 layout. */
#define	DART_T8020_COMMAND		0x020
#define	DART_T8020_COMMAND_BUSY		(1U << 2)
#define	DART_T8020_COMMAND_INVALIDATE	(1U << 20)
#define	DART_T8020_STREAM_SELECT	0x034
#define	DART_T8020_ERROR		0x040
#define	DART_T8020_CONFIG		0x060
#define	DART_T8020_CONFIG_LOCK		(1U << 15)
#define	DART_T8020_ERROR_ADDR_LO	0x050
#define	DART_T8020_ERROR_ADDR_HI	0x054
#define	DART_T8020_STREAMS_ENABLE	0x0fc
#define	DART_T8020_TCR			0x100
#define	DART_T8020_TCR_TRANSLATE	(1U << 7)
#define	DART_T8020_TCR_BYPASS		((1U << 8) | (1U << 12))
#define	DART_T8020_TTBR			0x200
#define	DART_T8020_USB4_TTBR		0x400
#define	DART_T8020_TTBR_VALID		(1U << 31)
#define	DART_T8020_TTBR_SHIFT		12
#define	DART_T8020_TTBR_ADDR_SHIFT	0
#define	DART_T8020_TTBR_COUNT		4
#define	DART_T8020_ERROR_FLAG		(1U << 31)
#define	DART_T8020_ERROR_CODE_MASK	0xfff
#define	DART_T8020_ERROR_STREAM_MASK	0xf
#define	DART_T8020_ERROR_STREAM_SHIFT	24
#define	DART_T8020_FAULT_READ		(1U << 4)
#define	DART_T8020_FAULT_WRITE		(1U << 3)
#define	DART_T8020_FAULT_NO_PTE		(1U << 2)
#define	DART_T8020_FAULT_NO_PMD		(1U << 1)
#define	DART_T8020_FAULT_NO_TTBR	(1U << 0)

/* T8110 layout. */
#define	DART_T8110_PARAMS3		0x008
#define	DART_T8110_PARAMS4		0x00c
#define	DART_T8110_PARAMS4_NUM_SIDS_MASK 0x1ff
#define	DART_T8110_TLB_CMD		0x080
#define	DART_T8110_TLB_CMD_BUSY		(1U << 31)
#define	DART_T8110_TLB_CMD_OP_SID	1
#define	DART_T8110_TLB_CMD_OP_SHIFT	8
#define	DART_T8110_TLB_CMD_STREAM_SHIFT	0
#define	DART_T8110_TLB_CMD_STREAM_MASK	0xff
#define	DART_T8110_ERROR		0x100
#define	DART_T8110_ERROR_MASK		0x104
#define	DART_T8110_ERROR_ADDR_LO	0x170
#define	DART_T8110_ERROR_ADDR_HI	0x174
#define	DART_T8110_ERROR_STREAMS	0x1c0
#define	DART_T8110_PROTECT		0x200
#define	DART_T8110_UNPROTECT		0x204
#define	DART_T8110_PROTECT_LOCK_REG	0x208
#define	DART_T8110_PROTECT_TTBR_TCR	(1U << 0)
#define	DART_T8110_STREAMS_ENABLE	0xc00
#define	DART_T8110_TCR			0x1000
#define	DART_T8110_TCR_TRANSLATE	(1U << 0)
#define	DART_T8110_TCR_BYPASS		((1U << 1) | (1U << 2))
#define	DART_T8110_TCR_FOUR_LEVEL	(1U << 3)
#define	DART_T8110_TTBR			0x1400
#define	DART_T8110_TTBR_VALID		(1U << 0)
#define	DART_T8110_TTBR_SHIFT		14
#define	DART_T8110_TTBR_ADDR_SHIFT	2
#define	DART_T8110_TTBR_COUNT		1
#define	DART_T8110_ERROR_FLAG		(1U << 31)
#define	DART_T8110_ERROR_CODE_MASK	0x7fff
#define	DART_T8110_ERROR_STREAM_MASK	0xff
#define	DART_T8110_ERROR_STREAM_SHIFT	20
#define	DART_T8110_FAULT_READ		(1U << 5)
#define	DART_T8110_FAULT_WRITE		(1U << 4)
#define	DART_T8110_FAULT_NO_PTE		(1U << 3)
#define	DART_T8110_FAULT_NO_PMD		(1U << 2)
#define	DART_T8110_FAULT_NO_PGD		(1U << 1)
#define	DART_T8110_FAULT_NO_TTBR	(1U << 0)

#define	DART_MAX_STREAMS		256
#define	DART_BUSY_TIMEOUT		100

enum apple_dart_type {
	APPLE_DART_T8020,
	APPLE_DART_T6000,
	APPLE_DART_T8110,
};

struct apple_dart_hw {
	enum apple_dart_type type;
	u_int		max_streams;
	u_int		oas;
	u_int		lock_reg;
	u_int		lock_bit;
	u_int		error_reg;
	u_int		error_addr_lo;
	u_int		error_addr_hi;
	u_int		error_stream_shift;
	u_int		error_stream_mask;
	u_int		error_code_mask;
	u_int		fault_read;
	u_int		fault_write;
	u_int		fault_no_pte;
	u_int		fault_no_pmd;
	u_int		fault_no_pgd;
	u_int		fault_no_ttbr;
	u_int		streams_enable;
	u_int		tcr;
	u_int		tcr_bypass;
	u_int		ttbr;
	u_int		ttbr_valid;
	u_int		ttbr_shift;
	u_int		ttbr_addr_shift;
	u_int		ttbr_count;
};

struct apple_dart {
	device_t		dev;
	const struct apple_dart_hw *hw;
	struct resource		*regs_res;
	bus_space_tag_t		bst;
	bus_space_handle_t	bsh;
	int			irq_rid;
	struct resource		*irq_res;
	void			*irq_cookie;
	struct mtx		lock;
	struct timeval		last_fault;
	int			fault_count;

	u_int			params1;
	u_int			params2;
	u_int			params3;
	u_int			params4;
	u_int			page_shift;
	u_int			ias;
	u_int			oas;
	u_int			num_streams;
	int			supports_bypass;
	int			four_level;
	int			locked;
	int			bypass_enabled;
};

static int apple_dart_sysctl_bypass(SYSCTL_HANDLER_ARGS);

static driver_t apple_dart_driver;

#define	DART_READ(sc, reg) \
	bus_space_read_4((sc)->bst, (sc)->bsh, (reg))
#define	DART_WRITE(sc, reg, val) \
	bus_space_write_4((sc)->bst, (sc)->bsh, (reg), (val))

static const struct apple_dart_hw apple_dart_hw_t8103 = {
	.type = APPLE_DART_T8020,
	.max_streams = 16,
	.oas = 36,
	.lock_reg = DART_T8020_CONFIG,
	.lock_bit = DART_T8020_CONFIG_LOCK,
	.error_reg = DART_T8020_ERROR,
	.error_addr_lo = DART_T8020_ERROR_ADDR_LO,
	.error_addr_hi = DART_T8020_ERROR_ADDR_HI,
	.error_stream_shift = DART_T8020_ERROR_STREAM_SHIFT,
	.error_stream_mask = DART_T8020_ERROR_STREAM_MASK,
	.error_code_mask = DART_T8020_ERROR_CODE_MASK,
	.fault_read = DART_T8020_FAULT_READ,
	.fault_write = DART_T8020_FAULT_WRITE,
	.fault_no_pte = DART_T8020_FAULT_NO_PTE,
	.fault_no_pmd = DART_T8020_FAULT_NO_PMD,
	.fault_no_pgd = 0,
	.fault_no_ttbr = DART_T8020_FAULT_NO_TTBR,
	.streams_enable = DART_T8020_STREAMS_ENABLE,
	.tcr = DART_T8020_TCR,
	.tcr_bypass = DART_T8020_TCR_BYPASS,
	.ttbr = DART_T8020_TTBR,
	.ttbr_valid = DART_T8020_TTBR_VALID,
	.ttbr_shift = DART_T8020_TTBR_SHIFT,
	.ttbr_addr_shift = DART_T8020_TTBR_ADDR_SHIFT,
	.ttbr_count = DART_T8020_TTBR_COUNT,
};

static const struct apple_dart_hw apple_dart_hw_t8103_usb4 = {
	.type = APPLE_DART_T8020,
	.max_streams = 64,
	.oas = 36,
	.lock_reg = DART_T8020_CONFIG,
	.lock_bit = DART_T8020_CONFIG_LOCK,
	.error_reg = DART_T8020_ERROR,
	.error_addr_lo = DART_T8020_ERROR_ADDR_LO,
	.error_addr_hi = DART_T8020_ERROR_ADDR_HI,
	.error_stream_shift = DART_T8020_ERROR_STREAM_SHIFT,
	.error_stream_mask = DART_T8020_ERROR_STREAM_MASK,
	.error_code_mask = DART_T8020_ERROR_CODE_MASK,
	.fault_read = DART_T8020_FAULT_READ,
	.fault_write = DART_T8020_FAULT_WRITE,
	.fault_no_pte = DART_T8020_FAULT_NO_PTE,
	.fault_no_pmd = DART_T8020_FAULT_NO_PMD,
	.fault_no_pgd = 0,
	.fault_no_ttbr = DART_T8020_FAULT_NO_TTBR,
	.streams_enable = DART_T8020_STREAMS_ENABLE,
	.tcr = DART_T8020_TCR,
	.tcr_bypass = 0,
	.ttbr = DART_T8020_USB4_TTBR,
	.ttbr_valid = DART_T8020_TTBR_VALID,
	.ttbr_shift = DART_T8020_TTBR_SHIFT,
	.ttbr_addr_shift = DART_T8020_TTBR_ADDR_SHIFT,
	.ttbr_count = DART_T8020_TTBR_COUNT,
};

static const struct apple_dart_hw apple_dart_hw_t6000 = {
	.type = APPLE_DART_T6000,
	.max_streams = 16,
	.oas = 42,
	.lock_reg = DART_T8020_CONFIG,
	.lock_bit = DART_T8020_CONFIG_LOCK,
	.error_reg = DART_T8020_ERROR,
	.error_addr_lo = DART_T8020_ERROR_ADDR_LO,
	.error_addr_hi = DART_T8020_ERROR_ADDR_HI,
	.error_stream_shift = DART_T8020_ERROR_STREAM_SHIFT,
	.error_stream_mask = DART_T8020_ERROR_STREAM_MASK,
	.error_code_mask = DART_T8020_ERROR_CODE_MASK,
	.fault_read = DART_T8020_FAULT_READ,
	.fault_write = DART_T8020_FAULT_WRITE,
	.fault_no_pte = DART_T8020_FAULT_NO_PTE,
	.fault_no_pmd = DART_T8020_FAULT_NO_PMD,
	.fault_no_pgd = 0,
	.fault_no_ttbr = DART_T8020_FAULT_NO_TTBR,
	.streams_enable = DART_T8020_STREAMS_ENABLE,
	.tcr = DART_T8020_TCR,
	.tcr_bypass = DART_T8020_TCR_BYPASS,
	.ttbr = DART_T8020_TTBR,
	.ttbr_valid = DART_T8020_TTBR_VALID,
	.ttbr_shift = DART_T8020_TTBR_SHIFT,
	.ttbr_addr_shift = DART_T8020_TTBR_ADDR_SHIFT,
	.ttbr_count = DART_T8020_TTBR_COUNT,
};

static const struct apple_dart_hw apple_dart_hw_t8110 = {
	.type = APPLE_DART_T8110,
	.max_streams = DART_MAX_STREAMS,
	.oas = 0,
	.lock_reg = DART_T8110_PROTECT,
	.lock_bit = DART_T8110_PROTECT_TTBR_TCR,
	.error_reg = DART_T8110_ERROR,
	.error_addr_lo = DART_T8110_ERROR_ADDR_LO,
	.error_addr_hi = DART_T8110_ERROR_ADDR_HI,
	.error_stream_shift = DART_T8110_ERROR_STREAM_SHIFT,
	.error_stream_mask = DART_T8110_ERROR_STREAM_MASK,
	.error_code_mask = DART_T8110_ERROR_CODE_MASK,
	.fault_read = DART_T8110_FAULT_READ,
	.fault_write = DART_T8110_FAULT_WRITE,
	.fault_no_pte = DART_T8110_FAULT_NO_PTE,
	.fault_no_pmd = DART_T8110_FAULT_NO_PMD,
	.fault_no_pgd = DART_T8110_FAULT_NO_PGD,
	.fault_no_ttbr = DART_T8110_FAULT_NO_TTBR,
	.streams_enable = DART_T8110_STREAMS_ENABLE,
	.tcr = DART_T8110_TCR,
	.tcr_bypass = DART_T8110_TCR_BYPASS,
	.ttbr = DART_T8110_TTBR,
	.ttbr_valid = DART_T8110_TTBR_VALID,
	.ttbr_shift = DART_T8110_TTBR_SHIFT,
	.ttbr_addr_shift = DART_T8110_TTBR_ADDR_SHIFT,
	.ttbr_count = DART_T8110_TTBR_COUNT,
};

static struct ofw_compat_data compat_data[] = {
	{ "apple,t8103-dart", (uintptr_t)&apple_dart_hw_t8103 },
	{ "apple,t8103-usb4-dart", (uintptr_t)&apple_dart_hw_t8103_usb4 },
	{ "apple,t6000-dart", (uintptr_t)&apple_dart_hw_t6000 },
	{ "apple,t8110-dart", (uintptr_t)&apple_dart_hw_t8110 },
	{ NULL, 0 }
};

static u_int
apple_dart_tcr_reg(struct apple_dart *sc, u_int sid)
{
	return (sc->hw->tcr + sid * 4);
}

static u_int
apple_dart_ttbr_reg(struct apple_dart *sc, u_int sid, u_int idx)
{
	return (sc->hw->ttbr +
	    ((sc->hw->ttbr_count * sid + idx) * 4));
}

static u_int
apple_dart_stream_words(struct apple_dart *sc)
{
	return ((sc->num_streams + 31) / 32);
}

static int
apple_dart_poll(struct apple_dart *sc, u_int reg, u_int busy_bit)
{
	int i;

	for (i = 0; i < DART_BUSY_TIMEOUT; i++) {
		if ((DART_READ(sc, reg) & busy_bit) == 0)
			return (0);
		DELAY(1);
	}
	return (ETIMEDOUT);
}

static int
apple_dart_flush_all_locked(struct apple_dart *sc)
{
	u_int i, mask, words;

	switch (sc->hw->type) {
	case APPLE_DART_T8020:
	case APPLE_DART_T6000:
		words = apple_dart_stream_words(sc);
		for (i = 0; i < words; i++) {
			if (i == words - 1 && (sc->num_streams % 32) != 0)
				mask = (1U << (sc->num_streams % 32)) - 1;
			else
				mask = 0xffffffffU;
			DART_WRITE(sc, DART_T8020_STREAM_SELECT + i * 4,
			    mask);
		}
		DART_WRITE(sc, DART_T8020_COMMAND,
		    DART_T8020_COMMAND_INVALIDATE);
		return (apple_dart_poll(sc, DART_T8020_COMMAND,
		    DART_T8020_COMMAND_BUSY));
	case APPLE_DART_T8110: {
		u_int sid;

		/*
		 * The reference driver only ever issues FLUSH_SID (one stream)
		 * commands; the FLUSH_ALL opcode is defined but never used.  Flush
		 * every stream individually so bypass/reset does not rely on an
		 * unverified opcode.
		 */
		for (sid = 0; sid < sc->num_streams; sid++) {
			u_int error;

			DART_WRITE(sc, DART_T8110_TLB_CMD,
			    (DART_T8110_TLB_CMD_OP_SID <<
			    DART_T8110_TLB_CMD_OP_SHIFT) |
			    ((sid & DART_T8110_TLB_CMD_STREAM_MASK) <<
			    DART_T8110_TLB_CMD_STREAM_SHIFT));
			error = apple_dart_poll(sc, DART_T8110_TLB_CMD,
			    DART_T8110_TLB_CMD_BUSY);
			if (error != 0)
				return (error);
		}
		return (0);
	}
	}
	return (EINVAL);
}

static void
apple_dart_disable_streams_locked(struct apple_dart *sc)
{
	u_int sid;

	for (sid = 0; sid < sc->num_streams; sid++)
		DART_WRITE(sc, apple_dart_tcr_reg(sc, sid), 0);
}

static void
apple_dart_clear_ttbrs_locked(struct apple_dart *sc)
{
	u_int idx, sid;

	for (sid = 0; sid < sc->num_streams; sid++) {
		for (idx = 0; idx < sc->hw->ttbr_count; idx++)
			DART_WRITE(sc, apple_dart_ttbr_reg(sc, sid, idx), 0);
	}
}

static void
apple_dart_enable_streams_locked(struct apple_dart *sc)
{
	u_int i, words;

	words = apple_dart_stream_words(sc);
	for (i = 0; i < words; i++)
		DART_WRITE(sc, sc->hw->streams_enable + i * 4, 0xffffffffU);
}

static int
apple_dart_hw_reset_locked(struct apple_dart *sc)
{
	u_int error;

	apple_dart_disable_streams_locked(sc);
	apple_dart_clear_ttbrs_locked(sc);
	apple_dart_enable_streams_locked(sc);

	error = DART_READ(sc, sc->hw->error_reg);
	DART_WRITE(sc, sc->hw->error_reg, error);
	if (sc->hw->type == APPLE_DART_T8110)
		DART_WRITE(sc, DART_T8110_ERROR_MASK, 0);

	return (apple_dart_flush_all_locked(sc));
}

static const char *
apple_dart_fault_name(struct apple_dart *sc, u_int code)
{
	if (code == sc->hw->fault_read)
		return ("read fault");
	if (code == sc->hw->fault_write)
		return ("write fault");
	if (code == sc->hw->fault_no_pte)
		return ("no PTE");
	if (code == sc->hw->fault_no_pmd)
		return ("no PMD");
	if (sc->hw->fault_no_pgd != 0 && code == sc->hw->fault_no_pgd)
		return ("no PGD");
	if (code == sc->hw->fault_no_ttbr)
		return ("no TTBR");
	return ("unknown");
}

static void
apple_dart_intr(void *arg)
{
	struct apple_dart *sc = arg;
	uint64_t addr;
	u_int addr_hi, addr_lo, code, err, sid, i;

	mtx_lock_spin(&sc->lock);
	err = DART_READ(sc, sc->hw->error_reg);
	if ((err & DART_T8020_ERROR_FLAG) == 0) {
		mtx_unlock_spin(&sc->lock);
		return;
	}

	addr_lo = DART_READ(sc, sc->hw->error_addr_lo);
	addr_hi = DART_READ(sc, sc->hw->error_addr_hi);
	addr = (uint64_t)addr_lo | ((uint64_t)addr_hi << 32);
	code = err & sc->hw->error_code_mask;
	sid = (err >> sc->hw->error_stream_shift) &
	    sc->hw->error_stream_mask;

	DART_WRITE(sc, sc->hw->error_reg, err);
	if (sc->hw->type == APPLE_DART_T8110) {
		for (i = 0; i < apple_dart_stream_words(sc); i++)
			DART_WRITE(sc, DART_T8110_ERROR_STREAMS + i * 4,
			    0xffffffffU);
	}
	mtx_unlock_spin(&sc->lock);

	if (ppsratecheck(&sc->last_fault, &sc->fault_count, 5)) {
		device_printf(sc->dev,
		    "translation fault: status=0x%x stream=%u code=0x%x (%s) "
		    "addr=0x%jx\n", err, sid, code,
		    apple_dart_fault_name(sc, code), (uintmax_t)addr);
	}
}

static int
apple_dart_probe(device_t dev)
{
	const struct ofw_compat_data *cd;

	if (!ofw_bus_status_okay(dev))
		return (ENXIO);

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);

	device_set_desc(dev, "Apple DART IOMMU");
	return (BUS_PROBE_DEFAULT);
}

static int
apple_dart_attach(device_t dev)
{
	const struct ofw_compat_data *cd;
	struct apple_dart *sc;
	struct sysctl_ctx_list *ctx;
	struct sysctl_oid_list *children;
	phandle_t node;
	int error, rid;

	sc = device_get_softc(dev);
	sc->dev = dev;
	sc->irq_rid = -1;

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);
	sc->hw = (const struct apple_dart_hw *)cd->ocd_data;

	node = ofw_bus_get_node(dev);
	error = apple_pmgr_power_on_consumer(dev);
	if (error != 0) {
		device_printf(dev,
		    "failed to power on PMGR domain(s): %d\n", error);
		return (error);
	}

	rid = 0;
	sc->regs_res = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	if (sc->regs_res == NULL) {
		device_printf(dev, "could not allocate memory resource\n");
		return (ENXIO);
	}
	if (rman_get_size(sc->regs_res) < 0x4000) {
		device_printf(dev, "MMIO region smaller than 0x4000 bytes\n");
		error = ENXIO;
		goto fail_regs;
	}
	sc->bst = rman_get_bustag(sc->regs_res);
	sc->bsh = rman_get_bushandle(sc->regs_res);
	mtx_init(&sc->lock, "apple_dart", NULL, MTX_SPIN);

	sc->params1 = DART_READ(sc, DART_PARAMS1);
	sc->params2 = DART_READ(sc, DART_PARAMS2);
	sc->page_shift = DART_PARAMS1_PAGE_SHIFT(sc->params1);
	if (sc->page_shift < 12 || sc->page_shift > 24) {
		device_printf(dev, "invalid page shift %u\n", sc->page_shift);
		error = EINVAL;
		goto fail_lock;
	}
	sc->supports_bypass = (sc->params2 & DART_PARAMS2_BYPASS) != 0;

	if (sc->hw->type == APPLE_DART_T8110) {
		sc->params3 = DART_READ(sc, DART_T8110_PARAMS3);
		sc->params4 = DART_READ(sc, DART_T8110_PARAMS4);
		sc->oas = (sc->params3 >> 24) & 0x3f;
		sc->ias = (sc->params3 >> 16) & 0x3f;
		sc->num_streams = sc->params4 &
		    DART_T8110_PARAMS4_NUM_SIDS_MASK;
		sc->four_level = sc->ias > 36;
	} else {
		sc->ias = 32;
		sc->oas = sc->hw->oas;
		sc->num_streams = sc->hw->max_streams;
	}
	if (sc->num_streams == 0 || sc->num_streams > DART_MAX_STREAMS ||
	    sc->ias == 0 || sc->ias > 64 || sc->oas == 0 || sc->oas > 64) {
		device_printf(dev,
		    "invalid DART geometry: ias=%u oas=%u streams=%u\n",
		    sc->ias, sc->oas, sc->num_streams);
		error = EINVAL;
		goto fail_lock;
	}

	sc->locked = (DART_READ(sc, sc->hw->lock_reg) &
	    sc->hw->lock_bit) != 0;
	if (!sc->locked) {
		mtx_lock_spin(&sc->lock);
		error = apple_dart_hw_reset_locked(sc);
		mtx_unlock_spin(&sc->lock);
		if (error != 0) {
			device_printf(dev, "hardware reset failed: %d\n",
			    error);
			goto fail_lock;
		}
	}

	rid = 0;
	sc->irq_res = bus_alloc_resource_any(dev, SYS_RES_IRQ, &rid,
	    RF_ACTIVE | RF_SHAREABLE);
	if (sc->irq_res == NULL) {
		device_printf(dev, "could not allocate fault IRQ\n");
		error = ENXIO;
		goto fail_lock;
	}
	sc->irq_rid = rid;
	error = bus_setup_intr(dev, sc->irq_res, INTR_TYPE_MISC | INTR_MPSAFE,
	    NULL, apple_dart_intr, sc, &sc->irq_cookie);
	if (error != 0) {
		device_printf(dev, "could not set up fault IRQ: %d\n", error);
		goto fail_irq;
	}

	OF_device_register_xref(OF_xref_from_node(node), dev);

	ctx = device_get_sysctl_ctx(dev);
	children = SYSCTL_CHILDREN(device_get_sysctl_tree(dev));
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "params1", CTLFLAG_RD,
	    &sc->params1, 0, "DART PARAMS1 register");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "params2", CTLFLAG_RD,
	    &sc->params2, 0, "DART PARAMS2 register");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "params3", CTLFLAG_RD,
	    &sc->params3, 0, "DART PARAMS3 register (T8110)");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "params4", CTLFLAG_RD,
	    &sc->params4, 0, "DART PARAMS4 register (T8110)");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "page_shift", CTLFLAG_RD,
	    &sc->page_shift, 0, "DART page-table page shift");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "ias", CTLFLAG_RD,
	    &sc->ias, 0, "Input address width");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "oas", CTLFLAG_RD,
	    &sc->oas, 0, "Output address width");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "streams", CTLFLAG_RD,
	    &sc->num_streams, 0, "Number of streams");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "supports_bypass", CTLFLAG_RD,
	    &sc->supports_bypass, 0, "Hardware reports bypass support");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "four_level", CTLFLAG_RD,
	    &sc->four_level, 0, "Four-level translation supported");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "locked", CTLFLAG_RD,
	    &sc->locked, 0, "DART is locked by firmware");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "bypass",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    apple_dart_sysctl_bypass, "I",
	    "Enable (1) or disable (0) bypass for all streams");

	device_printf(dev,
	    "DART [page_shift=%u, %u streams, bypass=%d, four_level=%d, "
	    "locked=%d, ias=%u, oas=%u]\n", sc->page_shift, sc->num_streams,
	    sc->supports_bypass, sc->four_level, sc->locked, sc->ias,
	    sc->oas);
	return (0);

fail_irq:
	bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid, sc->irq_res);
	sc->irq_res = NULL;
	sc->irq_rid = -1;
fail_lock:
	mtx_destroy(&sc->lock);
fail_regs:
	bus_release_resource(dev, SYS_RES_MEMORY, 0, sc->regs_res);
	sc->regs_res = NULL;
	return (error);
}

static int
apple_dart_detach(device_t dev)
{
	struct apple_dart *sc;
	int error;

	sc = device_get_softc(dev);

	OF_device_unregister_xref(OF_xref_from_node(ofw_bus_get_node(dev)),
	    dev);

	if (sc->irq_cookie != NULL) {
		bus_teardown_intr(dev, sc->irq_res, sc->irq_cookie);
		sc->irq_cookie = NULL;
	}
	if (sc->irq_res != NULL) {
		bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid,
		    sc->irq_res);
		sc->irq_res = NULL;
	}
	if (sc->regs_res != NULL) {
		if (!sc->locked) {
			mtx_lock_spin(&sc->lock);
			error = apple_dart_hw_reset_locked(sc);
			mtx_unlock_spin(&sc->lock);
			if (error != 0)
				device_printf(dev,
				    "hardware reset on detach failed: %d\n",
				    error);
		}
		bus_release_resource(dev, SYS_RES_MEMORY, 0, sc->regs_res);
		sc->regs_res = NULL;
	}
	mtx_destroy(&sc->lock);
	return (0);
}

static int
apple_dart_sysctl_bypass(SYSCTL_HANDLER_ARGS)
{
	struct apple_dart *sc = arg1;
	int error, val;

	val = sc->bypass_enabled;
	error = sysctl_handle_int(oidp, &val, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (val != 0 && val != 1)
		return (EINVAL);
	if (val == sc->bypass_enabled)
		return (0);
	if (val)
		return (apple_dart_enable_bypass(sc));
	return (apple_dart_disable_dma(sc));
}

bool
apple_dart_is_locked(struct apple_dart *dart)
{
	return (dart->locked != 0);
}

bool
apple_dart_supports_bypass(struct apple_dart *dart)
{
	return (dart->supports_bypass != 0);
}

int
apple_dart_enable_bypass(struct apple_dart *dart)
{
	struct apple_dart *sc = dart;
	u_int sid;
	int error;

	if (sc == NULL)
		return (EINVAL);
	if (sc->locked)
		return (EPERM);
	if (!sc->supports_bypass || sc->hw->tcr_bypass == 0)
		return (EOPNOTSUPP);

	mtx_lock_spin(&sc->lock);
	apple_dart_enable_streams_locked(sc);
	for (sid = 0; sid < sc->num_streams; sid++)
		DART_WRITE(sc, apple_dart_tcr_reg(sc, sid),
		    sc->hw->tcr_bypass);
	error = apple_dart_flush_all_locked(sc);
	if (error == 0)
		sc->bypass_enabled = 1;
	mtx_unlock_spin(&sc->lock);

	if (error != 0)
		device_printf(sc->dev,
		    "bypass enable TLB flush failed: %d\n", error);
	return (error);
}

int
apple_dart_disable_dma(struct apple_dart *dart)
{
	struct apple_dart *sc = dart;
	int error;

	if (sc == NULL)
		return (EINVAL);
	if (sc->locked)
		return (EPERM);

	mtx_lock_spin(&sc->lock);
	apple_dart_disable_streams_locked(sc);
	error = apple_dart_flush_all_locked(sc);
	if (error == 0)
		sc->bypass_enabled = 0;
	mtx_unlock_spin(&sc->lock);

	if (error != 0)
		device_printf(sc->dev,
		    "disable TLB flush failed: %d\n", error);
	return (error);
}

struct apple_dart *
apple_dart_from_phandle(phandle_t xref)
{
	device_t dev;

	dev = OF_device_from_xref(xref);
	if (dev == NULL || device_get_driver(dev) != &apple_dart_driver)
		return (NULL);

	return (device_get_softc(dev));
}

static device_method_t apple_dart_methods[] = {
	DEVMETHOD(device_probe, apple_dart_probe),
	DEVMETHOD(device_attach, apple_dart_attach),
	DEVMETHOD(device_detach, apple_dart_detach),
	DEVMETHOD_END
};

static driver_t apple_dart_driver = {
	"apple_dart",
	apple_dart_methods,
	sizeof(struct apple_dart),
};

DRIVER_MODULE(apple_dart, simplebus, apple_dart_driver, 0, 0);
MODULE_DEPEND(apple_dart, apple_pmgr, 1, 1, 1);
MODULE_VERSION(apple_dart, 1);
