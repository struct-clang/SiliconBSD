/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple mailbox driver for FreeBSD (ASC and M3 variants).
 *
 * Ported from the Asahi Linux driver:
 *   drivers/soc/apple/mailbox.c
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
 * The Apple mailbox consists of two FIFOs used to exchange 64+32 bit
 * messages between the application processor (us) and a coprocessor:
 * A2I transfers messages from us to the I/O processor, I2A the other way.
 * Coprocessors implement IPC protocols (RTKit, SMC, ...) on top of it.
 *
 * FreeBSD port differences from the Linux driver:
 *  - No runtime PM / device links / generic mailbox framework; attach
 *    powers on any PMGR power domains listed on the mailbox node itself via
 *    apple_pmgr_power_on_consumer().  Domains are not powered off on detach
 *    (no refcounting, domains can be shared with sibling devices).
 *  - Only the "recv-not-empty" interrupt is requested.  FreeBSD does not
 *    expose a public per-IRQ disable/enable API, so the level-triggered
 *    "send-empty" interrupt is not used; apple_mbox_send() polls the
 *    A2I "full" bit with a 500 ms timeout instead.
 *  - priv / detach need module unload support; see enter/exit below.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/time.h>

#include <machine/atomic.h>
#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "apple_mailbox.h"
#include "apple_pmgr.h"

#define	APPLE_ASC_MBOX_CONTROL_FULL	(1U << 16)
#define	APPLE_ASC_MBOX_CONTROL_EMPTY	(1U << 17)

#define	APPLE_ASC_MBOX_A2I_CONTROL	0x110
#define	APPLE_ASC_MBOX_A2I_SEND0	0x800
#define	APPLE_ASC_MBOX_A2I_SEND1	0x808
#define	APPLE_ASC_MBOX_A2I_RECV0	0x810
#define	APPLE_ASC_MBOX_A2I_RECV1	0x818

#define	APPLE_ASC_MBOX_I2A_CONTROL	0x114
#define	APPLE_ASC_MBOX_I2A_SEND0	0x820
#define	APPLE_ASC_MBOX_I2A_SEND1	0x828
#define	APPLE_ASC_MBOX_I2A_RECV0	0x830
#define	APPLE_ASC_MBOX_I2A_RECV1	0x838

#define	APPLE_T8015_MBOX_A2I_CONTROL	0x108
#define	APPLE_T8015_MBOX_I2A_CONTROL	0x10c

#define	APPLE_M3_MBOX_CONTROL_FULL	(1U << 16)
#define	APPLE_M3_MBOX_CONTROL_EMPTY	(1U << 17)

#define	APPLE_M3_MBOX_A2I_CONTROL	0x50
#define	APPLE_M3_MBOX_A2I_SEND0		0x60
#define	APPLE_M3_MBOX_A2I_SEND1		0x68
#define	APPLE_M3_MBOX_A2I_RECV0		0x70
#define	APPLE_M3_MBOX_A2I_RECV1		0x78

#define	APPLE_M3_MBOX_I2A_CONTROL	0x80
#define	APPLE_M3_MBOX_I2A_SEND0		0x90
#define	APPLE_M3_MBOX_I2A_SEND1		0x98
#define	APPLE_M3_MBOX_I2A_RECV0		0xa0
#define	APPLE_M3_MBOX_I2A_RECV1		0xa8

#define	APPLE_M3_MBOX_IRQ_ENABLE	0x48
#define	APPLE_M3_MBOX_IRQ_ACK		0x4c
#define	APPLE_M3_MBOX_IRQ_A2I_EMPTY	(1U << 0)
#define	APPLE_M3_MBOX_IRQ_A2I_NOT_EMPTY	(1U << 1)
#define	APPLE_M3_MBOX_IRQ_I2A_EMPTY	(1U << 2)
#define	APPLE_M3_MBOX_IRQ_I2A_NOT_EMPTY	(1U << 3)

#define	APPLE_MBOX_MSG1_MSG_MASK	0xffffffffULL

#define	APPLE_MBOX_TX_TIMEOUT_MS	500
#define	APPLE_MBOX_POLL_DELAY_US	10
#define	APPLE_MBOX_RX_BATCH		8

struct apple_mbox_hw {
	uint32_t control_full;
	uint32_t control_empty;
	uint32_t a2i_control;
	uint32_t a2i_send0;
	uint32_t a2i_send1;
	uint32_t i2a_control;
	uint32_t i2a_recv0;
	uint32_t i2a_recv1;
	bool has_irq_controls;
	uint32_t irq_enable;
	uint32_t irq_ack;
	uint32_t irq_bit_recv_not_empty;
};

