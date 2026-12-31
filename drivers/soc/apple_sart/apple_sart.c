/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple SART (DMA address filter) driver for FreeBSD.
 *
 * Ported from the Asahi Linux driver:
 *   drivers/soc/apple/sart.c
 *   Copyright (C) The Asahi Linux Contributors
 *   SPDX-License-Identifier: GPL-2.0-only OR MIT
 *
 * The upstream file is dual-licensed; this port reuses it under the MIT
 * option.  The upstream MIT permission notice follows:
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Apple SART is a simple address filter for some DMA transactions.  Regions
 * of physical memory must be added to the SART's allow list before any DMA
 * can target them.  Unlike a proper IOMMU no remapping can be done and
 * special support in the consumer driver is required since not all DMA
 * transactions of a single device are subject to SART filtering.
 *
 * FreeBSD port note: attach powers on the PMGR power domain(s) listed in the
 * SART node's DT "power-domains" property through apple_pmgr.  There is no
 * runtime PM or refcounting in this driver and domains are not powered off
 * on detach (they may be shared with the ANS2 mailbox and NVMe controller).
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/eventhandler.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/stdint.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "apple_pmgr.h"
#include "apple_sart.h"

#define	APPLE_SART_MAX_ENTRIES	16
#define	APPLE_SART_PAGE_SHIFT	12

/* SARTv0 registers (T8015) */
#define	SART0_CONFIG(idx)		(0x00 + 4 * (idx))
#define	SART0_PADDR(idx)		(0x40 + 4 * (idx))
#define	SART0_CONFIG_FLAGS_SHIFT	24
#define	SART0_CONFIG_FLAGS_MASK	0x1fU
#define	SART0_CONFIG_SIZE_MASK		0x7ffffU
#define	SART0_FLAGS_ALLOW		0xfU

/* SARTv2 registers (T8103 / M1, T8112 / M2, ...) */
#define	SART2_CONFIG(idx)		(0x00 + 4 * (idx))
#define	SART2_PADDR(idx)		(0x40 + 4 * (idx))
#define	SART2_CONFIG_FLAGS_SHIFT	24
#define	SART2_CONFIG_FLAGS_MASK	0xffU
#define	SART2_CONFIG_SIZE_MASK		0xffffffU
#define	SART2_FLAGS_ALLOW		0xffU

/* SARTv3 registers (T6000 / M1 Pro/Max, T6020, ...) */
#define	SART3_CONFIG(idx)		(0x00 + 4 * (idx))
#define	SART3_PADDR(idx)		(0x40 + 4 * (idx))
#define	SART3_SIZE(idx)			(0x80 + 4 * (idx))
#define	SART3_FLAGS_SHIFT		0
#define	SART3_FLAGS_MASK		0xffU
#define	SART3_SIZE_MASK			0x3fffffffU
#define	SART3_FLAGS_ALLOW		0xffU

struct apple_sart_ops {
	void (*get_entry)(struct apple_sart *sart, int index, uint8_t *flags,
	    vm_paddr_t *paddr, size_t *size);
	void (*set_entry)(struct apple_sart *sart, int index, uint8_t flags,
	    uint32_t paddr_shifted, uint32_t size_shifted);
	uint8_t flags_allow;
	unsigned int size_shift;
	unsigned int paddr_shift;
	uint32_t size_max;
};

struct apple_sart {
	device_t		dev;
	struct resource		*regs_res;
	bus_space_tag_t		bst;
	bus_space_handle_t	bsh;
	const struct apple_sart_ops *ops;
	unsigned long		protected_entries;
	unsigned long		used_entries;
	struct mtx		mtx;
	eventhandler_tag	shutdown_tag;
};

#define	SART_READ(sc, reg) \
	bus_space_read_4((sc)->bst, (sc)->bsh, (reg))
#define	SART_WRITE(sc, reg, val) \
	bus_space_write_4((sc)->bst, (sc)->bsh, (reg), (val))

static int apple_sart_probe(device_t dev);
static int apple_sart_attach(device_t dev);
static int apple_sart_detach(device_t dev);

