/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple ANS2 NVMe platform controller driver for FreeBSD (foundation
 * with an explicit opt-in RTKit boot/reset path).
 *
 * This is an independent clean-room implementation written for FreeBSD
 * from the documented Apple ANS2 hardware behaviour and the NVMe
 * specification.  The Asahi Linux drivers/nvme/host/apple.c (GPL-2.0) and
 * U-Boot drivers/nvme/nvme_apple.c (GPL-2.0+) are used only as factual
 * references for register offsets, bit positions, boot-status values,
 * queue/tag geometry and descriptor layout; no source code is copied.
 * Project code is BSD-2-Clause.
 *
 * Scope (conservative attach plus explicit opt-in boot/reset and
 * read-only admin/identify probe):
 *  - probes enabled "apple,t8103-nvme-ans2" / "apple,nvme-ans2" DT nodes;
 *  - powers the PMGR power domains listed in the node's "power-domains"
 *    property via apple_pmgr_power_on_consumer();
 *  - maps the two MMIO windows named "nvme" and "ans" (reg-names);
 *  - allocates the single interrupt resource without installing a handler
 *    (no interrupt is consumed or acknowledged yet);
 *  - resolves the "apple,sart" phandle (ANS2 uses SART, not DART, for its
 *    DMA allow-list), the "mboxes" ASC mailbox provider and the PMGR reset
 *    handle (acquired only; attach never asserts/deasserts it, the opt-in
 *    boot path may);
 *  - provides the RTKit shmem_setup/shmem_destroy callbacks using coherent
 *    busdma memory registered in SART, ready for the explicit opt-in boot
 *    path;
 *  - exposes read-only diagnostic sysctls for the boot status, coproc
 *    control and NVMe capabilities registers plus the MMIO bases/sizes;
 *  - provides an explicit opt-in boot/reset action via the
 *    dev.apple_ans.<unit>.boot sysctl (write 1): it initializes RTKit on
 *    demand, cleanly shuts down a running RTKit instance before asserting
 *    the PMGR reset, reinitializes RTKit while reset is held, deasserts
 *    reset, sets the coprocessor RUN bit and boots RTKit, then polls the
 *    NVMe boot-status register.  If the coprocessor CPU is already running
 *    while no RTKit instance is running, it uses the wake path instead of
 *    asserting reset underneath the firmware;
 *  - provides an explicit opt-in admin queue/controller bring-up and
 *    read-only identify probe via dev.apple_ans.<unit>.probe (write 1,
 *    only after boot=1 has booted RTKit and the boot status is OK): it
 *    allocates coherent page-aligned admin SQ/CQ/TCB-array/identify
 *    buffers, adds them to SART, programs the T8103 linear SQ/NVMMU/admin
 *    queue registers and CC, waits for CSTS.RDY, then submits Identify
 *    Controller, Identify Active Namespace List and Identify Namespace
 *    commands using the pure helpers in apple_ans_desc.h, polled
 *    completions, CQ doorbell updates and NVMMU TCB invalidation.  Results
 *    are exposed through read-only sysctls.
 *
 * Deliberately NOT implemented in this version:
 *  - attach alone does not initialize RTKit, start the mailbox receive
 *    interrupt/taskqueue, send any RTKit protocol message, touch the reset
 *    or write any ANS/NVMe register; the boot and probe paths above only
 *    run after explicit writes to the opt-in sysctls;
 *  - no interrupt handler is installed; admin completions are polled only;
 *  - no IO queues, read/write disk commands, namespace/disk attachment,
 *    shutdown handler or suspend/resume; detach disables the controller
 *    if probe started it, frees admin buffers, cleans up an RTKit instance
 *    created by the opt-in path (clean shutdown, clear RUN, free).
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
 * mailbox, reset, DMA or RTKit paths have run on hardware.  The opt-in boot
 * path is untested until validated on hardware with user approval.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/rman.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/types.h>

#include <machine/bus.h>
#include <machine/clock.h>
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
	bool			loaded;
	bool			sart_registered;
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
	struct apple_rtkit	*rtk;
	struct sx		lock;
	struct sysctl_ctx_list	sysctl_ctx;
	int			boot_result;
	uint32_t		last_boot_status;
	bool			cpu_started;
	bool			detaching;
	struct apple_ans_queue_state admin_queue;
	struct apple_ans_dma	admin_sq;
	struct apple_ans_dma	admin_cq;
	struct apple_ans_dma	admin_tcbs;
	struct apple_ans_dma	admin_identify;
	bool			admin_allocated;
	bool			controller_enabled;
	bool			probe_complete;
	int			probe_result;
	uint32_t		last_cqe_status;
	uint64_t		ctrl_cap;
	uint32_t		ctrl_vid;
	uint32_t		ctrl_ssvid;
	uint32_t		ctrl_nn;
	uint32_t		ctrl_sqes;
	uint32_t		ctrl_cqes;
	char			ctrl_serial[21];
	char			ctrl_model[41];
	char			ctrl_firmware[9];
	uint32_t		nsid;
	uint64_t		ns_nsze;
	uint32_t		ns_lba_size;
	uint64_t		ns_capacity;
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

