/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple ANS2 NVMe platform controller driver for FreeBSD (initial
 * foundation).
 *
 * This is an independent clean-room implementation written for FreeBSD
 * from the documented Apple ANS2 hardware behaviour and the NVMe
 * specification.  The Asahi Linux drivers/nvme/host/apple.c (GPL-2.0) and
 * U-Boot drivers/nvme/nvme_apple.c (GPL-2.0+) are used only as factual
 * references for register offsets, bit positions, boot-status values,
 * queue/tag geometry and descriptor layout; no source code is copied.
 * Project code is BSD-2-Clause.
 *
 * Scope of this first version (conservative attach only):
 *  - probes enabled "apple,t8103-nvme-ans2" / "apple,nvme-ans2" DT nodes;
 *  - powers the PMGR power domains listed in the node's "power-domains"
 *    property via apple_pmgr_power_on_consumer();
 *  - maps the two MMIO windows named "nvme" and "ans" (reg-names);
 *  - allocates the single interrupt resource without installing a handler
 *    (no interrupt is consumed or acknowledged yet);
 *  - resolves the "apple,sart" phandle (ANS2 uses SART, not DART, for its
 *    DMA allow-list), the "mboxes" ASC mailbox provider and the PMGR reset
 *    handle (acquired only; never asserted/deasserted here);
 *  - provides the RTKit shmem_setup/shmem_destroy callbacks using coherent
 *    busdma memory registered in SART, ready for a later explicit boot path;
 *  - exposes read-only diagnostic sysctls for the boot status, coproc
 *    control and NVMe capabilities registers plus the MMIO bases/sizes.
 *
 * Deliberately NOT implemented in this version:
 *  - no apple_rtkit_init()/boot()/wake()/shutdown() call, so no mailbox
 *    interrupt/taskqueue is started and no RTKit protocol message is sent;
 *  - no reset assert/deassert, no coproc RUN write, no ANS/NVMe register
 *    writes and no queue/NVMMU/TCB programming or command submission;
 *  - no NVMe controller initialization, namespace/disk attachment or
 *    shutdown handler.
 *
 * Prerequisites (all resolved in attach and loaded before apple_ans):
 *  - PMGR pwrstate provider (apple_pmgr) must have attached so the
 *    power-domains and reset phandles resolve;
 *  - SART (apple_sart) and the ASC mailbox (apple_mailbox) providers must
 *    have attached; FreeBSD has no deferred probe, so load
 *    apple_pmgr, apple_sart, apple_mailbox, apple_rtkit, then apple_ans.
 *
 * QEMU virt has no Apple ANS2/PMGR/SART/mailbox nodes, so only compilation
 * and module load/unload have been exercised; none of the MMIO, PMGR, SART,
 * mailbox, reset, DMA or RTKit paths have run on hardware.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/rman.h>
#include <sys/sysctl.h>
#include <sys/types.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/hwreset/hwreset.h>
#include <dev/nvme/nvme.h>
#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "apple_ans.h"
#include "apple_ans_desc.h"
#include "apple_mailbox.h"
#include "apple_pmgr.h"
#include "apple_rtkit.h"
#include "apple_sart.h"

MALLOC_DEFINE(M_APPLE_ANS, "apple_ans", "Apple ANS2 NVMe allocations");

struct apple_ans_dma {
	bus_dma_tag_t		tag;
	bus_dmamap_t		map;
	void			*vaddr;
	vm_paddr_t		paddr;
	size_t			size;	/* page-rounded allocation size */
};

struct apple_ans_softc {
	device_t		dev;
	struct resource		*nvme_res;
	struct resource		*ans_res;
	struct resource		*irq_res;
	int			nvme_rid;
	int			ans_rid;
	int			irq_rid;
	bus_space_tag_t		nvme_bst;
	bus_space_handle_t	nvme_bsh;
	bus_space_tag_t		ans_bst;
	bus_space_handle_t	ans_bsh;
	uint64_t		nvme_base;
	uint64_t		nvme_size;
	uint64_t		ans_base;
	uint64_t		ans_size;
	uint64_t		irq;
	struct apple_sart	*sart;
	struct apple_mbox	*mbox;
	hwreset_t		reset;
	const struct apple_rtkit_ops *rtkit_ops;
};