static void
sart0_get_entry(struct apple_sart *sart, int index, uint8_t *flags,
    vm_paddr_t *paddr, size_t *size)
{
	uint32_t cfg;

	cfg = SART_READ(sart, SART0_CONFIG(index));
	*flags = (uint8_t)((cfg >> SART0_CONFIG_FLAGS_SHIFT) &
	    SART0_CONFIG_FLAGS_MASK);
	*size = (size_t)(cfg & SART0_CONFIG_SIZE_MASK) << APPLE_SART_PAGE_SHIFT;
	*paddr = (vm_paddr_t)SART_READ(sart, SART0_PADDR(index))
	    << APPLE_SART_PAGE_SHIFT;
}

static void
sart0_set_entry(struct apple_sart *sart, int index, uint8_t flags,
    uint32_t paddr_shifted, uint32_t size_shifted)
{
	uint32_t cfg;

	cfg = ((uint32_t)(flags & SART0_CONFIG_FLAGS_MASK)
	    << SART0_CONFIG_FLAGS_SHIFT) |
	    (size_shifted & SART0_CONFIG_SIZE_MASK);
	SART_WRITE(sart, SART0_PADDR(index), paddr_shifted);
	SART_WRITE(sart, SART0_CONFIG(index), cfg);
}

static const struct apple_sart_ops sart_ops_v0 = {
	.get_entry = sart0_get_entry,
	.set_entry = sart0_set_entry,
	.flags_allow = SART0_FLAGS_ALLOW,
	.size_shift = APPLE_SART_PAGE_SHIFT,
	.paddr_shift = APPLE_SART_PAGE_SHIFT,
	.size_max = SART0_CONFIG_SIZE_MASK,
};

static void
sart2_get_entry(struct apple_sart *sart, int index, uint8_t *flags,
    vm_paddr_t *paddr, size_t *size)
{
	uint32_t cfg;

	cfg = SART_READ(sart, SART2_CONFIG(index));
	*flags = (uint8_t)((cfg >> SART2_CONFIG_FLAGS_SHIFT) &
	    SART2_CONFIG_FLAGS_MASK);
	*size = (size_t)(cfg & SART2_CONFIG_SIZE_MASK) << APPLE_SART_PAGE_SHIFT;
	*paddr = (vm_paddr_t)SART_READ(sart, SART2_PADDR(index))
	    << APPLE_SART_PAGE_SHIFT;
}

static void
sart2_set_entry(struct apple_sart *sart, int index, uint8_t flags,
    uint32_t paddr_shifted, uint32_t size_shifted)
{
	uint32_t cfg;

	cfg = ((uint32_t)(flags & SART2_CONFIG_FLAGS_MASK)
	    << SART2_CONFIG_FLAGS_SHIFT) |
	    (size_shifted & SART2_CONFIG_SIZE_MASK);
	SART_WRITE(sart, SART2_PADDR(index), paddr_shifted);
	SART_WRITE(sart, SART2_CONFIG(index), cfg);
}

static const struct apple_sart_ops sart_ops_v2 = {
	.get_entry = sart2_get_entry,
	.set_entry = sart2_set_entry,
	.flags_allow = SART2_FLAGS_ALLOW,
	.size_shift = APPLE_SART_PAGE_SHIFT,
	.paddr_shift = APPLE_SART_PAGE_SHIFT,
	.size_max = SART2_CONFIG_SIZE_MASK,
};

static void
sart3_get_entry(struct apple_sart *sart, int index, uint8_t *flags,
    vm_paddr_t *paddr, size_t *size)
{
	*flags = (uint8_t)((SART_READ(sart, SART3_CONFIG(index)) >>
	    SART3_FLAGS_SHIFT) & SART3_FLAGS_MASK);
	*size = (size_t)(SART_READ(sart, SART3_SIZE(index)) &
	    SART3_SIZE_MASK) << APPLE_SART_PAGE_SHIFT;
	*paddr = (vm_paddr_t)SART_READ(sart, SART3_PADDR(index))
	    << APPLE_SART_PAGE_SHIFT;
}

static void
sart3_set_entry(struct apple_sart *sart, int index, uint8_t flags,
    uint32_t paddr_shifted, uint32_t size_shifted)
{
	SART_WRITE(sart, SART3_PADDR(index), paddr_shifted);
	SART_WRITE(sart, SART3_SIZE(index),
	    size_shifted & SART3_SIZE_MASK);
	SART_WRITE(sart, SART3_CONFIG(index),
	    (uint32_t)flags << SART3_FLAGS_SHIFT);
}