static void
apple_ans_dma_free(struct apple_ans_softc *sc, struct apple_ans_dma *dma,
    const char *what)
{
	int error;

	if (dma == NULL)
		return;
	if (dma->sart_registered) {
		if (sc != NULL && sc->sart != NULL) {
			error = apple_sart_remove_allowed_region(sc->sart,
			    dma->paddr, dma->size);
			if (error != 0)
				device_printf(sc->dev,
				    "%s: SART remove [0x%jx..0x%jx] "
				    "failed: %d\n", what,
				    (uintmax_t)dma->paddr,
				    (uintmax_t)(dma->paddr + dma->size - 1),
				    error);
		}
		dma->sart_registered = false;
	}
	if (dma->loaded) {
		bus_dmamap_unload(dma->tag, dma->map);
		dma->loaded = false;
	}
	if (dma->vaddr != NULL) {
		bus_dmamem_free(dma->tag, dma->vaddr, dma->map);
		dma->vaddr = NULL;
		dma->map = NULL;
	}
	if (dma->tag != NULL) {
		error = bus_dma_tag_destroy(dma->tag);
		if (error != 0)
			device_printf(sc->dev,
			    "%s: bus_dma_tag_destroy failed: %d\n",
			    what, error);
		dma->tag = NULL;
	}
	dma->paddr = 0;
	dma->size = 0;
}

static int
apple_ans_dma_alloc(struct apple_ans_softc *sc, size_t len, const char *what,
    struct apple_ans_dma *dma)
{
	struct apple_ans_load_result res;
	bus_dma_tag_t tag;
	bus_dmamap_t map;
	size_t alloc_size;
	void *vaddr;
	int error;

	memset(dma, 0, sizeof(*dma));
	if (sc == NULL || sc->sart == NULL || len == 0)
		return (EINVAL);
	if (len > (size_t)-1 - PAGE_MASK)
		return (EINVAL);
	alloc_size = round_page(len);

	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), PAGE_SIZE, 0,
	    BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL, alloc_size, 1,
	    alloc_size, BUS_DMA_COHERENT, NULL, NULL, &tag);
	if (error != 0) {
		device_printf(sc->dev,
		    "%s: bus_dma_tag_create(%zu) failed: %d\n",
		    what, alloc_size, error);
		return (error);
	}

	vaddr = NULL;
	map = NULL;
	error = bus_dmamem_alloc(tag, &vaddr,
	    BUS_DMA_COHERENT | BUS_DMA_ZERO | BUS_DMA_WAITOK, &map);
	if (error != 0) {
		device_printf(sc->dev,
		    "%s: bus_dmamem_alloc(%zu) failed: %d\n",
		    what, alloc_size, error);
		bus_dma_tag_destroy(tag);
		return (error);
	}

	memset(&res, 0, sizeof(res));
	error = bus_dmamap_load(tag, map, vaddr, alloc_size,
	    apple_ans_dma_load_cb, &res, BUS_DMA_WAITOK);
	if (error != 0) {
		device_printf(sc->dev,
		    "%s: bus_dmamap_load(%zu) failed: %d\n",
		    what, alloc_size, error);
		goto fail_mem;
	}
	if (res.error != 0 || res.nsegs != 1 || res.len < alloc_size) {
		error = (res.error != 0) ? res.error : EFAULT;
		device_printf(sc->dev,
		    "%s: unusable DMA mapping (err=%d nsegs=%d len=%ju "
		    "need=%zu)\n", what, res.error, res.nsegs,
		    (uintmax_t)res.len, alloc_size);
		bus_dmamap_unload(tag, map);
		goto fail_mem;
	}
	if ((res.paddr & (PAGE_SIZE - 1)) != 0) {
		device_printf(sc->dev,
		    "%s: unaligned DMA address 0x%jx\n",
		    what, (uintmax_t)res.paddr);
		error = EINVAL;
		bus_dmamap_unload(tag, map);
		goto fail_mem;
	}

	error = apple_sart_add_allowed_region(sc->sart, res.paddr,
	    alloc_size);
	if (error != 0) {
		device_printf(sc->dev,
		    "%s: SART add [0x%jx..0x%jx] failed: %d\n", what,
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
	dma->loaded = true;
	dma->sart_registered = true;
	return (0);

fail_mem:
	bus_dmamem_free(tag, vaddr, map);
	bus_dma_tag_destroy(tag);
	return (error);
}

static int
apple_ans_shmem_setup(void *cookie, struct apple_rtkit_shmem *bfr)
{
	struct apple_ans_softc *sc;
	struct apple_ans_dma *dma;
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

	dma = malloc(sizeof(*dma), M_APPLE_ANS, M_WAITOK | M_ZERO);
	error = apple_ans_dma_alloc(sc, bfr->size, "shmem", dma);
	if (error != 0) {
		free(dma, M_APPLE_ANS);
		return (error);
	}

	bfr->buffer = dma->vaddr;
	bfr->iova = (uint64_t)dma->paddr;
	bfr->private = dma;
	return (0);
}

static void
apple_ans_shmem_destroy(void *cookie, struct apple_rtkit_shmem *bfr)
{
	struct apple_ans_softc *sc;
	struct apple_ans_dma *dma;

	sc = cookie;
	if (bfr == NULL || bfr->private == NULL)
		return;
	dma = bfr->private;
	apple_ans_dma_free(sc, dma, "shmem");
	free(dma, M_APPLE_ANS);

	bfr->buffer = NULL;
	bfr->iova = 0;
	bfr->private = NULL;
}

/*
 * RTKit operations used by the opt-in boot path.  No RTKit instance is
 * created during attach; these callbacks only run after an explicit write
 * to the boot sysctl.
 */
static const struct apple_rtkit_ops apple_ans_rtkit_ops = {
	.shmem_setup = apple_ans_shmem_setup,
	.shmem_destroy = apple_ans_shmem_destroy,
};

static int
apple_ans_wait_csts_ready(struct apple_ans_softc *sc, int desired)
{
	uint32_t csts;
	u_int i, polls;

	polls = (APPLE_ANS_CMD_TIMEOUT_MS * 1000) /
	    APPLE_ANS_CMD_POLL_DELAY_US;
	if (polls == 0)
		polls = 1;
	csts = 0;
	for (i = 0; i < polls; i++) {
		csts = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
		    APPLE_ANS_REG_CSTS);
		if (desired != 0 && apple_ans_csts_fatal(csts)) {
			device_printf(sc->dev,
			    "controller fatal status 0x%08x\n", csts);
			return (EIO);
		}
		if (apple_ans_csts_ready(csts) == (desired != 0))
			return (0);
		if (i + 1 < polls)
			DELAY(APPLE_ANS_CMD_POLL_DELAY_US);
	}
	device_printf(sc->dev,
	    "controller ready did not become %d within %u ms: CSTS=0x%08x\n",
	    desired, APPLE_ANS_CMD_TIMEOUT_MS, csts);
	return (ETIMEDOUT);
}