struct apple_ans_load_result {
	int			error;
	int			nsegs;
	vm_paddr_t		paddr;
	bus_size_t		len;
};

static void
apple_ans_dma_load_cb(void *arg, bus_dma_segment_t *segs, int nsegs,
    int error)
{
	struct apple_ans_load_result *res;

	res = arg;
	res->error = error;
	res->nsegs = nsegs;
	if (error == 0 && nsegs > 0) {
		res->paddr = segs[0].ds_addr;
		res->len = segs[0].ds_len;
	}
}

static int
apple_ans_shmem_setup(void *cookie, struct apple_rtkit_shmem *bfr)
{
	struct apple_ans_softc *sc;
	struct apple_ans_dma *dma;
	struct apple_ans_load_result res;
	bus_dma_tag_t tag;
	bus_dmamap_t map;
	size_t alloc_size;
	void *vaddr;
	int error;

	sc = cookie;
	if (sc == NULL || bfr == NULL)
		return (EINVAL);
	/*
	 * Preserve the Asahi contract: the coprocessor asks for a fresh
	 * buffer (iova == 0) of nonzero size; we choose the device address
	 * and register it in SART.  An existing iova is not supported yet.
	 */
	if (bfr->iova != 0 || bfr->size == 0)
		return (EINVAL);
	if (sc->sart == NULL)
		return (ENODEV);
	if (bfr->size > (size_t)-1 - PAGE_MASK)
		return (EINVAL);
	alloc_size = round_page(bfr->size);

	dma = malloc(sizeof(*dma), M_APPLE_ANS, M_WAITOK | M_ZERO);

	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), PAGE_SIZE, 0,
	    BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL, alloc_size, 1,
	    alloc_size, BUS_DMA_COHERENT, NULL, NULL, &tag);
	if (error != 0) {
		device_printf(sc->dev,
		    "shmem: bus_dma_tag_create(%zu) failed: %d\n",
		    alloc_size, error);
		free(dma, M_APPLE_ANS);
		return (error);
	}

	vaddr = NULL;
	map = NULL;
	error = bus_dmamem_alloc(tag, &vaddr,
	    BUS_DMA_COHERENT | BUS_DMA_ZERO | BUS_DMA_WAITOK, &map);
	if (error != 0) {
		device_printf(sc->dev,
		    "shmem: bus_dmamem_alloc(%zu) failed: %d\n",
		    alloc_size, error);
		bus_dma_tag_destroy(tag);
		free(dma, M_APPLE_ANS);
		return (error);
	}

	memset(&res, 0, sizeof(res));
	error = bus_dmamap_load(tag, map, vaddr, alloc_size,
	    apple_ans_dma_load_cb, &res, BUS_DMA_WAITOK);
	if (error != 0) {
		device_printf(sc->dev,
		    "shmem: bus_dmamap_load(%zu) failed: %d\n",
		    alloc_size, error);
		goto fail_mem;
	}
	if (res.error != 0 || res.nsegs != 1 || res.len < alloc_size) {
		error = (res.error != 0) ? res.error : EFAULT;
		device_printf(sc->dev,
		    "shmem: unusable DMA mapping (err=%d nsegs=%d len=%ju "
		    "need=%zu)\n", res.error, res.nsegs,
		    (uintmax_t)res.len, alloc_size);
		bus_dmamap_unload(tag, map);
		goto fail_mem;
	}
	if ((res.paddr & (PAGE_SIZE - 1)) != 0) {
		device_printf(sc->dev,
		    "shmem: unaligned DMA address 0x%jx\n",
		    (uintmax_t)res.paddr);
		error = EINVAL;
		bus_dmamap_unload(tag, map);
		goto fail_mem;
	}

	error = apple_sart_add_allowed_region(sc->sart, res.paddr,
	    alloc_size);
	if (error != 0) {
		device_printf(sc->dev,
		    "shmem: SART add [0x%jx..0x%jx] failed: %d\n",
		    (uintmax_t)res.paddr,
		    (uintmax_t)(res.paddr + alloc_size - 1), error);
		bus_dmamap_unload(tag, map);
		goto fail_mem;
	}

	dma->tag = tag;
	dma->map = map;
	dma->vaddr = vaddr;
	dma->paddr = res.paddr;
	dma->size = alloc_size;

	bfr->buffer = vaddr;
	bfr->iova = (uint64_t)res.paddr;
	bfr->private = dma;
	return (0);

