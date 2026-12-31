/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple PMGR device power state and reset driver for FreeBSD.
 *
 * Ported from the Asahi Linux driver:
 *   drivers/pmdomain/apple/pmgr-pwrstate.c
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
 */

/*
 * Apple PMGR (Power Management GRafic) contains one 32-bit power-state
 * register per device power domain.  Each "apple,pmgr-pwrstate" device tree
 * node describes one domain inside the parent "apple,pmgr"/"syscon"/
 * "simple-mfd" register block.  The driver exposes native FreeBSD
 * power-domain on/off/status and reset operations through apple_pmgr.h and
 * registers each pwrstate node as a hwreset(4) provider.
 *
 * FreeBSD port notes:
 *  - No Linux genpd: parents are resolved from the DT "power-domains"
 *    property at power-on time and powered on recursively.  There is no
 *    consumer refcounting and no automatic power-off; callers manage that.
 *  - Registers are accessed through the parent PMGR syscon handle because
 *    FreeBSD's simple_mfd child resource list contains the parent's reg.
 *  - The parent PMGR syscon (simple_mfd) creates these child devices.
 *  - Polling and reset delays use DELAY(1) to preserve upstream's tiny
 *    microsecond timeout windows without sleeping while holding the spin
 *    mutex.  Errors are positive FreeBSD errno values.
 */

#include "opt_platform.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>

#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include <dev/hwreset/hwreset.h>
#include <dev/syscon/syscon.h>

#include "apple_pmgr.h"

#include "hwreset_if.h"
#include "syscon_if.h"

#define APPLE_PMGR_RESET		(1U << 31)
#define APPLE_PMGR_AUTO_ENABLE		(1U << 28)
#define APPLE_PMGR_PS_AUTO_SHIFT	24
#define APPLE_PMGR_PS_AUTO_MASK		(0xfU << 24)
#define APPLE_PMGR_PS_MIN_SHIFT		16
#define APPLE_PMGR_PS_MIN_MASK		(0xfU << 16)
#define APPLE_PMGR_PS_RESET		(1U << 12)
#define APPLE_PMGR_BUSY			(1U << 11)
#define APPLE_PMGR_DEV_DISABLE		(1U << 10)
#define APPLE_PMGR_WAS_CLKGATED		(1U << 9)
#define APPLE_PMGR_WAS_PWRGATED		(1U << 8)
#define APPLE_PMGR_PS_ACTUAL_SHIFT	4
#define APPLE_PMGR_PS_ACTUAL_MASK	(0xfU << 4)
#define APPLE_PMGR_PS_TARGET_MASK	0xfU

#define APPLE_PMGR_FLAGS \
	(APPLE_PMGR_WAS_CLKGATED | APPLE_PMGR_WAS_PWRGATED)

#define APPLE_PMGR_PS_ACTIVE		0xfU
#define APPLE_PMGR_PS_CLKGATE		0x4U
#define APPLE_PMGR_PS_PWRGATE		0x0U

#define APPLE_PMGR_PS_SET_TIMEOUT	100
#define APPLE_PMGR_MAX_PARENTS		8
#define APPLE_PMGR_MAX_PARENT_DEPTH	32

struct apple_pmgr_pwrstate {
	device_t		dev;
	struct syscon		*syscon;
	uint32_t		offset;
	char			name[32];
	int			nparents;
	phandle_t		parents[APPLE_PMGR_MAX_PARENTS];
	bool			force_disable;
	bool			force_reset;
	bool			externally_clocked;
	bool			always_on;
	struct mtx		mtx;
};

static int apple_pmgr_probe(device_t dev);
static int apple_pmgr_attach(device_t dev);
static int apple_pmgr_detach(device_t dev);
static driver_t apple_pmgr_driver;

static struct ofw_compat_data compat_data[] = {
	{"apple,t8103-pmgr-pwrstate",	1},
	{"apple,pmgr-pwrstate",		1},
	{NULL,				0}
};