static int
apple_ans_controller_disable_locked(struct apple_ans_softc *sc)
{
	uint32_t cc;
	int error;

	if (!sc->controller_enabled)
		return (0);
	if (sc->nvme_res == NULL) {
		sc->controller_enabled = false;
		return (ENXIO);
	}
	cc = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CC);
	if ((cc & APPLE_ANS_CC_EN) != 0) {
		bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
		    APPLE_ANS_REG_CC, apple_ans_cc_disable(cc));
		wmb();
	}
	error = apple_ans_wait_csts_ready(sc, 0);
	if (error != 0) {
		device_printf(sc->dev,
		    "controller disable failed: %d\n", error);
		return (error);
	}
	sc->controller_enabled = false;
	return (0);
}

static void
apple_ans_admin_free_locked(struct apple_ans_softc *sc)
{
	if (!sc->admin_allocated)
		return;
	apple_ans_dma_free(sc, &sc->admin_identify, "admin identify");
	apple_ans_dma_free(sc, &sc->admin_tcbs, "admin TCB array");
	apple_ans_dma_free(sc, &sc->admin_cq, "admin CQ");
	apple_ans_dma_free(sc, &sc->admin_sq, "admin SQ");
	sc->admin_allocated = false;
}

static int
apple_ans_admin_alloc_locked(struct apple_ans_softc *sc)
{
	int error;

	if (sc->admin_allocated)
		return (0);
	if (sc->sart == NULL)
		return (ENODEV);

	error = apple_ans_dma_alloc(sc,
	    apple_ans_sq_bytes(APPLE_ANS_NVME_AQ_DEPTH), "admin SQ",
	    &sc->admin_sq);
	if (error != 0)
		goto fail;
	error = apple_ans_dma_alloc(sc,
	    apple_ans_cq_bytes(APPLE_ANS_NVME_AQ_DEPTH), "admin CQ",
	    &sc->admin_cq);
	if (error != 0)
		goto fail;
	error = apple_ans_dma_alloc(sc, APPLE_ANS_TCB_ARRAY_SIZE,
	    "admin TCB array", &sc->admin_tcbs);
	if (error != 0)
		goto fail;
	error = apple_ans_dma_alloc(sc, APPLE_ANS_IDENTIFY_SIZE,
	    "admin identify", &sc->admin_identify);
	if (error != 0)
		goto fail;
	sc->admin_allocated = true;
	return (0);

fail:
	apple_ans_dma_free(sc, &sc->admin_identify, "admin identify");
	apple_ans_dma_free(sc, &sc->admin_tcbs, "admin TCB array");
	apple_ans_dma_free(sc, &sc->admin_cq, "admin CQ");
	apple_ans_dma_free(sc, &sc->admin_sq, "admin SQ");
	return (error);
}

static int
apple_ans_admin_cleanup_locked(struct apple_ans_softc *sc)
{
	int error;

	error = apple_ans_controller_disable_locked(sc);
	if (error != 0)
		return (error);
	apple_ans_admin_free_locked(sc);
	sc->probe_complete = false;
	return (0);
}

