/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple RTKit IPC core public interface.
 *
 * Ported from the Asahi Linux driver (drivers/soc/apple/rtkit.c and
 * include/linux/soc/apple/rtkit.h, Copyright (C) The Asahi Linux
 * Contributors, SPDX GPL-2.0-only OR MIT) under the MIT license option.
 * See apple_rtkit.c for the full notice.
 */

#ifndef _APPLE_RTKIT_H_
#define _APPLE_RTKIT_H_

#include <sys/types.h>
#include <sys/bus.h>
#include <machine/bus.h>

struct apple_rtkit;

/*
 * A shared memory buffer exchanged with a coprocessor.
 *
 * Either `buffer` (a CPU-accessible kernel virtual address) or an
 * `iomem_valid` bus_space mapping (`iomem_tag`/`iomem_handle`) must be set.
 * `iova` is the address as seen by the coprocessor.  `is_mapped` means the
 * buffer is owned by the coprocessor (SRAM) and is not freed by RTKit.
 *
 * Unlike Linux, the FreeBSD port has no default dma_alloc_coherent()
 * fallback: a consumer must provide `ops->shmem_setup` to allocate/map
 * buffers in a device-visible way (for example through SART/DART).
 */
struct apple_rtkit_shmem {
	void			*buffer;
	bus_space_tag_t		iomem_tag;
	bus_space_handle_t	iomem_handle;
	bool			iomem_valid;
	bus_size_t		size;
	uint64_t		iova;
	bool			is_mapped;
	void			*private;
};

/*
 * Implementation-specific RTKit operations.
 *
 * crashed:            Called in process context (taskqueue) when the
 *                     coprocessor has crashed, with the copied crashlog.
 * recv_message:       Called in process context for a non-system endpoint.
 * recv_message_early: Called in atomic context; return true if handled.
 * shmem_setup:        Allocate or map a shared memory buffer.  Called in
 *                     process context.  Errors are positive FreeBSD errno
 *                     values.
 * shmem_destroy:      Undo shmem_setup.  If NULL and buffer is non-NULL,
 *                     RTKit frees `buffer` with the kernel malloc(9) type.
 */
struct apple_rtkit_ops {
	void	(*crashed)(void *cookie, const void *crashlog,
		    size_t crashlog_size);
	void	(*recv_message)(void *cookie, uint8_t endpoint,
		    uint64_t message);
	bool	(*recv_message_early)(void *cookie, uint8_t endpoint,
		    uint64_t message);
	int	(*shmem_setup)(void *cookie, struct apple_rtkit_shmem *bfr);
	void	(*shmem_destroy)(void *cookie, struct apple_rtkit_shmem *bfr);
};

/*
 * Allocate and initialize an RTKit instance for `dev`.  Resolves the
 * consumer's mailbox by `mbox_name` (if non-NULL) or by `mbox_idx`, installs
 * the receive callback, creates the ordered RX taskqueue and starts the
 * mailbox.  Returns NULL on failure (logs the reason).
 *
 * The caller's PMGR power domain must already be enabled; RTKit does not
 * touch power domains or resets.
 */
struct apple_rtkit *apple_rtkit_init(device_t dev, void *cookie,
    const char *mbox_name, int mbox_idx, const struct apple_rtkit_ops *ops);

/* Stop the mailbox, drain RX work, free buffers and release all state. */
void apple_rtkit_free(struct apple_rtkit *rtk);

/*
 * Reinitialize internal state.  Must only be called while the coprocessor
 * is held in reset or quiesced.  Stops and restarts the mailbox.
 */
int apple_rtkit_reinit(struct apple_rtkit *rtk);

/* Handle the RTKit boot process after the coprocessor has been started. */
int apple_rtkit_boot(struct apple_rtkit *rtk);

/* Quiesce, wake from hibernation, shut down or power off the coprocessor. */
int apple_rtkit_quiesce(struct apple_rtkit *rtk);
int apple_rtkit_wake(struct apple_rtkit *rtk);
int apple_rtkit_shutdown(struct apple_rtkit *rtk);
int apple_rtkit_poweroff(struct apple_rtkit *rtk);
int apple_rtkit_idle(struct apple_rtkit *rtk);

bool apple_rtkit_is_running(struct apple_rtkit *rtk);
bool apple_rtkit_is_crashed(struct apple_rtkit *rtk);

/* Start an endpoint; must be called after boot. */
int apple_rtkit_start_ep(struct apple_rtkit *rtk, uint8_t endpoint);

/*
 * Send a message to an endpoint.  Returns 0 or a positive FreeBSD errno.
 * The `completion` parameter of the Linux API is omitted because the
 * FreeBSD mailbox send is synchronous (FIFO submission completed before
 * return).
 */
int apple_rtkit_send_message(struct apple_rtkit *rtk, uint8_t ep,
    uint64_t message, bool atomic);

/*
 * Process incoming messages in atomic context up to the recv_message_early
 * callback; all other messages are queued to the RX taskqueue.  Returns the
 * number of FIFO messages drained (0 if none) or EINVAL if rtk is NULL.
 */
int apple_rtkit_poll(struct apple_rtkit *rtk);

/* Check whether an endpoint was advertised by the coprocessor. */
bool apple_rtkit_has_endpoint(struct apple_rtkit *rtk, uint8_t ep);

#endif /* _APPLE_RTKIT_H_ */
