/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple SMC (System Management Controller) core public interface.
 *
 * Ported from the Asahi Linux driver (drivers/mfd/macsmc.c and
 * include/linux/mfd/macsmc.h, Copyright (C) The Asahi Linux Contributors,
 * SPDX GPL-2.0-only OR MIT) under the MIT license option.  See apple_smc.c
 * for the full notice.
 */

#ifndef _APPLE_SMC_H_
#define _APPLE_SMC_H_

#include <sys/bus.h>
#include <sys/types.h>

struct apple_smc;

/* FourCC SMC keys (natural big-endian integer order, e.g. SMC_KEY(NTAP)). */
#define _SMC_KEY(s) \
	((uint32_t)(s)[0] << 24 | (uint32_t)(s)[1] << 16 | \
	    (uint32_t)(s)[2] << 8 | (uint32_t)(s)[3])
#define SMC_KEY(s) _SMC_KEY(#s)

/* Key flags returned by apple_smc_get_key_info(). */
#define APPLE_SMC_READABLE	(1U << 7)
#define APPLE_SMC_WRITABLE	(1U << 6)
#define APPLE_SMC_FUNCTION	(1U << 4)

/* SMC firmware boot stages. */
enum apple_smc_boot_stage {
	APPLE_SMC_BOOTING = 0,
	APPLE_SMC_INITIALIZED = 1,
	APPLE_SMC_ERROR_NO_SHMEM = 2,
	APPLE_SMC_ERROR_CRASHED = 3,
};

struct apple_smc_key_info {
	uint32_t	type_code;
	uint8_t		size;
	uint8_t		flags;
};

/*
 * All functions return 0 on success or a positive FreeBSD errno value.
 * Buffers are raw SMC data; integer endianness is whatever the SMC key
 * defines (the caller interprets it).  The maximum transfer size is 255
 * bytes (one SMC command).
 */
int apple_smc_read(struct apple_smc *smc, uint32_t key, void *buf,
    size_t size);
int apple_smc_write(struct apple_smc *smc, uint32_t key, const void *buf,
    size_t size);
int apple_smc_rw(struct apple_smc *smc, uint32_t key, const void *wbuf,
    size_t wsize, void *rbuf, size_t rsize);
int apple_smc_get_key_by_index(struct apple_smc *smc, uint32_t index,
    uint32_t *key);
int apple_smc_get_key_info(struct apple_smc *smc, uint32_t key,
    struct apple_smc_key_info *info);
bool apple_smc_key_exists(struct apple_smc *smc, uint32_t key);

/* Return the SMC handle for an SMC device (used by child cell drivers). */
struct apple_smc *apple_smc_get_handle(device_t dev);

#endif /* _APPLE_SMC_H_ */