static int
apple_ans_wait_boot_status(struct apple_ans_softc *sc)
{
	uint32_t status;
	u_int i, polls;

	polls = (APPLE_ANS_BOOT_TIMEOUT_MS * 1000) /
	    APPLE_ANS_BOOT_POLL_DELAY_US;
	if (polls == 0)
		polls = 1;
	status = 0;
	for (i = 0; i < polls; i++) {
		status = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
		    APPLE_ANS_BOOT_STATUS);
		sc->last_boot_status = status;
		if (apple_ans_boot_status_ok(status))
			return (0);
		if (i + 1 < polls)
			DELAY(APPLE_ANS_BOOT_POLL_DELAY_US);
	}
	device_printf(sc->dev,
	    "ANS boot status timeout after %u ms: last 0x%08x\n",
	    APPLE_ANS_BOOT_TIMEOUT_MS, status);
	return (ETIMEDOUT);
}

/*
 * Explicit RTKit boot/reset path.  Called only from the opt-in boot sysctl
 * with sc->lock held exclusively.  It never programs NVMe queues or NVMMU
 * state; it only brings up the coprocessor firmware and checks the boot
 * status register.
 */
static int
apple_ans_boot_locked(struct apple_ans_softc *sc)
{
	enum apple_ans_boot_action action;
	uint32_t ctrl;
	int error;

	if (sc->detaching)
		return (ENXIO);
	if (sc->nvme_res == NULL || sc->ans_res == NULL ||
	    sc->sart == NULL || sc->mbox == NULL || sc->reset == NULL)
		return (ENXIO);

	/*
	 * If our opt-in admin probe enabled the NVMe controller, disable it
	 * and drop its buffers before shutting down RTKit and resetting.
	 */
	error = apple_ans_admin_cleanup_locked(sc);
	if (error != 0) {
		device_printf(sc->dev,
		    "cannot clean up admin controller before boot/reset: %d\n",
		    error);
		return (error);
	}

	if (sc->rtk == NULL) {
		sc->rtk = apple_rtkit_init(sc->dev, sc, NULL, 0,
		    &apple_ans_rtkit_ops);
		if (sc->rtk == NULL) {
			device_printf(sc->dev, "RTKit init failed\n");
			return (ENXIO);
		}
	}
	if (apple_rtkit_is_crashed(sc->rtk)) {
		device_printf(sc->dev,
		    "RTKit is crashed; cannot recover without a reboot\n");
		return (EIO);
	}

	/*
	 * Cleanly shut down the firmware before reset.  Only attempt this
	 * for an RTKit instance we booted; clearing RUN afterwards is the
	 * established shutdown convention.
	 */
	if (apple_ans_boot_needs_shutdown(apple_rtkit_is_running(sc->rtk))) {
		device_printf(sc->dev,
		    "shutting down RTKit cleanly before reset\n");
		error = apple_rtkit_shutdown(sc->rtk);
		if (error != 0) {
			device_printf(sc->dev,
			    "RTKit shutdown before reset failed: %d\n", error);
			return (error);
		}
		bus_space_write_4(sc->ans_bst, sc->ans_bsh,
		    APPLE_ANS_COPROC_CPU_CONTROL, 0);
		sc->cpu_started = false;
	}

	ctrl = bus_space_read_4(sc->ans_bst, sc->ans_bsh,
	    APPLE_ANS_COPROC_CPU_CONTROL);
	action = apple_ans_boot_action(apple_rtkit_is_running(sc->rtk),
	    (ctrl & APPLE_ANS_COPROC_CPU_CONTROL_RUN) != 0);

	if (action == APPLE_ANS_BOOT_ACTION_RESET) {
		error = hwreset_assert(sc->reset);
		if (error != 0) {
			device_printf(sc->dev,
			    "PMGR reset assert failed: %d\n", error);
			return (error);
		}
		error = apple_rtkit_reinit(sc->rtk);
		if (error != 0) {
			device_printf(sc->dev,
			    "RTKit reinit in reset failed: %d\n", error);
			return (error);
		}
		error = hwreset_deassert(sc->reset);
		if (error != 0) {
			device_printf(sc->dev,
			    "PMGR reset deassert failed: %d\n", error);
			return (error);
		}
		bus_space_write_4(sc->ans_bst, sc->ans_bsh,
		    APPLE_ANS_COPROC_CPU_CONTROL,
		    APPLE_ANS_COPROC_CPU_CONTROL_RUN);
		sc->cpu_started = true;
		error = apple_rtkit_boot(sc->rtk);
		if (error != 0) {
			device_printf(sc->dev, "RTKit boot failed: %d\n",
			    error);
			return (error);
		}
	} else {
		device_printf(sc->dev,
		    "ANS CPU already running; waking RTKit without reset\n");
		error = apple_rtkit_wake(sc->rtk);
		if (error != 0) {
			device_printf(sc->dev, "RTKit wake failed: %d\n",
			    error);
			return (error);
		}
		sc->cpu_started = true;
	}

	error = apple_ans_wait_boot_status(sc);
	if (error != 0)
		return (error);
	device_printf(sc->dev,
	    "ANS firmware booted: boot status 0x%08x\n",
	    sc->last_boot_status);
	return (0);
}