static int
apple_pmgr_poll_bits(struct apple_pmgr_pwrstate *ps, uint32_t mask,
    uint32_t expected, uint32_t *curp)
{
	uint32_t cur;
	int i;

	cur = 0;
	for (i = 0; i < APPLE_PMGR_PS_SET_TIMEOUT; i++) {
		cur = SYSCON_READ_4(ps->syscon, ps->offset);
		if ((cur & mask) == expected) {
			if (curp != NULL)
				*curp = cur;
			return (0);
		}
		DELAY(1);
	}
	if (curp != NULL)
		*curp = cur;
	return (ETIMEDOUT);
}

static int
apple_pmgr_ps_set_locked(struct apple_pmgr_pwrstate *ps, uint32_t pstate,
    bool auto_enable)
{
	uint32_t cur, reg, reg_pre;
	int error, i;

	reg = SYSCON_READ_4(ps->syscon, ps->offset);

	/* Resets are synchronous, and only work if the device is powered and clocked. */
	if ((reg & APPLE_PMGR_RESET) != 0 &&
	    pstate != APPLE_PMGR_PS_ACTIVE)
		device_printf(ps->dev,
		    "PS %s: powering off with RESET active\n", ps->name);

	if (pstate != APPLE_PMGR_PS_ACTIVE &&
	    (ps->force_disable || ps->force_reset)) {
		reg_pre = reg & ~(APPLE_PMGR_AUTO_ENABLE |
		    APPLE_PMGR_FLAGS);
		if (ps->force_disable)
			reg_pre |= APPLE_PMGR_DEV_DISABLE;
		if (ps->force_reset)
			reg_pre |= APPLE_PMGR_PS_RESET;

		SYSCON_WRITE_4(ps->syscon, ps->offset, reg_pre);

		error = apple_pmgr_poll_bits(ps,
		    APPLE_PMGR_DEV_DISABLE | APPLE_PMGR_PS_RESET,
		    reg_pre & (APPLE_PMGR_DEV_DISABLE |
		    APPLE_PMGR_PS_RESET), &cur);
		if (error != 0)
			device_printf(ps->dev,
			    "PS %s: Failed to set reset/disable bits "
			    "(now: 0x%x)\n", ps->name, cur);
	}

	reg &= ~(APPLE_PMGR_DEV_DISABLE | APPLE_PMGR_PS_RESET |
	    APPLE_PMGR_AUTO_ENABLE | APPLE_PMGR_FLAGS |
	    APPLE_PMGR_PS_TARGET_MASK);
	reg |= pstate & APPLE_PMGR_PS_TARGET_MASK;

	SYSCON_WRITE_4(ps->syscon, ps->offset, reg);

	error = 0;
	cur = 0;
	for (i = 0; i < APPLE_PMGR_PS_SET_TIMEOUT; i++) {
		cur = SYSCON_READ_4(ps->syscon, ps->offset);
		if (ps->externally_clocked &&
		    pstate == APPLE_PMGR_PS_ACTIVE) {
			/*
			 * If this clock domain requires an external clock, then
			 * consider the "clock gated" state to be good enough.
			 */
			if (((cur & APPLE_PMGR_PS_ACTUAL_MASK) >>
			    APPLE_PMGR_PS_ACTUAL_SHIFT) >=
			    APPLE_PMGR_PS_CLKGATE)
				break;
		} else if (((cur & APPLE_PMGR_PS_ACTUAL_MASK) >>
		    APPLE_PMGR_PS_ACTUAL_SHIFT) == pstate)
			break;
		DELAY(1);
	}
	if (i == APPLE_PMGR_PS_SET_TIMEOUT) {
		error = ETIMEDOUT;
		device_printf(ps->dev,
		    "PS %s: Failed to reach power state 0x%x (now: 0x%x)\n",
		    ps->name, pstate, cur);
	}

	if (auto_enable) {
		/*
		 * Not all devices implement this; this is a no-op where not
		 * implemented.
		 */
		reg |= APPLE_PMGR_AUTO_ENABLE;
		SYSCON_WRITE_4(ps->syscon, ps->offset, reg);
	}

	return (error);
}