fail_mem:
	bus_dmamem_free(tag, vaddr, map);
	bus_dma_tag_destroy(tag);
	free(dma, M_APPLE_ANS);
	return (error);
}

static void
apple_ans_shmem_destroy(void *cookie, struct apple_rtkit_shmem *bfr)
{
	struct apple_ans_softc *sc;
	struct apple_ans_dma *dma;
	int error;

	sc = cookie;
	if (bfr == NULL || bfr->private == NULL)
		return;
	dma = bfr->private;

	if (sc != NULL && sc->sart != NULL) {
		error = apple_sart_remove_allowed_region(sc->sart, dma->paddr,
		    dma->size);
		if (error != 0) {
			device_printf(sc->dev,
			    "shmem: SART remove [0x%jx..0x%jx] failed: %d\n",
			    (uintmax_t)dma->paddr,
			    (uintmax_t)(dma->paddr + dma->size - 1), error);
		}
	}
	if (dma->map != NULL)
		bus_dmamap_unload(dma->tag, dma->map);
	if (dma->vaddr != NULL) {
		bus_dmamem_free(dma->tag, dma->vaddr, dma->map);
		dma->vaddr = NULL;
		dma->map = NULL;
	}
	if (dma->tag != NULL) {
		error = bus_dma_tag_destroy(dma->tag);
		if (error != 0)
			device_printf(sc->dev,
			    "shmem: bus_dma_tag_destroy failed: %d\n", error);
		dma->tag = NULL;
	}
	free(dma, M_APPLE_ANS);

	bfr->buffer = NULL;
	bfr->iova = 0;
	bfr->private = NULL;
}

/*
 * RTKit operations for a future explicit ANS2 boot path.  They are not
 * invoked yet because attach does not create an RTKit instance.
 */
static const struct apple_rtkit_ops apple_ans_rtkit_ops = {
	.shmem_setup = apple_ans_shmem_setup,
	.shmem_destroy = apple_ans_shmem_destroy,
};

static int
apple_ans_sysctl_boot_status(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	uint32_t val;

	sc = arg1;
	if (req->newptr != NULL)
		return (EPERM);
	if (sc->ans_res == NULL)
		return (ENXIO);
	val = bus_space_read_4(sc->ans_bst, sc->ans_bsh,
	    APPLE_ANS_BOOT_STATUS);
	return (SYSCTL_OUT(req, &val, sizeof(val)));
}

static int
apple_ans_sysctl_coproc_ctrl(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	uint32_t val;

	sc = arg1;
	if (req->newptr != NULL)
		return (EPERM);
	if (sc->ans_res == NULL)
		return (ENXIO);
	val = bus_space_read_4(sc->ans_bst, sc->ans_bsh,
	    APPLE_ANS_COPROC_CPU_CONTROL);
	return (SYSCTL_OUT(req, &val, sizeof(val)));
}

static int
apple_ans_sysctl_nvme_cap(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	uint64_t cap;

	sc = arg1;
	if (req->newptr != NULL)
		return (EPERM);
	if (sc->nvme_res == NULL)
		return (ENXIO);
	cap = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    offsetof(struct nvme_registers, cap_lo));
	cap |= (uint64_t)bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    offsetof(struct nvme_registers, cap_hi)) << 32;
	return (SYSCTL_OUT(req, &cap, sizeof(cap)));
}

static struct ofw_compat_data compat_data[] = {
	{ "apple,t8103-nvme-ans2", 1 },
	{ "apple,nvme-ans2", 1 },
	{ NULL, 0 }
};

static int
apple_ans_probe(device_t dev)
{
	const struct ofw_compat_data *cd;

	if (!ofw_bus_status_okay(dev))
		return (ENXIO);

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);

	device_set_desc(dev, "Apple ANS2 NVMe controller (foundation)");
	return (BUS_PROBE_DEFAULT);
}

