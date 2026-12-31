/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple PMGR power state public interface.
 *
 * Ported from the Asahi Linux driver (drivers/pmdomain/apple/pmgr-pwrstate.c,
 * Copyright (C) The Asahi Linux Contributors, SPDX GPL-2.0-only OR MIT)
 * under the MIT license option.  See apple_pmgr.c for the full notice.
 */

#ifndef _APPLE_PMGR_H_
#define _APPLE_PMGR_H_

#include <sys/types.h>
#include <sys/bus.h>

#include <dev/ofw/openfirm.h>

struct apple_pmgr_pwrstate;

/*
 * One PMGR power-state register (a device tree "apple,pmgr-pwrstate" node).
 * All register accesses go through the parent PMGR syscon.  Operations may be
 * called from process context or from an ithread; they use a spin mutex and
 * busy-wait polling (DELAY) and must not sleep.
 *
 * Errors are positive FreeBSD errno values.
 */

/* Power the domain on (active state, with auto-PM enabled). */
int apple_pmgr_power_on(struct apple_pmgr_pwrstate *ps);

/* Power the domain off (power-gated state, with auto-PM disabled). */
int apple_pmgr_power_off(struct apple_pmgr_pwrstate *ps);

/* Return true if the domain is actually active, or target-active with auto-PM. */
bool apple_pmgr_is_active(struct apple_pmgr_pwrstate *ps);

/* Assert/deassert the domain's reset, or pulse it (assert, delay, deassert). */
int apple_pmgr_reset_assert(struct apple_pmgr_pwrstate *ps);
int apple_pmgr_reset_deassert(struct apple_pmgr_pwrstate *ps);
int apple_pmgr_reset(struct apple_pmgr_pwrstate *ps);

/* Read the reset-asserted status into *asserted. */
int apple_pmgr_reset_status(struct apple_pmgr_pwrstate *ps, bool *asserted);

/* Device tree label (DT "label" property), never NULL for an attached ps. */
const char *apple_pmgr_get_name(struct apple_pmgr_pwrstate *ps);

/*
 * Resolve a power-domain/reset phandle (xref) to an attached power state.
 * Returns NULL if the phandle does not reference an attached apple_pmgr
 * power state.  Consumers must depend on the apple_pmgr module.
 */
struct apple_pmgr_pwrstate *apple_pmgr_from_phandle(phandle_t xref);

int apple_pmgr_power_on_phandle(phandle_t xref);
int apple_pmgr_power_off_phandle(phandle_t xref);
bool apple_pmgr_is_active_phandle(phandle_t xref);

/*
 * Power on/off every domain listed in a consumer device's "power-domains"
 * property.  Apple PMGR providers use #power-domain-cells = <0>, so each
 * entry is a single phandle.  Powering on a domain also powers on all of its
 * parent domains (the DT "power-domains" property on a pwrstate node, up to
 * eight), recursively.  Domains without a parent are done
 * first in property order; on error the domains already powered on are left
 * on (no implicit rollback).
 */
int apple_pmgr_power_on_consumer(device_t consumer);
int apple_pmgr_power_off_consumer(device_t consumer);

#endif /* _APPLE_PMGR_H_ */