static bool
apple_pmgr_is_active_locked(struct apple_pmgr_pwrstate *ps)
{
	uint32_t reg;

	reg = SYSCON_READ_4(ps->syscon, ps->offset);

	/*
	 * We consider domains as active if they are actually on, or if they
	 * have auto-PM enabled and the intended target is on.
	 */
	return ((((reg & APPLE_PMGR_PS_ACTUAL_MASK) >>
	    APPLE_PMGR_PS_ACTUAL_SHIFT) == APPLE_PMGR_PS_ACTIVE) ||
	    (((reg & APPLE_PMGR_PS_TARGET_MASK) == APPLE_PMGR_PS_ACTIVE) &&
	    (reg & APPLE_PMGR_AUTO_ENABLE) != 0));
}

static struct apple_pmgr_pwrstate *
apple_pmgr_lookup_phandle(phandle_t xref)
{
	device_t dev;

	if (xref == 0)
		return (NULL);
	dev = OF_device_from_xref(xref);
	if (dev == NULL || device_get_driver(dev) != &apple_pmgr_driver)
		return (NULL);
	return (device_get_softc(dev));
}

static int
apple_pmgr_power_on_depth(struct apple_pmgr_pwrstate *ps, int depth)
{
	struct apple_pmgr_pwrstate *parent;
	int error, i;

	if (ps == NULL)
		return (EINVAL);
	if (depth > APPLE_PMGR_MAX_PARENT_DEPTH)
		return (ELOOP);

	for (i = 0; i < ps->nparents; i++) {
		parent = apple_pmgr_lookup_phandle(ps->parents[i]);
		if (parent == NULL) {
			device_printf(ps->dev,
			    "PS %s: parent power domain 0x%x not attached\n",
			    ps->name, ps->parents[i]);
			return (ENODEV);
		}
		error = apple_pmgr_power_on_depth(parent, depth + 1);
		if (error != 0)
			return (error);
	}

	mtx_lock_spin(&ps->mtx);
	error = apple_pmgr_ps_set_locked(ps, APPLE_PMGR_PS_ACTIVE, true);
	mtx_unlock_spin(&ps->mtx);
	return (error);
}

static int
apple_pmgr_power_off_ps(struct apple_pmgr_pwrstate *ps)
{
	int error;

	if (ps == NULL)
		return (EINVAL);
	mtx_lock_spin(&ps->mtx);
	error = apple_pmgr_ps_set_locked(ps, APPLE_PMGR_PS_PWRGATE, false);
	mtx_unlock_spin(&ps->mtx);
	return (error);
}

int
apple_pmgr_power_on(struct apple_pmgr_pwrstate *ps)
{
	return (apple_pmgr_power_on_depth(ps, 0));
}

int
apple_pmgr_power_off(struct apple_pmgr_pwrstate *ps)
{
	return (apple_pmgr_power_off_ps(ps));
}

bool
apple_pmgr_is_active(struct apple_pmgr_pwrstate *ps)
{
	bool active;

	if (ps == NULL)
		return (false);
	mtx_lock_spin(&ps->mtx);
	active = apple_pmgr_is_active_locked(ps);
	mtx_unlock_spin(&ps->mtx);
	return (active);
}

static int
apple_pmgr_reset_assert_ps(struct apple_pmgr_pwrstate *ps)
{
	if (ps == NULL)
		return (EINVAL);
	mtx_lock_spin(&ps->mtx);
	if (!apple_pmgr_is_active_locked(ps))
		device_printf(ps->dev,
		    "PS %s: asserting RESET while powered down\n",
		    ps->name);
	/* Quiesce device before asserting reset. */
	SYSCON_MODIFY_4(ps->syscon, ps->offset,
	    APPLE_PMGR_FLAGS | APPLE_PMGR_DEV_DISABLE,
	    APPLE_PMGR_DEV_DISABLE);
	SYSCON_MODIFY_4(ps->syscon, ps->offset,
	    APPLE_PMGR_FLAGS | APPLE_PMGR_PS_RESET,
	    APPLE_PMGR_PS_RESET);
	mtx_unlock_spin(&ps->mtx);
	return (0);
}