static int
apple_ans_attach(device_t dev)
{
	struct apple_ans_softc *sc;
	struct resource *res;
	struct sysctl_ctx_list *ctx;
	struct sysctl_oid_list *children;
	phandle_t node;
	pcell_t xref;
	ssize_t len;
	int error, rid;

	sc = device_get_softc(dev);
	sc->dev = dev;
	sc->nvme_rid = -1;
	sc->ans_rid = -1;
	sc->irq_rid = -1;
	sc->rtkit_ops = &apple_ans_rtkit_ops;

	node = ofw_bus_get_node(dev);

	/*
	 * Bring up the consumer's PMGR domains (T8103: ans2 and apcie_st)
	 * before touching the windows.  Domains are not powered off on
	 * detach or on later attach failures (no refcounting; shared with
	 * the SART/mailbox).
	 */
	error = apple_pmgr_power_on_consumer(dev);
	if (error != 0) {
		device_printf(dev,
		    "failed to power on PMGR domain(s): %d\n", error);
		return (error);
	}

	rid = -1;
	error = ofw_bus_find_string_index(node, "reg-names", "nvme", &rid);
	if (error != 0) {
		device_printf(dev, "missing nvme reg entry\n");
		return (error);
	}
	sc->nvme_rid = rid;
	res = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->nvme_rid,
	    RF_ACTIVE);
	if (res == NULL) {
		device_printf(dev, "could not allocate nvme memory resource\n");
		error = ENXIO;
		goto fail;
	}
	sc->nvme_res = res;
	sc->nvme_bst = rman_get_bustag(res);
	sc->nvme_bsh = rman_get_bushandle(res);
	sc->nvme_base = (uint64_t)rman_get_start(res);
	sc->nvme_size = (uint64_t)rman_get_size(res);
	if (sc->nvme_size < APPLE_ANS_NVME_WINDOW_MIN) {
		device_printf(dev, "nvme window too small: 0x%jx\n",
		    (uintmax_t)sc->nvme_size);
		error = ENXIO;
		goto fail;
	}

	rid = -1;
	error = ofw_bus_find_string_index(node, "reg-names", "ans", &rid);
	if (error != 0) {
		device_printf(dev, "missing ans reg entry\n");
		goto fail;
	}
	sc->ans_rid = rid;
	res = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->ans_rid,
	    RF_ACTIVE);
	if (res == NULL) {
		device_printf(dev, "could not allocate ans memory resource\n");
		error = ENXIO;
		goto fail;
	}
	sc->ans_res = res;
	sc->ans_bst = rman_get_bustag(res);
	sc->ans_bsh = rman_get_bushandle(res);
	sc->ans_base = (uint64_t)rman_get_start(res);
	sc->ans_size = (uint64_t)rman_get_size(res);
	if (sc->ans_size < APPLE_ANS_COPROC_WINDOW_MIN) {
		device_printf(dev, "ans window too small: 0x%jx\n",
		    (uintmax_t)sc->ans_size);
		error = ENXIO;
		goto fail;
	}

	/* Allocate the IRQ resource only; no handler is installed yet. */
	rid = 0;
	res = bus_alloc_resource_any(dev, SYS_RES_IRQ, &rid,
	    RF_ACTIVE | RF_SHAREABLE);
	if (res == NULL) {
		device_printf(dev, "could not allocate IRQ resource\n");
		error = ENXIO;
		goto fail;
	}
	sc->irq_res = res;
	sc->irq_rid = rid;
	sc->irq = (uint64_t)rman_get_start(res);

	/* ANS2 uses SART (not DART) for the coprocessor DMA allow-list. */
	xref = 0;
	len = OF_getencprop(node, "apple,sart", &xref, sizeof(xref));
	if (len != (ssize_t)sizeof(xref)) {
		device_printf(dev, "missing/invalid apple,sart phandle\n");
		error = ENXIO;
		goto fail;
	}
	sc->sart = apple_sart_from_phandle(xref);
	if (sc->sart == NULL) {
		device_printf(dev,
		    "SART provider phandle 0x%x not attached "
		    "(load apple_sart before apple_ans)\n", xref);
		error = ENXIO;
		goto fail;
	}

	sc->mbox = apple_mbox_get(dev, 0);
	if (sc->mbox == NULL) {
		device_printf(dev,
		    "mailbox provider not attached "
		    "(load apple_mailbox before apple_ans)\n");
		error = ENXIO;
		goto fail;
	}

	/*
	 * Acquire the PMGR reset handle for a later explicit boot/recovery
	 * path; do not assert/deassert it during attach.
	 */
	error = hwreset_get_by_ofw_idx(dev, node, 0, &sc->reset);
	if (error != 0) {
		device_printf(dev,
		    "could not acquire reset handle: %d "
		    "(load apple_pmgr before apple_ans)\n", error);
		goto fail;
	}

	ctx = device_get_sysctl_ctx(dev);
	children = SYSCTL_CHILDREN(device_get_sysctl_tree(dev));
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "nvme_base", CTLFLAG_RD,
	    &sc->nvme_base, 0, "NVMe register window base");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "nvme_size", CTLFLAG_RD,
	    &sc->nvme_size, 0, "NVMe register window size");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "ans_base", CTLFLAG_RD,
	    &sc->ans_base, 0, "ANS/ASC coprocessor window base");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "ans_size", CTLFLAG_RD,
	    &sc->ans_size, 0, "ANS/ASC coprocessor window size");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "irq", CTLFLAG_RD,
	    &sc->irq, 0, "Allocated IRQ resource start");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "boot_status",
	    CTLTYPE_U32 | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_boot_status, "IU",
	    "ANS boot status register (read-only)");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "coproc_ctrl",
	    CTLTYPE_U32 | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_coproc_ctrl, "IU",
	    "ANS coprocessor CPU control register (read-only)");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "nvme_cap",
	    CTLTYPE_U64 | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_nvme_cap, "QU",
	    "NVMe controller capabilities register (read-only)");

	device_printf(dev,
	    "ANS2 foundation attached: nvme=0x%jx+0x%jx ans=0x%jx+0x%jx "
	    "irq=%ju; SART/mailbox/reset resolved; "
	    "RTKit boot, reset and queue programming NOT started\n",
	    (uintmax_t)sc->nvme_base, (uintmax_t)sc->nvme_size,
	    (uintmax_t)sc->ans_base, (uintmax_t)sc->ans_size,
	    (uintmax_t)sc->irq);
	return (0);

