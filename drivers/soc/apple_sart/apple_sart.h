/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple SART (Simple Address Range Translator / DMA address filter)
 * public interface.
 *
 * Ported from the Asahi Linux driver (drivers/soc/apple/sart.c,
 * Copyright (C) The Asahi Linux Contributors, SPDX GPL-2.0-only OR MIT)
 * under the MIT license option.  See apple_sart.c for the full notice.
 */

#ifndef _APPLE_SART_H_
#define _APPLE_SART_H_

#include <sys/types.h>

#include <dev/ofw/openfirm.h>

struct apple_sart;

/*
 * Add [paddr, paddr + size) to a SART's DMA allow list.  Both paddr and
 * size must be aligned to the SART's page granularity (4 KiB on all
 * supported variants).  Returns 0 on success, EINVAL for misaligned or
 * oversized regions, EBUSY if all usable entries are occupied.
 */
int apple_sart_add_allowed_region(struct apple_sart *sart, vm_paddr_t paddr,
    size_t size);

/*
 * Remove a previously added region.  paddr and size must match the values
 * passed to apple_sart_add_allowed_region().  Bootloader-populated
 * ("protected") entries are never modified.
 */
int apple_sart_remove_allowed_region(struct apple_sart *sart,
    vm_paddr_t paddr, size_t size);

/*
 * Resolve a consumer's "apple,sart" phandle to the attached SART instance.
 * Returns NULL if the referenced device has not attached (or is not a
 * SART).  Consumers must depend on the apple_sart module.
 */
struct apple_sart *apple_sart_from_phandle(phandle_t xref);

#endif /* _APPLE_SART_H_ */
