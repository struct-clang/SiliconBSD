/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Pure ANS2 NVMMU/queue descriptor and ring helpers.
 *
 * The helpers here contain no MMIO or bus access so they can be shared by
 * the driver and compiled into a userland unit test in the build VM.  The
 * field rules (T8103 linear submission queue indexed by command tag,
 * NVMMU TCB prepared per tag, completion phase bit) come from the
 * documented hardware behaviour in docs/DRIVER_AUDIT.md §2.7 and are
 * written from scratch for FreeBSD.
 */

#ifndef _APPLE_ANS_DESC_H_
#define _APPLE_ANS_DESC_H_

#include <sys/types.h>

#include "apple_ans.h"

/*
 * Queue ring state for the single completion queue belonging to an admin
 * or IO queue.  The T8103 linear submission queue is indexed by command
 * tag and has no tail pointer in memory; its doorbell receives the tag.
 */
struct apple_ans_queue_state {
	uint16_t	depth;
	uint16_t	cq_head;
	uint8_t		cq_phase;
};

/*
 * Explicit RTKit boot/reset sequencing decisions.
 *
 * A running RTKit instance must be shut down cleanly before the PMGR reset
 * is asserted.  Once the coprocessor RUN bit is clear the reset/init path
 * asserts reset, reinitializes RTKit, deasserts reset, sets RUN and calls
 * apple_rtkit_boot().  If the CPU is already running but our RTKit instance
 * is not (for example firmware left running by a previous boot stage) the
 * reset must not be asserted underneath it; the wake path is used instead.
 */
enum apple_ans_boot_action {
	APPLE_ANS_BOOT_ACTION_RESET = 0,
	APPLE_ANS_BOOT_ACTION_WAKE = 1,
};

static inline int
apple_ans_boot_status_ok(uint32_t status)
{
	return (status == APPLE_ANS_BOOT_STATUS_OK);
}

static inline int
apple_ans_boot_needs_shutdown(int rtk_running)
{
	return (rtk_running != 0);
}

static inline enum apple_ans_boot_action
apple_ans_boot_action(int rtk_running, int cpu_running)
{
	if (apple_ans_boot_needs_shutdown(rtk_running) || !cpu_running)
		return (APPLE_ANS_BOOT_ACTION_RESET);
	return (APPLE_ANS_BOOT_ACTION_WAKE);
}

/*
 * T8103 controller setup values.
 *
 * LINEAR_SQ_CTRL enables the linear submission queue/NVMMU path.
 * MAX_PEND_CMDS_CTRL holds the maximum queue depth in both 16-bit halves.
 * NVMMU_NUM_TCBS is zero-based (max depth - 1).  AQA stores the zero-based
 * admin queue depth in both 16-bit halves.
 */
static inline uint32_t
apple_ans_linear_sq_ctrl_value(void)
{
	return (APPLE_ANS_LINEAR_SQ_EN);
}

static inline uint32_t
apple_ans_max_pend_cmds_value(uint16_t depth)
{
	return ((uint32_t)depth | ((uint32_t)depth << 16));
}

static inline uint32_t
apple_ans_nvmmu_num_tcbs_value(uint16_t depth)
{
	return (depth == 0 ? 0 : (uint32_t)depth - 1);
}

static inline uint32_t
apple_ans_aqa_value(uint16_t depth)
{
	uint32_t v;

	v = (depth == 0 ? 0 : (uint32_t)depth - 1);
	return (v | (v << 16));
}

/*
 * Initialize completion-ring tracking.  The initial phase is 1 so that a
 * freshly zeroed completion queue is not mistaken for a full one.  Returns
 * 0 on success and -1 for an invalid queue depth.
 */
static inline int
apple_ans_queue_init(struct apple_ans_queue_state *q, uint16_t depth)
{
	if (q == NULL || depth == 0 ||
	    depth > APPLE_ANS_NVME_MAX_QUEUE_DEPTH)
		return (-1);
	q->depth = depth;
	q->cq_head = 0;
	q->cq_phase = 1;
	return (0);
}

/*
 * NVMe completion entries carry the phase bit in bit 0 of the status
 * field.  The status word is passed as the little-endian value stored in
 * the completion entry (the bit position is endian-independent).
 */
static inline int
apple_ans_cqe_pending(const struct apple_ans_queue_state *q, uint16_t status)
{
	return ((status & 1U) == q->cq_phase);
}

/*
 * Advance the completion head by one entry, wrapping and toggling the
 * phase bit.  Returns the new head value to write to the CQ doorbell.
 */
static inline uint16_t
apple_ans_queue_advance_cq(struct apple_ans_queue_state *q)
{
	uint32_t next;

	next = (uint32_t)q->cq_head + 1U;
	if (next >= q->depth) {
		q->cq_head = 0;
		q->cq_phase ^= 1U;
	} else {
		q->cq_head = (uint16_t)next;
	}
	return (q->cq_head);
}

/*
 * Return the TCB for a command tag, or NULL if the tag is outside the
 * shared 64-tag space.
 */
static inline struct apple_ans_tcb *
apple_ans_tcb_at(struct apple_ans_tcb *tcbs, unsigned int tag)
{
	if (tcbs == NULL || tag >= APPLE_ANS_NVME_MAX_QUEUE_DEPTH)
		return (NULL);
	return (&tcbs[tag]);
}

static inline void
apple_ans_tcb_clear(struct apple_ans_tcb *tcb)
{
	uint8_t *p;
	size_t i;

	p = (uint8_t *)tcb;
	for (i = 0; i < sizeof(*tcb); i++)
		p[i] = 0;
}

/*
 * Prepare one NVMMU TCB for a command tag.  On T8103 the TCB opcode byte
 * is zero; the NVMe command itself lives in the submission queue entry
 * indexed by the same tag.  DMA flags are zero for commands without a
 * data pointer, otherwise bit 1 (to-device) for a host write and bit 0
 * (from-device) for a host read.  `write_to_device` is true for NVMe write
 * commands (host to controller).
 */
static inline void
apple_ans_tcb_prepare(struct apple_ans_tcb *tcb, uint8_t command_id,
    uint16_t length, uint64_t prp1, uint64_t prp2, int write_to_device)
{
	apple_ans_tcb_clear(tcb);
	tcb->opcode = 0;
	tcb->command_id = command_id;
	tcb->length = length;
	tcb->prp1 = prp1;
	tcb->prp2 = prp2;
	if (prp1 == 0)
		tcb->dma_flags = 0;
	else if (write_to_device)
		tcb->dma_flags = APPLE_ANS_TCB_DMA_TO_DEVICE;
	else
		tcb->dma_flags = APPLE_ANS_TCB_DMA_FROM_DEVICE;
}

#endif /* _APPLE_ANS_DESC_H_ */