static int
apple_pmgr_reset_deassert_ps(struct apple_pmgr_pwrstate *ps)
{
	if (ps == NULL)
		return (EINVAL);
	mtx_lock_spin(&ps->mtx);
	SYSCON_MODIFY_4(ps->syscon, ps->offset,
	    APPLE_PMGR_FLAGS | APPLE_PMGR_PS_RESET, 0);
	SYSCON_MODIFY_4(ps->syscon, ps->offset,
	    APPLE_PMGR_FLAGS | APPLE_PMGR_DEV_DISABLE, 0);
	if (!apple_pmgr_is_active_locked(ps))
		device_printf(ps->dev,
		    "PS %s: RESET was deasserted while powered down\n",
		    ps->name);
	mtx_unlock_spin(&ps->mtx);
	return (0);
}

int
apple_pmgr_reset_assert(struct apple_pmgr_pwrstate *ps)
{
	return (apple_pmgr_reset_assert_ps(ps));
}

int
apple_pmgr_reset_deassert(struct apple_pmgr_pwrstate *ps)
{
	return (apple_pmgr_reset_deassert_ps(ps));
}

int
apple_pmgr_reset(struct apple_pmgr_pwrstate *ps)
{
	int error;

	error = apple_pmgr_reset_assert_ps(ps);
	if (error != 0)
		return (error);
	DELAY(1);
	return (apple_pmgr_reset_deassert_ps(ps));
}

int
apple_pmgr_reset_status(struct apple_pmgr_pwrstate *ps, bool *asserted)
{
	uint32_t reg;

	if (ps == NULL || asserted == NULL)
		return (EINVAL);
	mtx_lock_spin(&ps->mtx);
	reg = SYSCON_READ_4(ps->syscon, ps->offset);
	mtx_unlock_spin(&ps->mtx);
	*asserted = (reg & APPLE_PMGR_PS_RESET) != 0;
	return (0);
}

const char *
apple_pmgr_get_name(struct apple_pmgr_pwrstate *ps)
{
	if (ps == NULL)
		return (NULL);
	return (ps->name);
}

struct apple_pmgr_pwrstate *
apple_pmgr_from_phandle(phandle_t xref)
{
	return (apple_pmgr_lookup_phandle(xref));
}

int
apple_pmgr_power_on_phandle(phandle_t xref)
{
	struct apple_pmgr_pwrstate *ps;

	ps = apple_pmgr_lookup_phandle(xref);
	if (ps == NULL)
		return (ENODEV);
	return (apple_pmgr_power_on(ps));
}

int
apple_pmgr_power_off_phandle(phandle_t xref)
{
	struct apple_pmgr_pwrstate *ps;

	ps = apple_pmgr_lookup_phandle(xref);
	if (ps == NULL)
		return (ENODEV);
	return (apple_pmgr_power_off(ps));
}

bool
apple_pmgr_is_active_phandle(phandle_t xref)
{
	struct apple_pmgr_pwrstate *ps;

	ps = apple_pmgr_lookup_phandle(xref);
	if (ps == NULL)
		return (false);
	return (apple_pmgr_is_active(ps));
}