struct apple_mbox {
	device_t		dev;
	struct resource		*regs_res;
	bus_space_tag_t		bst;
	bus_space_handle_t	bsh;
	const struct apple_mbox_hw *hw;
	bool			active;
	int			irq_rid;
	struct resource		*irq_res;
	void			*irq_cookie;
	struct mtx		rx_lock;
	volatile u_int		tx_busy;
	apple_mbox_rx_fn	rx;
	void			*cookie;
};

#define	MBOX_READ4(sc, off) \
	bus_space_read_4((sc)->bst, (sc)->bsh, (off))
#define	MBOX_WRITE4(sc, off, val) \
	bus_space_write_4((sc)->bst, (sc)->bsh, (off), (val))
#define	MBOX_READ8(sc, off) \
	bus_space_read_8((sc)->bst, (sc)->bsh, (off))
#define	MBOX_WRITE8(sc, off, val) \
	bus_space_write_8((sc)->bst, (sc)->bsh, (off), (val))

static driver_t apple_mbox_driver;

static const struct apple_mbox_hw apple_mbox_t8015_hw = {
	.control_full = APPLE_ASC_MBOX_CONTROL_FULL,
	.control_empty = APPLE_ASC_MBOX_CONTROL_EMPTY,
	.a2i_control = APPLE_T8015_MBOX_A2I_CONTROL,
	.a2i_send0 = APPLE_ASC_MBOX_A2I_SEND0,
	.a2i_send1 = APPLE_ASC_MBOX_A2I_SEND1,
	.i2a_control = APPLE_T8015_MBOX_I2A_CONTROL,
	.i2a_recv0 = APPLE_ASC_MBOX_I2A_RECV0,
	.i2a_recv1 = APPLE_ASC_MBOX_I2A_RECV1,
	.has_irq_controls = false,
};

static const struct apple_mbox_hw apple_mbox_asc_hw = {
	.control_full = APPLE_ASC_MBOX_CONTROL_FULL,
	.control_empty = APPLE_ASC_MBOX_CONTROL_EMPTY,
	.a2i_control = APPLE_ASC_MBOX_A2I_CONTROL,
	.a2i_send0 = APPLE_ASC_MBOX_A2I_SEND0,
	.a2i_send1 = APPLE_ASC_MBOX_A2I_SEND1,
	.i2a_control = APPLE_ASC_MBOX_I2A_CONTROL,
	.i2a_recv0 = APPLE_ASC_MBOX_I2A_RECV0,
	.i2a_recv1 = APPLE_ASC_MBOX_I2A_RECV1,
	.has_irq_controls = false,
};

static const struct apple_mbox_hw apple_mbox_m3_hw = {
	.control_full = APPLE_M3_MBOX_CONTROL_FULL,
	.control_empty = APPLE_M3_MBOX_CONTROL_EMPTY,
	.a2i_control = APPLE_M3_MBOX_A2I_CONTROL,
	.a2i_send0 = APPLE_M3_MBOX_A2I_SEND0,
	.a2i_send1 = APPLE_M3_MBOX_A2I_SEND1,
	.i2a_control = APPLE_M3_MBOX_I2A_CONTROL,
	.i2a_recv0 = APPLE_M3_MBOX_I2A_RECV0,
	.i2a_recv1 = APPLE_M3_MBOX_I2A_RECV1,
	.has_irq_controls = true,
	.irq_enable = APPLE_M3_MBOX_IRQ_ENABLE,
	.irq_ack = APPLE_M3_MBOX_IRQ_ACK,
	.irq_bit_recv_not_empty = APPLE_M3_MBOX_IRQ_I2A_NOT_EMPTY,
};

static struct ofw_compat_data compat_data[] = {
	{ "apple,asc-mailbox-v4", (uintptr_t)&apple_mbox_asc_hw },
	{ "apple,t8015-asc-mailbox", (uintptr_t)&apple_mbox_t8015_hw },
	{ "apple,m3-mailbox-v2", (uintptr_t)&apple_mbox_m3_hw },
	{ NULL, 0 }
};

static int
apple_mbox_drain(struct apple_mbox *mbox)
{
	struct apple_mbox_msg batch[APPLE_MBOX_RX_BATCH];
	apple_mbox_rx_fn rx;
	void *cookie;
	uint32_t ctrl;
	int i, n, total;

	total = 0;
	for (;;) {
		n = 0;
		mtx_lock_spin(&mbox->rx_lock);
		ctrl = MBOX_READ4(mbox, mbox->hw->i2a_control);
		while ((ctrl & mbox->hw->control_empty) == 0 &&
		    n < APPLE_MBOX_RX_BATCH) {
			batch[n].msg0 = MBOX_READ8(mbox,
			    mbox->hw->i2a_recv0);
			batch[n].msg1 = (uint32_t)(MBOX_READ8(mbox,
			    mbox->hw->i2a_recv1) & APPLE_MBOX_MSG1_MSG_MASK);
			n++;
			ctrl = MBOX_READ4(mbox, mbox->hw->i2a_control);
		}
		if ((ctrl & mbox->hw->control_empty) != 0 &&
		    mbox->hw->has_irq_controls)
			MBOX_WRITE4(mbox, mbox->hw->irq_ack,
			    mbox->hw->irq_bit_recv_not_empty);
		rx = mbox->rx;
		cookie = mbox->cookie;
		mtx_unlock_spin(&mbox->rx_lock);

		/*
		 * Callbacks run without the receive spin lock held so that
		 * consumers can queue work without violating lock order.
		 */
		for (i = 0; i < n; i++) {
			if (rx != NULL)
				rx(mbox, batch[i], cookie);
		}
		total += n;
		if (n < APPLE_MBOX_RX_BATCH)
			break;
	}
	return (total);
}