static int
apple_ans_admin_submit_wait_locked(struct apple_ans_softc *sc,
    const struct apple_ans_sqe *cmd, unsigned int tag)
{
	struct apple_ans_sqe *sqes;
	struct apple_ans_tcb *tcbs;
	struct apple_ans_cqe *cqes;
	uint32_t csts;
	uint16_t cid, new_head, status;
	u_int i, polls;
	int error, r;

	sqes = sc->admin_sq.vaddr;
	tcbs = sc->admin_tcbs.vaddr;
	cqes = sc->admin_cq.vaddr;

	error = apple_ans_queue_submit(sqes, tcbs, tag, cmd,
	    apple_ans_opcode_is_host_write(cmd->opc), 1);
	if (error < 0) {
		device_printf(sc->dev,
		    "admin command submit rejected (tag=%u op=0x%02x)\n",
		    tag, (unsigned int)cmd->opc);
		return (EINVAL);
	}
	bus_dmamap_sync(sc->admin_sq.tag, sc->admin_sq.map,
	    BUS_DMASYNC_PREWRITE);
	bus_dmamap_sync(sc->admin_tcbs.tag, sc->admin_tcbs.map,
	    BUS_DMASYNC_PREWRITE);
	wmb();
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_LINEAR_ASQ_DB, tag);

	polls = (APPLE_ANS_CMD_TIMEOUT_MS * 1000) /
	    APPLE_ANS_CMD_POLL_DELAY_US;
	if (polls == 0)
		polls = 1;
	for (i = 0; i < polls; i++) {
		csts = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
		    APPLE_ANS_REG_CSTS);
		if (apple_ans_csts_fatal(csts)) {
			device_printf(sc->dev,
			    "controller fatal while waiting for tag %u: "
			    "CSTS=0x%08x\n", tag, csts);
			return (EIO);
		}
		bus_dmamap_sync(sc->admin_cq.tag, sc->admin_cq.map,
		    BUS_DMASYNC_POSTREAD);
		cid = 0;
		status = 0;
		new_head = 0;
		r = apple_ans_cqe_take(&sc->admin_queue, cqes, &cid,
		    &status, &new_head);
		if (r < 0) {
			device_printf(sc->dev,
			    "admin completion queue state invalid\n");
			return (EIO);
		}
		if (r == 1) {
			bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
			    APPLE_ANS_NVMMU_TCB_INVAL, tag);
			if (bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
			    APPLE_ANS_NVMMU_TCB_STAT) != 0)
				device_printf(sc->dev,
				    "NVMMU TCB invalidation failed for "
				    "tag %u\n", tag);
			bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
			    APPLE_ANS_ACQ_DB, new_head);
			sc->last_cqe_status = status;
			if (cid != tag) {
				device_printf(sc->dev,
				    "admin completion cid %u does not match "
				    "tag %u\n", (unsigned int)cid, tag);
				return (EPROTO);
			}
			if (!apple_ans_cqe_ok(status)) {
				device_printf(sc->dev,
				    "admin command tag %u opcode 0x%02x "
				    "failed: status 0x%04x code %u\n",
				    tag, (unsigned int)cmd->opc, status,
				    (unsigned int)apple_ans_cqe_status_code(
				    status));
				return (EIO);
			}
			return (0);
		}
		if (i + 1 < polls)
			DELAY(APPLE_ANS_CMD_POLL_DELAY_US);
	}
	device_printf(sc->dev,
	    "admin command tag %u opcode 0x%02x timed out after %u ms\n",
	    tag, (unsigned int)cmd->opc, APPLE_ANS_CMD_TIMEOUT_MS);
	return (ETIMEDOUT);
}

static int
apple_ans_admin_identify_locked(struct apple_ans_softc *sc, uint32_t nsid,
    uint32_t cns, unsigned int tag)
{
	struct apple_ans_sqe sqe;
	uint64_t prp1, prp2;
	int error;

	memset(sc->admin_identify.vaddr, 0, APPLE_ANS_IDENTIFY_SIZE);
	bus_dmamap_sync(sc->admin_identify.tag, sc->admin_identify.map,
	    BUS_DMASYNC_PREREAD);
	error = apple_ans_prp_simple((uint64_t)sc->admin_identify.paddr,
	    APPLE_ANS_IDENTIFY_SIZE, PAGE_SIZE, &prp1, &prp2);
	if (error != 0) {
		device_printf(sc->dev,
		    "identify buffer PRP construction failed\n");
		return (EINVAL);
	}
	error = apple_ans_sqe_init_identify(&sqe, (uint16_t)tag, nsid, cns,
	    prp1, prp2);
	if (error != 0)
		return (EINVAL);
	error = apple_ans_admin_submit_wait_locked(sc, &sqe, tag);
	if (error != 0)
		return (error);
	bus_dmamap_sync(sc->admin_identify.tag, sc->admin_identify.map,
	    BUS_DMASYNC_POSTREAD);
	return (0);
}