fail:
	if (sc->reset != NULL) {
		hwreset_release(sc->reset);
		sc->reset = NULL;
	}
	if (sc->irq_res != NULL) {
		bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid,
		    sc->irq_res);
		sc->irq_res = NULL;
	}
	if (sc->ans_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->ans_rid,
		    sc->ans_res);
		sc->ans_res = NULL;
	}
	if (sc->nvme_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->nvme_rid,
		    sc->nvme_res);
		sc->nvme_res = NULL;
	}
	sc->sart = NULL;
	sc->mbox = NULL;
	return (error);
}

static int
apple_ans_detach(device_t dev)
{
	struct apple_ans_softc *sc;

	sc = device_get_softc(dev);

	/*
	 * No RTKit instance or shmem buffers exist yet; a future boot path
	 * must free RTKit (which invokes shmem_destroy) before detach.
	 */
	if (sc->reset != NULL) {
		hwreset_release(sc->reset);
		sc->reset = NULL;
	}
	if (sc->irq_res != NULL) {
		bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid,
		    sc->irq_res);
		sc->irq_res = NULL;
	}
	if (sc->ans_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->ans_rid,
		    sc->ans_res);
		sc->ans_res = NULL;
	}
	if (sc->nvme_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->nvme_rid,
		    sc->nvme_res);
		sc->nvme_res = NULL;
	}
	sc->sart = NULL;
	sc->mbox = NULL;
	sc->rtkit_ops = NULL;
	return (0);
}

static device_method_t apple_ans_methods[] = {
	DEVMETHOD(device_probe,		apple_ans_probe),
	DEVMETHOD(device_attach,	apple_ans_attach),
	DEVMETHOD(device_detach,	apple_ans_detach),
	DEVMETHOD_END
};

static driver_t apple_ans_driver = {
	"apple_ans",
	apple_ans_methods,
	sizeof(struct apple_ans_softc),
};

DRIVER_MODULE(apple_ans, simplebus, apple_ans_driver, 0, 0);
MODULE_DEPEND(apple_ans, apple_pmgr, 1, 1, 1);
MODULE_DEPEND(apple_ans, apple_sart, 1, 1, 1);
MODULE_DEPEND(apple_ans, apple_mailbox, 1, 1, 1);
MODULE_DEPEND(apple_ans, apple_rtkit, 1, 1, 1);
MODULE_VERSION(apple_ans, 1);