static void
apple_mbox_recv_intr(void *arg)
{
	struct apple_mbox *mbox = arg;

	(void)apple_mbox_drain(mbox);
}

int
apple_mbox_poll(struct apple_mbox *mbox)
{
	if (mbox == NULL)
		return (EINVAL);

	return (apple_mbox_drain(mbox));
}

void
apple_mbox_set_rx(struct apple_mbox *mbox, apple_mbox_rx_fn rx, void *cookie)
{
	if (mbox == NULL)
		return;

	mtx_lock_spin(&mbox->rx_lock);
	mbox->rx = rx;
	mbox->cookie = cookie;
	mtx_unlock_spin(&mbox->rx_lock);
}

int
apple_mbox_start(struct apple_mbox *mbox)
{
	int error;

	if (mbox == NULL)
		return (EINVAL);
	if (mbox->active)
		return (0);

	error = bus_setup_intr(mbox->dev, mbox->irq_res,
	    INTR_TYPE_MISC | INTR_MPSAFE, NULL, apple_mbox_recv_intr, mbox,
	    &mbox->irq_cookie);
	if (error != 0) {
		device_printf(mbox->dev,
		    "could not set up recv-not-empty interrupt: %d\n", error);
		return (error);
	}

	if (mbox->hw->has_irq_controls) {
		MBOX_WRITE4(mbox, mbox->hw->irq_enable,
		    mbox->hw->irq_bit_recv_not_empty);
	}

	mbox->active = true;
	return (0);
}

void
apple_mbox_stop(struct apple_mbox *mbox)
{
	if (mbox == NULL || !mbox->active)
		return;

	mbox->active = false;
	if (mbox->irq_cookie != NULL) {
		bus_teardown_intr(mbox->dev, mbox->irq_res, mbox->irq_cookie);
		mbox->irq_cookie = NULL;
	}
}

int
apple_mbox_send(struct apple_mbox *mbox, struct apple_mbox_msg msg,
    bool atomic)
{
	uint32_t ctrl;
	u_int spins;

	(void)atomic;

	if (mbox == NULL)
		return (EINVAL);

	spins = (APPLE_MBOX_TX_TIMEOUT_MS * 1000) / APPLE_MBOX_POLL_DELAY_US;

	/* Serialize writers without sleeping (safe from any context). */
	while (atomic_cmpset_acq_int(&mbox->tx_busy, 0, 1) == 0) {
		if (spins-- == 0)
			return (ETIMEDOUT);
		DELAY(APPLE_MBOX_POLL_DELAY_US);
	}

	for (;;) {
		ctrl = MBOX_READ4(mbox, mbox->hw->a2i_control);
		if ((ctrl & mbox->hw->control_full) == 0)
			break;
		if (spins-- == 0) {
			atomic_store_rel_int(&mbox->tx_busy, 0);
			return (ETIMEDOUT);
		}
		DELAY(APPLE_MBOX_POLL_DELAY_US);
	}

	/* Order any prior DMA buffer writes before the mailbox doorbell. */
	atomic_thread_fence_seq_cst();
	MBOX_WRITE8(mbox, mbox->hw->a2i_send0, msg.msg0);
	MBOX_WRITE8(mbox, mbox->hw->a2i_send1,
	    (uint64_t)(msg.msg1 & APPLE_MBOX_MSG1_MSG_MASK));
	atomic_thread_fence_seq_cst();
	atomic_store_rel_int(&mbox->tx_busy, 0);

	return (0);
}