static int
apple_ans_admin_probe_locked(struct apple_ans_softc *sc)
{
	struct apple_ans_identify_ctrl *idc;
	struct apple_ans_identify_ns *idn;
	uint64_t cap, capacity;
	uint32_t cc, csts, lba_size, nsid, val;
	int cleanup, error;

	if (sc->detaching)
		return (ENXIO);
	if (sc->nvme_res == NULL || sc->sart == NULL)
		return (ENXIO);
	if (sc->rtk == NULL || !apple_rtkit_is_running(sc->rtk)) {
		device_printf(sc->dev,
		    "RTKit is not running; write 1 to the boot sysctl first\n");
		return (EAGAIN);
	}
	if (apple_rtkit_is_crashed(sc->rtk)) {
		device_printf(sc->dev,
		    "RTKit is crashed; cannot probe the controller\n");
		return (EIO);
	}
	if (!apple_ans_boot_status_ok(bus_space_read_4(sc->nvme_bst,
	    sc->nvme_bsh, APPLE_ANS_BOOT_STATUS))) {
		device_printf(sc->dev,
		    "ANS boot status is not ready; boot the firmware first\n");
		return (ENODEV);
	}
	if (sc->probe_complete)
		return (0);

	cc = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CC);
	csts = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CSTS);
	if ((cc & APPLE_ANS_CC_EN) != 0 || apple_ans_csts_ready(csts)) {
		device_printf(sc->dev,
		    "controller already enabled (CC=0x%08x CSTS=0x%08x); "
		    "refusing to touch it\n", cc, csts);
		return (EBUSY);
	}
	cap = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CAP);
	cap |= (uint64_t)bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CAP + 4) << 32;
	sc->ctrl_cap = cap;
	if (apple_ans_cap_mpsmin(cap) > 0) {
		device_printf(sc->dev,
		    "unsupported minimum memory page size exponent %u\n",
		    (unsigned int)apple_ans_cap_mpsmin(cap));
		return (ENOTSUP);
	}
	if (!apple_ans_cap_supports_depth(cap, APPLE_ANS_NVME_AQ_DEPTH)) {
		device_printf(sc->dev,
		    "CAP MQES %u cannot hold admin depth %u\n",
		    (unsigned int)apple_ans_cap_mqes(cap),
		    APPLE_ANS_NVME_AQ_DEPTH);
		return (ENOTSUP);
	}

	error = apple_ans_admin_alloc_locked(sc);
	if (error != 0)
		return (error);
	memset(sc->admin_sq.vaddr, 0, sc->admin_sq.size);
	memset(sc->admin_cq.vaddr, 0, sc->admin_cq.size);
	memset(sc->admin_tcbs.vaddr, 0, sc->admin_tcbs.size);
	memset(sc->admin_identify.vaddr, 0, sc->admin_identify.size);
	if (apple_ans_queue_init(&sc->admin_queue,
	    APPLE_ANS_NVME_AQ_DEPTH) != 0) {
		error = EINVAL;
		goto fail;
	}

	/* Follow the U-Boot T8103 bring-up register facts. */
	val = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_UNKNOWN_CTRL);
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_UNKNOWN_CTRL, val & ~APPLE_ANS_PRP_NULL_CHECK);
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_MODESEL, 0);
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_LINEAR_SQ_CTRL, apple_ans_linear_sq_ctrl_value());
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_MAX_PEND_CMDS_CTRL,
	    apple_ans_max_pend_cmds_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_NVMMU_NUM_TCBS,
	    apple_ans_nvmmu_num_tcbs_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));

	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_AQA,
	    apple_ans_aqa_value(APPLE_ANS_NVME_AQ_DEPTH));
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_ASQ, (uint32_t)sc->admin_sq.paddr);
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_ASQ + 4,
	    (uint32_t)(sc->admin_sq.paddr >> 32));
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_ACQ, (uint32_t)sc->admin_cq.paddr);
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_ACQ + 4,
	    (uint32_t)(sc->admin_cq.paddr >> 32));
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_NVMMU_ASQ_TCB_BASE, (uint32_t)sc->admin_tcbs.paddr);
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_NVMMU_ASQ_TCB_BASE + 4,
	    (uint32_t)(sc->admin_tcbs.paddr >> 32));

	wmb();
	bus_space_write_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CC, apple_ans_cc_value(0));
	sc->controller_enabled = true;
	wmb();
	error = apple_ans_wait_csts_ready(sc, 1);
	if (error != 0)
		goto fail;

	error = apple_ans_admin_identify_locked(sc, 0,
	    APPLE_ANS_ID_CNS_CTRL, 0);
	if (error != 0)
		goto fail;
	idc = sc->admin_identify.vaddr;
	sc->ctrl_vid = idc->vid;
	sc->ctrl_ssvid = idc->ssvid;
	sc->ctrl_nn = idc->nn;
	sc->ctrl_sqes = idc->sqes;
	sc->ctrl_cqes = idc->cqes;
	apple_ans_copy_id_string(sc->ctrl_serial, sizeof(sc->ctrl_serial),
	    idc->sn, sizeof(idc->sn));
	apple_ans_copy_id_string(sc->ctrl_model, sizeof(sc->ctrl_model),
	    idc->mn, sizeof(idc->mn));
	apple_ans_copy_id_string(sc->ctrl_firmware, sizeof(sc->ctrl_firmware),
	    idc->fr, sizeof(idc->fr));

	error = apple_ans_admin_identify_locked(sc, 0,
	    APPLE_ANS_ID_CNS_ACTIVE_NS, 0);
	if (error != 0)
		goto fail;
	nsid = apple_ans_active_ns_first(
	    (const uint32_t *)sc->admin_identify.vaddr,
	    APPLE_ANS_IDENTIFY_SIZE / sizeof(uint32_t));
	if (nsid == 0) {
		device_printf(sc->dev,
		    "identify active namespace list contains no namespace\n");
		error = ENXIO;
		goto fail;
	}

	error = apple_ans_admin_identify_locked(sc, nsid,
	    APPLE_ANS_ID_CNS_NS, 0);
	if (error != 0)
		goto fail;
	idn = sc->admin_identify.vaddr;
	if (apple_ans_ns_lba_size(idn, &lba_size) != 0 ||
	    apple_ans_ns_capacity_bytes(idn, &capacity) != 0) {
		device_printf(sc->dev,
		    "namespace %u has an invalid/unsupported LBA format\n",
		    nsid);
		error = EPROTO;
		goto fail;
	}
	sc->nsid = nsid;
	sc->ns_nsze = idn->nsze;
	sc->ns_lba_size = lba_size;
	sc->ns_capacity = capacity;
	sc->probe_complete = true;
	sc->probe_result = 0;
	device_printf(sc->dev,
	    "identified ANS2: serial '%s' model '%s' firmware '%s' "
	    "ns=%u lba=%u capacity=%ju bytes\n",
	    sc->ctrl_serial, sc->ctrl_model, sc->ctrl_firmware,
	    nsid, lba_size, (uintmax_t)capacity);
	return (0);