static const struct apple_sart_ops sart_ops_v3 = {
	.get_entry = sart3_get_entry,
	.set_entry = sart3_set_entry,
	.flags_allow = SART3_FLAGS_ALLOW,
	.size_shift = APPLE_SART_PAGE_SHIFT,
	.paddr_shift = APPLE_SART_PAGE_SHIFT,
	.size_max = SART3_SIZE_MASK,
};

static driver_t apple_sart_driver;

static struct ofw_compat_data compat_data[] = {
	{ "apple,t8015-sart", (uintptr_t)&sart_ops_v0 },
	{ "apple,t8103-sart", (uintptr_t)&sart_ops_v2 },
	{ "apple,t6000-sart", (uintptr_t)&sart_ops_v3 },
	{ NULL, 0 }
};

static int
apple_sart_probe(device_t dev)
{
	const struct ofw_compat_data *cd;

	if (!ofw_bus_status_okay(dev))
		return (ENXIO);

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);

	device_set_desc(dev, "Apple SART DMA filter");
	return (BUS_PROBE_DEFAULT);
}

static int
apple_sart_program_entry(struct apple_sart *sart, int index, uint8_t flags,
    vm_paddr_t paddr, size_t size)
{
	vm_paddr_t paddr_shifted;
	size_t size_shifted;

	if ((paddr & ((1ULL << sart->ops->paddr_shift) - 1)) != 0)
		return (EINVAL);
	if ((size & ((1ULL << sart->ops->size_shift) - 1)) != 0)
		return (EINVAL);

	paddr_shifted = paddr >> sart->ops->paddr_shift;
	size_shifted = size >> sart->ops->size_shift;

	if (size_shifted > sart->ops->size_max)
		return (EINVAL);
	if (paddr_shifted > UINT32_MAX || size_shifted > UINT32_MAX)
		return (EINVAL);

	sart->ops->set_entry(sart, index, flags, (uint32_t)paddr_shifted,
	    (uint32_t)size_shifted);
	return (0);
}

static void
apple_sart_clear_entries(struct apple_sart *sart)
{
	int i;

	for (i = 0; i < APPLE_SART_MAX_ENTRIES; i++) {
		if ((sart->protected_entries & (1UL << i)) != 0)
			continue;
		sart->ops->set_entry(sart, i, 0, 0, 0);
	}
}

static void
apple_sart_shutdown(void *arg, int howto __unused)
{
	struct apple_sart *sart = arg;

	mtx_lock(&sart->mtx);
	apple_sart_clear_entries(sart);
	sart->used_entries = 0;
	mtx_unlock(&sart->mtx);
}

static int
apple_sart_attach(device_t dev)
{
	const struct ofw_compat_data *cd;
	struct apple_sart *sart;
	phandle_t node, xref;
	uint8_t flags;
	vm_paddr_t paddr;
	size_t size;
	int error, i, rid;

	sart = device_get_softc(dev);
	sart->dev = dev;

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);
	sart->ops = (const struct apple_sart_ops *)cd->ocd_data;

	node = ofw_bus_get_node(dev);
	error = apple_pmgr_power_on_consumer(dev);
	if (error != 0) {
		device_printf(dev, "failed to power on PMGR domain(s): %d\n",
		    error);
		return (error);
	}

	rid = 0;
	sart->regs_res = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	if (sart->regs_res == NULL) {
		device_printf(dev, "could not allocate memory resource\n");
		return (ENXIO);
	}
	sart->bst = rman_get_bustag(sart->regs_res);
	sart->bsh = rman_get_bushandle(sart->regs_res);

	mtx_init(&sart->mtx, "apple_sart", NULL, MTX_DEF);

	for (i = 0; i < APPLE_SART_MAX_ENTRIES; i++) {
		sart->ops->get_entry(sart, i, &flags, &paddr, &size);
		if (flags == 0)
			continue;

		device_printf(dev,
		    "protected entry %02d: flags=0x%02x paddr=0x%jx "
		    "size=0x%jx\n", i, flags, (uintmax_t)paddr,
		    (uintmax_t)size);
		sart->protected_entries |= 1UL << i;
	}

	xref = OF_xref_from_node(node);
	OF_device_register_xref(xref, dev);

	sart->shutdown_tag = EVENTHANDLER_REGISTER(shutdown_final,
	    apple_sart_shutdown, sart, SHUTDOWN_PRI_DEFAULT);

	return (0);
}