static int
apple_pmgr_consumer_walk(device_t consumer, bool on)
{
	phandle_t cnode, xref;
	pcell_t *cells;
	int count, error, i, ncells;

	if (consumer == NULL)
		return (EINVAL);
	cnode = ofw_bus_get_node(consumer);
	if (cnode <= 0)
		return (ENXIO);

	error = ofw_bus_parse_xref_list_get_length(cnode, "power-domains",
	    "#power-domain-cells", &count);
	if (error == ENOENT)
		return (0);
	if (error != 0)
		return (error);

	for (i = 0; i < count; i++) {
		cells = NULL;
		ncells = 0;
		xref = 0;
		error = ofw_bus_parse_xref_list_alloc(cnode, "power-domains",
		    "#power-domain-cells", i, &xref, &ncells, &cells);
		if (error != 0)
			return (error);
		if (ncells != 0) {
			if (cells != NULL)
				OF_prop_free(cells);
			return (EINVAL);
		}
		if (cells != NULL)
			OF_prop_free(cells);
		if (on)
			error = apple_pmgr_power_on_phandle(xref);
		else
			error = apple_pmgr_power_off_phandle(xref);
		if (error != 0) {
			device_printf(consumer,
			    "failed to power %s power domain %d: %d\n",
			    on ? "on" : "off", i, error);
			return (error);
		}
	}
	return (0);
}

int
apple_pmgr_power_on_consumer(device_t consumer)
{
	return (apple_pmgr_consumer_walk(consumer, true));
}

int
apple_pmgr_power_off_consumer(device_t consumer)
{
	return (apple_pmgr_consumer_walk(consumer, false));
}

static int
apple_pmgr_hwreset_map(device_t dev __unused, phandle_t xref __unused,
    int ncells, pcell_t *cells __unused, intptr_t *id)
{
	if (ncells != 0)
		return (ERANGE);
	*id = 0;
	return (0);
}

static int
apple_pmgr_hwreset_assert(device_t dev, intptr_t id, bool value)
{
	if (id != 0)
		return (EINVAL);
	if (value)
		return (apple_pmgr_reset_assert(device_get_softc(dev)));
	return (apple_pmgr_reset_deassert(device_get_softc(dev)));
}

static int
apple_pmgr_hwreset_is_asserted(device_t dev, intptr_t id, bool *value)
{
	if (id != 0)
		return (EINVAL);
	return (apple_pmgr_reset_status(device_get_softc(dev), value));
}

static int
apple_pmgr_probe(device_t dev)
{
	const struct ofw_compat_data *cd;

	if (!ofw_bus_status_okay(dev))
		return (ENXIO);

	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);

	device_set_desc(dev, "Apple PMGR power state");
	return (BUS_PROBE_DEFAULT);
}