fail:
	device_printf(sc->dev, "admin/identify probe failed: %d\n", error);
	cleanup = apple_ans_admin_cleanup_locked(sc);
	if (cleanup != 0)
		device_printf(sc->dev,
		    "admin cleanup after failed probe failed: %d\n", cleanup);
	return (error);
}

/*
 * Opt-in boot/reset action.  Reading returns 1 when RTKit reports the
 * coprocessor as running, 0 otherwise.  Writing 1 triggers the explicit
 * boot/reset path; any other value is rejected.  Attach never triggers it.
 */
static int
apple_ans_sysctl_boot(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	int error, val;

	sc = arg1;
	if (req->newptr == NULL) {
		sx_slock(&sc->lock);
		val = (sc->rtk != NULL &&
		    apple_rtkit_is_running(sc->rtk)) ? 1 : 0;
		sx_sunlock(&sc->lock);
		return (SYSCTL_OUT(req, &val, sizeof(val)));
	}
	val = 0;
	error = SYSCTL_IN(req, &val, sizeof(val));
	if (error != 0)
		return (error);
	if (val != 1)
		return (EINVAL);

	sx_xlock(&sc->lock);
	error = apple_ans_boot_locked(sc);
	sc->boot_result = error;
	sx_xunlock(&sc->lock);
	return (error);
}

static int
apple_ans_sysctl_probe(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	int error, val;

	sc = arg1;
	if (req->newptr == NULL) {
		sx_slock(&sc->lock);
		val = sc->probe_complete ? 1 : 0;
		sx_sunlock(&sc->lock);
		return (SYSCTL_OUT(req, &val, sizeof(val)));
	}
	val = 0;
	error = SYSCTL_IN(req, &val, sizeof(val));
	if (error != 0)
		return (error);
	if (val != 1)
		return (EINVAL);

	sx_xlock(&sc->lock);
	error = apple_ans_admin_probe_locked(sc);
	sc->probe_result = error;
	sx_xunlock(&sc->lock);
	return (error);
}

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

static int
apple_ans_sysctl_nvme_cc(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	uint32_t val;

	sc = arg1;
	if (req->newptr != NULL)
		return (EPERM);
	if (sc->nvme_res == NULL)
		return (ENXIO);
	val = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CC);
	return (SYSCTL_OUT(req, &val, sizeof(val)));
}

