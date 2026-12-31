/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple DART (Device Address Resolution Table) public interface.
 *
 * This is a clean reimplementation written for FreeBSD from the documented
 * DART register interface.  See apple_dart.c for details.
 */

#ifndef _APPLE_DART_H_
#define _APPLE_DART_H_

#include <sys/types.h>
#include <sys/bus.h>

#include <dev/ofw/openfirm.h>

struct apple_dart;

/*
 * Resolve an OFW phandle/xref (for example from an "iommus" property) to an
 * attached DART.  Returns NULL if the phandle is not an attached apple_dart.
 * Consumers must depend on the apple_dart module.
 */
struct apple_dart *apple_dart_from_phandle(phandle_t xref);

/* Read-only state queries; never touch hardware. */
bool apple_dart_is_locked(struct apple_dart *dart);
bool apple_dart_supports_bypass(struct apple_dart *dart);

/*
 * Bypass-first control.  These program every stream of the DART and require
 * that the DART is not locked by firmware and (for bypass) that it reports
 * bypass support.  No page-table translation is implemented yet.  Both
 * operations are non-sleeping and return positive FreeBSD errno values.
 * The caller is responsible for ensuring no consumer is doing DMA while
 * changing the mode.
 */
int apple_dart_enable_bypass(struct apple_dart *dart);
int apple_dart_disable_dma(struct apple_dart *dart);

#endif /* _APPLE_DART_H_ */