static int
apple_sart_detach(device_t dev)
{
	struct apple_sart *sart;

	sart = device_get_softc(dev);

	if (sart->shutdown_tag != NULL)
		EVENTHANDLER_DEREGISTER(shutdown_final, sart->shutdown_tag);

	mtx_lock(&sart->mtx);
	apple_sart_clear_entries(sart);
	sart->used_entries = 0;
	mtx_unlock(&sart->mtx);

	OF_device_unregister_xref(OF_xref_from_node(ofw_bus_get_node(dev)),
	    dev);

	if (sart->regs_res != NULL)
		bus_release_resource(dev, SYS_RES_MEMORY, 0, sart->regs_res);
	mtx_destroy(&sart->mtx);

	return (0);
}

int
apple_sart_add_allowed_region(struct apple_sart *sart, vm_paddr_t paddr,
    size_t size)
{
	int error, i;

	mtx_lock(&sart->mtx);

	for (i = 0; i < APPLE_SART_MAX_ENTRIES; i++) {
		if ((sart->protected_entries & (1UL << i)) != 0)
			continue;
		if ((sart->used_entries & (1UL << i)) != 0)
			continue;

		sart->used_entries |= 1UL << i;
		error = apple_sart_program_entry(sart, i,
		    sart->ops->flags_allow, paddr, size);
		if (error != 0) {
			sart->used_entries &= ~(1UL << i);
			mtx_unlock(&sart->mtx);
			return (error);
		}
		mtx_unlock(&sart->mtx);
		return (0);
	}

	mtx_unlock(&sart->mtx);
	device_printf(sart->dev,
	    "no free entries for DMA region 0x%jx..0x%jx\n",
	    (uintmax_t)paddr, (uintmax_t)(paddr + size - 1));
	return (EBUSY);
}

int
apple_sart_remove_allowed_region(struct apple_sart *sart, vm_paddr_t paddr,
    size_t size)
{
	uint8_t flags;
	vm_paddr_t epaddr;
	size_t esize;
	int i;

	mtx_lock(&sart->mtx);

	for (i = 0; i < APPLE_SART_MAX_ENTRIES; i++) {
		if ((sart->protected_entries & (1UL << i)) != 0)
			continue;

		sart->ops->get_entry(sart, i, &flags, &epaddr, &esize);
		if (epaddr != paddr || esize != size)
			continue;

		sart->ops->set_entry(sart, i, 0, 0, 0);
		sart->used_entries &= ~(1UL << i);
		mtx_unlock(&sart->mtx);
		return (0);
	}

	mtx_unlock(&sart->mtx);
	device_printf(sart->dev,
	    "DMA region 0x%jx..0x%jx not found\n",
	    (uintmax_t)paddr, (uintmax_t)(paddr + size - 1));
	return (EINVAL);
}

struct apple_sart *
apple_sart_from_phandle(phandle_t xref)
{
	device_t dev;

	dev = OF_device_from_xref(xref);
	if (dev == NULL || device_get_driver(dev) != &apple_sart_driver)
		return (NULL);

	return (device_get_softc(dev));
}

static device_method_t apple_sart_methods[] = {
	DEVMETHOD(device_probe, apple_sart_probe),
	DEVMETHOD(device_attach, apple_sart_attach),
	DEVMETHOD(device_detach, apple_sart_detach),
	DEVMETHOD_END
};

static driver_t apple_sart_driver = {
	"apple_sart",
	apple_sart_methods,
	sizeof(struct apple_sart),
};

DRIVER_MODULE(apple_sart, simplebus, apple_sart_driver, 0, 0);
MODULE_DEPEND(apple_sart, apple_pmgr, 1, 1, 1);
MODULE_VERSION(apple_sart, 1);