static int
apple_ans_sysctl_nvme_csts(SYSCTL_HANDLER_ARGS)
{
	struct apple_ans_softc *sc;
	uint32_t val;

	sc = arg1;
	if (req->newptr != NULL)
		return (EPERM);
	if (sc->nvme_res == NULL)
		return (ENXIO);
	val = bus_space_read_4(sc->nvme_bst, sc->nvme_bsh,
	    APPLE_ANS_REG_CSTS);
	return (SYSCTL_OUT(req, &val, sizeof(val)));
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

	sx_init(&sc->lock, "apple_ans");
	sc->boot_result = 0;
	sc->last_boot_status = 0;
	sc->cpu_started = false;
	sc->detaching = false;
	sc->admin_allocated = false;
	sc->controller_enabled = false;
	sc->probe_complete = false;
	sc->probe_result = 0;
	sc->last_cqe_status = 0;
	sc->ctrl_cap = 0;
	sc->ctrl_vid = 0;
	sc->ctrl_ssvid = 0;
	sc->ctrl_nn = 0;
	sc->ctrl_sqes = 0;
	sc->ctrl_cqes = 0;
	sc->ctrl_serial[0] = '\0';
	sc->ctrl_model[0] = '\0';
	sc->ctrl_firmware[0] = '\0';
	sc->nsid = 0;
	sc->ns_nsze = 0;
	sc->ns_lba_size = 0;
	sc->ns_capacity = 0;

	sysctl_ctx_init(&sc->sysctl_ctx);
	ctx = &sc->sysctl_ctx;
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
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "nvme_cc",
	    CTLTYPE_U32 | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_nvme_cc, "IU",
	    "NVMe controller configuration register (read-only)");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "nvme_csts",
	    CTLTYPE_U32 | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_nvme_csts, "IU",
	    "NVMe controller status register (read-only)");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "boot",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_boot, "I",
	    "Write 1 to opt in to explicit RTKit reset/boot path; "
	    "reads 1 while RTKit is running");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "boot_result", CTLFLAG_RD,
	    &sc->boot_result, 0, "Last explicit boot/reset errno (0 = ok)");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "last_boot_status",
	    CTLFLAG_RD, &sc->last_boot_status, 0,
	    "Last observed ANS boot status register value");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "probe",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    apple_ans_sysctl_probe, "I",
	    "Write 1 to opt in to admin queue setup and read-only "
	    "identify probe (requires boot=1 first); reads 1 when probed");
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "probe_result", CTLFLAG_RD,
	    &sc->probe_result, 0, "Last admin/identify probe errno (0 = ok)");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "last_cqe_status",
	    CTLFLAG_RD, &sc->last_cqe_status, 0,
	    "Last admin completion status word (includes phase bit)");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "ctrl_cap", CTLFLAG_RD,
	    &sc->ctrl_cap, 0, "Controller CAP value read during probe");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "ctrl_vid", CTLFLAG_RD,
	    &sc->ctrl_vid, 0, "Identify Controller VID");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "ctrl_ssvid", CTLFLAG_RD,
	    &sc->ctrl_ssvid, 0, "Identify Controller SSVID");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "ctrl_nn", CTLFLAG_RD,
	    &sc->ctrl_nn, 0, "Identify Controller NN (namespace count)");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "ctrl_sqes", CTLFLAG_RD,
	    &sc->ctrl_sqes, 0, "Identify Controller SQES");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "ctrl_cqes", CTLFLAG_RD,
	    &sc->ctrl_cqes, 0, "Identify Controller CQES");
	SYSCTL_ADD_STRING(ctx, children, OID_AUTO, "ctrl_serial",
	    CTLFLAG_RD, sc->ctrl_serial, 0,
	    "Identify Controller serial number");
	SYSCTL_ADD_STRING(ctx, children, OID_AUTO, "ctrl_model",
	    CTLFLAG_RD, sc->ctrl_model, 0,
	    "Identify Controller model number");
	SYSCTL_ADD_STRING(ctx, children, OID_AUTO, "ctrl_firmware",
	    CTLFLAG_RD, sc->ctrl_firmware, 0,
	    "Identify Controller firmware revision");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "nsid", CTLFLAG_RD,
	    &sc->nsid, 0, "Probed active namespace id");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "ns_nsze", CTLFLAG_RD,
	    &sc->ns_nsze, 0, "Identify Namespace NSZE (logical blocks)");
	SYSCTL_ADD_U32(ctx, children, OID_AUTO, "ns_lba_size", CTLFLAG_RD,
	    &sc->ns_lba_size, 0, "Probed namespace LBA size in bytes");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "ns_capacity", CTLFLAG_RD,
	    &sc->ns_capacity, 0, "Probed namespace capacity in bytes");

	device_printf(dev,
	    "ANS2 foundation attached: nvme=0x%jx+0x%jx ans=0x%jx+0x%jx "
	    "irq=%ju; SART/mailbox/reset resolved; "
	    "RTKit boot/reset opt-in via dev.apple_ans.<unit>.boot=1 and "
	    "admin/identify probe opt-in via .probe=1; IO queues/disk NOT "
	    "implemented\n",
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
	struct apple_rtkit *rtk;
	int error;

	sc = device_get_softc(dev);

	/*
	 * Serialize against the opt-in boot/reset sysctl.  If the opt-in
	 * path created an RTKit instance, cleanly shut down a running
	 * firmware, clear the coprocessor RUN bit and free RTKit (which
	 * invokes shmem_destroy and removes SART allow-list regions).
	 */
	sx_xlock(&sc->lock);
	sc->detaching = true;
	error = apple_ans_admin_cleanup_locked(sc);
	if (error != 0) {
		device_printf(dev,
		    "admin controller cleanup on detach failed: %d\n", error);
		/* Module unload cannot retain DMA buffers. */
		apple_ans_admin_free_locked(sc);
	}
	rtk = sc->rtk;
	sc->rtk = NULL;
	if (rtk != NULL) {
		if (apple_rtkit_is_running(rtk)) {
			error = apple_rtkit_shutdown(rtk);
			if (error != 0)
				device_printf(dev,
				    "RTKit shutdown on detach failed: %d\n",
				    error);
		}
		if ((apple_rtkit_is_running(rtk) || sc->cpu_started) &&
		    sc->ans_res != NULL) {
			bus_space_write_4(sc->ans_bst, sc->ans_bsh,
			    APPLE_ANS_COPROC_CPU_CONTROL, 0);
			sc->cpu_started = false;
		}
		apple_rtkit_free(rtk);
	}
	sx_xunlock(&sc->lock);

	/* Remove our sysctls and wait for any handlers before freeing state. */
	sysctl_ctx_free(&sc->sysctl_ctx);
	sx_destroy(&sc->lock);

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
