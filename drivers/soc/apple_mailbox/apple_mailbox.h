/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple ASC/M3 coprocessor mailbox public interface.
 *
 * Ported from the Asahi Linux driver (drivers/soc/apple/mailbox.c,
 * Copyright (C) The Asahi Linux Contributors, SPDX GPL-2.0-only OR MIT)
 * under the MIT license option.  See apple_mailbox.c for the full notice.
 */

#ifndef _APPLE_MAILBOX_H_
#define _APPLE_MAILBOX_H_

#include <sys/types.h>
#include <sys/bus.h>

struct apple_mbox;

/* A single 96-bit mailbox message (64-bit payload + 32-bit endpoint). */
struct apple_mbox_msg {
	uint64_t	msg0;
	uint32_t	msg1;
};

/*
 * Receive callback, invoked from the receive interrupt ithread (or from
 * apple_mbox_poll()) without the mailbox receive spin lock held.  Must not
 * sleep; it may queue work.  Matches the Asahi Linux driver's atomic
 * callback context (the Linux driver calls it under its receive lock, the
 * FreeBSD port unlocks before invoking to allow safe taskqueue_enqueue()).
 */
typedef void (*apple_mbox_rx_fn)(struct apple_mbox *mbox,
    struct apple_mbox_msg msg, void *cookie);

/*
 * Resolve a consumer device's "mboxes" entry at index (Asahi DT
 * "#mbox-cells = <0>") to its attached mailbox.  Returns NULL if the
 * consumer has no such entry or the provider has not attached.
 */
struct apple_mbox *apple_mbox_get(device_t dev, int index);

/*
 * Look up a mailbox by name in the consumer's "mbox-names" property.
 * Returns NULL if not found.
 */
struct apple_mbox *apple_mbox_get_byname(device_t dev, const char *name);

/* Install the receive callback.  Consumers normally call this before start. */
void apple_mbox_set_rx(struct apple_mbox *mbox, apple_mbox_rx_fn rx,
    void *cookie);

/*
 * Enable/disable receive interrupts.  start() returns 0 on success, an
 * errno on failure.  Neither function handles PMGR power domains: the
 * consumer's power domain must already be up before start().
 */
int apple_mbox_start(struct apple_mbox *mbox);
void apple_mbox_stop(struct apple_mbox *mbox);

/* Drain pending receive FIFO messages; returns the count (or EINVAL). */
int apple_mbox_poll(struct apple_mbox *mbox);

/*
 * Send one message.  The transmit FIFO wait is polled with a 500 ms
 * timeout; `atomic` is accepted for Asahi API compatibility and does not
 * change the (non-sleeping) implementation.  Returns 0, ETIMEDOUT or EINVAL.
 */
int apple_mbox_send(struct apple_mbox *mbox, struct apple_mbox_msg msg,
    bool atomic);

#endif /* _APPLE_MAILBOX_H_ */