struct apple_mbox *
apple_mbox_get(device_t dev, int index)
{
	pcell_t *cells, ncell, xref;
	phandle_t node;
	device_t mdev;
	int n;

	if (dev == NULL || index < 0)
		return (NULL);
	node = ofw_bus_get_node(dev);
	if (node == 0)
		return (NULL);

	n = OF_getencprop_alloc_multi(node, "mboxes", sizeof(pcell_t),
	    (void **)&cells);
	if (n <= 0)
		return (NULL);
	if (index >= n) {
		free(cells, M_OFWPROP);
		return (NULL);
	}
	xref = cells[index];
	free(cells, M_OFWPROP);

	/* All supported Apple mailbox providers use #mbox-cells = <0>. */
	if (OF_getencprop(OF_node_from_xref(xref), "#mbox-cells", &ncell,
	    sizeof(ncell)) <= 0 || ncell != 0)
		return (NULL);

	mdev = OF_device_from_xref(xref);
	if (mdev == NULL || device_get_driver(mdev) != &apple_mbox_driver)
		return (NULL);

	return (device_get_softc(mdev));
}

struct apple_mbox *
apple_mbox_get_byname(device_t dev, const char *name)
{
	phandle_t node;
	int index;

	if (dev == NULL || name == NULL)
		return (NULL);
	node = ofw_bus_get_node(dev);
	if (node == 0)
		return (NULL);

	if (ofw_bus_find_string_index(node, "mbox-names", name, &index) != 0)
		return (NULL);

	return (apple_mbox_get(dev, index));
}

static int
apple_mbox_probe(device_t dev)
{
	const struct ofw_compat_data *cd;

	if (!ofw_bus_status_okay(dev))
		return (ENXIO);

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);

	device_set_desc(dev, "Apple ASC/M3 coprocessor mailbox");
	return (BUS_PROBE_DEFAULT);
}

static int
apple_mbox_attach(device_t dev)
{
	const struct ofw_compat_data *cd;
	struct apple_mbox *mbox;
	phandle_t node;
	int error, rid;

	mbox = device_get_softc(dev);
	mbox->dev = dev;

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);
	mbox->hw = (const struct apple_mbox_hw *)cd->ocd_data;

	node = ofw_bus_get_node(dev);
	error = apple_pmgr_power_on_consumer(dev);
	if (error != 0) {
		device_printf(dev, "failed to power on PMGR domain(s): %d\n",
		    error);
		return (error);
	}

	rid = 0;
	mbox->regs_res = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	if (mbox->regs_res == NULL) {
		device_printf(dev, "could not allocate memory resource\n");
		return (ENXIO);
	}
	mbox->bst = rman_get_bustag(mbox->regs_res);
	mbox->bsh = rman_get_bushandle(mbox->regs_res);

	mtx_init(&mbox->rx_lock, "apple_mbox_rx", NULL, MTX_SPIN);
	mbox->tx_busy = 0;
	mbox->rx = NULL;
	mbox->cookie = NULL;

	rid = -1;
	if (ofw_bus_find_string_index(node, "interrupt-names",
	    "recv-not-empty", &rid) != 0 || rid < 0) {
		device_printf(dev, "missing recv-not-empty interrupt\n");
		mtx_destroy(&mbox->rx_lock);
		bus_release_resource(dev, SYS_RES_MEMORY, 0, mbox->regs_res);
		return (ENXIO);
	}
	mbox->irq_rid = rid;
	mbox->irq_res = bus_alloc_resource_any(dev, SYS_RES_IRQ,
	    &mbox->irq_rid, RF_ACTIVE);
	if (mbox->irq_res == NULL) {
		device_printf(dev, "could not allocate recv-not-empty IRQ\n");
		mtx_destroy(&mbox->rx_lock);
		bus_release_resource(dev, SYS_RES_MEMORY, 0, mbox->regs_res);
		return (ENXIO);
	}

	OF_device_register_xref(OF_xref_from_node(node), dev);
	return (0);
}

static int
apple_mbox_detach(device_t dev)
{
	struct apple_mbox *mbox;

	mbox = device_get_softc(dev);

	apple_mbox_stop(mbox);
	OF_device_unregister_xref(OF_xref_from_node(ofw_bus_get_node(dev)),
	    dev);

	if (mbox->irq_res != NULL) {
		bus_release_resource(dev, SYS_RES_IRQ, mbox->irq_rid,
		    mbox->irq_res);
		mbox->irq_res = NULL;
	}
	if (mbox->regs_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, 0, mbox->regs_res);
		mbox->regs_res = NULL;
	}
	mtx_destroy(&mbox->rx_lock);

	return (0);
}

static device_method_t apple_mbox_methods[] = {
	DEVMETHOD(device_probe, apple_mbox_probe),
	DEVMETHOD(device_attach, apple_mbox_attach),
	DEVMETHOD(device_detach, apple_mbox_detach),
	DEVMETHOD_END
};

static driver_t apple_mbox_driver = {
	"apple_mailbox",
	apple_mbox_methods,
	sizeof(struct apple_mbox),
};

DRIVER_MODULE(apple_mailbox, simplebus, apple_mbox_driver, 0, 0);
MODULE_DEPEND(apple_mailbox, apple_pmgr, 1, 1, 1);
MODULE_VERSION(apple_mailbox, 1);