static int
apple_pmgr_attach(device_t dev)
{
	struct apple_pmgr_pwrstate *ps;
	phandle_t node;
	pcell_t reg[2];
	uint32_t min_state;
	ssize_t len;
	int count, error, i, ncells;
	phandle_t xref;
	pcell_t *cells;
	bool active;

	ps = device_get_softc(dev);
	ps->dev = dev;
	node = ofw_bus_get_node(dev);
	if (node <= 0)
		return (ENXIO);

	len = OF_getprop(node, "label", ps->name, sizeof(ps->name) - 1);
	if (len <= 0 || len >= (ssize_t)sizeof(ps->name)) {
		device_printf(dev, "missing or invalid label property\n");
		return (EINVAL);
	}
	ps->name[len] = '\0';

	reg[0] = 0;
	reg[1] = 0;
	len = OF_getencprop(node, "reg", reg, sizeof(reg));
	if (len < (ssize_t)sizeof(reg[0])) {
		device_printf(dev, "missing or invalid reg property\n");
		return (EINVAL);
	}
	ps->offset = reg[0];

	error = syscon_get_by_ofw_node(dev, OF_parent(node), &ps->syscon);
	if (error != 0) {
		device_printf(dev, "could not find parent PMGR syscon\n");
		return (error);
	}

	count = 0;
	error = ofw_bus_parse_xref_list_get_length(node, "power-domains",
	    "#power-domain-cells", &count);
	if (error == 0 && count > 0) {
		if (count > APPLE_PMGR_MAX_PARENTS) {
			device_printf(dev,
			    "too many parent power domains (%d)\n", count);
			return (EINVAL);
		}
		for (i = 0; i < count; i++) {
			cells = NULL;
			xref = 0;
			ncells = 0;
			error = ofw_bus_parse_xref_list_alloc(node,
			    "power-domains", "#power-domain-cells", i,
			    &xref, &ncells, &cells);
			if (error != 0) {
				if (cells != NULL)
					OF_prop_free(cells);
				return (error);
			}
			if (ncells != 0) {
				OF_prop_free(cells);
				return (EINVAL);
			}
			OF_prop_free(cells);
			ps->parents[i] = xref;
		}
		ps->nparents = count;
	} else if (error != 0 && error != ENOENT) {
		device_printf(dev, "invalid power-domains property\n");
		return (error);
	}

	if (OF_getencprop(node, "apple,min-state", &min_state,
	    sizeof(min_state)) == (ssize_t)sizeof(min_state) &&
	    min_state <= APPLE_PMGR_PS_ACTIVE)
		SYSCON_MODIFY_4(ps->syscon, ps->offset,
		    APPLE_PMGR_FLAGS | APPLE_PMGR_PS_MIN_MASK,
		    (min_state & 0xfU) << APPLE_PMGR_PS_MIN_SHIFT);

	ps->force_disable = OF_hasprop(node, "apple,force-disable");
	ps->force_reset = OF_hasprop(node, "apple,force-reset");
	ps->externally_clocked = OF_hasprop(node, "apple,externally-clocked");
	ps->always_on = OF_hasprop(node, "apple,always-on");

	mtx_init(&ps->mtx, "apple_pmgr", NULL, MTX_SPIN);

	mtx_lock_spin(&ps->mtx);
	active = apple_pmgr_is_active_locked(ps);
	mtx_unlock_spin(&ps->mtx);

	if (ps->always_on) {
		if (!active) {
			device_printf(dev,
			    "always-on domain %s is not on at boot\n",
			    ps->name);
			/* Turn it on; do not recurse to a possibly-unattached parent. */
			mtx_lock_spin(&ps->mtx);
			error = apple_pmgr_ps_set_locked(ps,
			    APPLE_PMGR_PS_ACTIVE, true);
			mtx_unlock_spin(&ps->mtx);
			active = (error == 0);
		}
	}

	/* Turn on auto-PM if the domain is already on. */
	if (active) {
		mtx_lock_spin(&ps->mtx);
		SYSCON_MODIFY_4(ps->syscon, ps->offset,
		    APPLE_PMGR_FLAGS | APPLE_PMGR_AUTO_ENABLE,
		    APPLE_PMGR_AUTO_ENABLE);
		mtx_unlock_spin(&ps->mtx);
	}

	hwreset_register_ofw_provider(dev);
	return (0);
}

static int
apple_pmgr_detach(device_t dev)
{
	struct apple_pmgr_pwrstate *ps;

	ps = device_get_softc(dev);
	hwreset_unregister_ofw_provider(dev);
	mtx_destroy(&ps->mtx);
	return (0);
}

static device_method_t apple_pmgr_methods[] = {
	/* Device interface */
	DEVMETHOD(device_probe,		apple_pmgr_probe),
	DEVMETHOD(device_attach,	apple_pmgr_attach),
	DEVMETHOD(device_detach,	apple_pmgr_detach),

	/* hwreset interface */
	DEVMETHOD(hwreset_map,		apple_pmgr_hwreset_map),
	DEVMETHOD(hwreset_assert,	apple_pmgr_hwreset_assert),
	DEVMETHOD(hwreset_is_asserted,	apple_pmgr_hwreset_is_asserted),

	DEVMETHOD_END
};

static driver_t apple_pmgr_driver = {
	"apple_pmgr",
	apple_pmgr_methods,
	sizeof(struct apple_pmgr_pwrstate),
};

DRIVER_MODULE(apple_pmgr, simplebus, apple_pmgr_driver, 0, 0);
MODULE_VERSION(apple_pmgr, 1);
