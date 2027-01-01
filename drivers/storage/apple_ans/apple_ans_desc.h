/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Pure ANS2 NVMMU/queue descriptor, NVMe command and identify helpers.
 *
 * The helpers here contain no MMIO or bus access so they can be shared by
 * the driver and compiled into a userland unit test in the build VM.  The
 * field rules (T8103 linear submission queue indexed by command tag,
 * NVMMU TCB prepared per tag, completion phase bit) come from the
 * documented hardware behaviour in docs/DRIVER_AUDIT.md §2.7 and are
 * written from scratch for FreeBSD.  The NVMe command and identify layouts
 * follow the NVMe specification; only the subset needed for controller
 * bring-up and read-only namespace probing is defined here.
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
 * NVMe controller configuration helpers.
 *
 * CC.EN=1, CSS=0 (NVM command set), AMS=0 (round robin), SHN=0,
 * IOSQES=6 (64-byte submission entries) and IOCQES=4 (16-byte completion
 * entries).  MPS selects the memory page size as 2^(12 + MPS); zero is the
 * 4 KiB page used by this driver.
 */
static inline uint32_t
apple_ans_cc_value(uint8_t mps)
{
	return (APPLE_ANS_CC_EN |
	    (((uint32_t)mps & APPLE_ANS_CC_MPS_MASK) <<
	    APPLE_ANS_CC_MPS_SHIFT) |
	    (6U << APPLE_ANS_CC_IOSQES_SHIFT) |
	    (4U << APPLE_ANS_CC_IOCQES_SHIFT));
}

static inline uint32_t
apple_ans_cc_disable(uint32_t cc)
{
	return (cc & ~APPLE_ANS_CC_EN);
}

static inline uint32_t
apple_ans_cc_shutdown(uint32_t cc)
{
	return ((cc & ~APPLE_ANS_CC_SHN_MASK) |
	    APPLE_ANS_CC_SHN_NORMAL);
}

static inline uint16_t
apple_ans_cap_mqes(uint64_t cap)
{
	return ((uint16_t)(cap & 0xffffU));
}

static inline uint8_t
apple_ans_cap_timeout(uint64_t cap)
{
	return ((uint8_t)((cap >> 24) & 0xffU));
}

static inline uint8_t
apple_ans_cap_dstrd(uint64_t cap)
{
	return ((uint8_t)((cap >> 32) & 0xfU));
}

static inline uint8_t
apple_ans_cap_mpsmin(uint64_t cap)
{
	return ((uint8_t)((cap >> 48) & 0xfU));
}

static inline uint8_t
apple_ans_cap_mpsmax(uint64_t cap)
{
	return ((uint8_t)((cap >> 52) & 0xfU));
}

/*
 * A queue depth is usable when it is nonzero, within the shared 64-tag
 * limit, and its zero-based MQES value fits the controller capability.
 */
static inline int
apple_ans_cap_supports_depth(uint64_t cap, uint16_t depth)
{
	if (depth == 0 || depth > APPLE_ANS_NVME_MAX_QUEUE_DEPTH)
		return (0);
	return (((uint32_t)depth - 1U) <= apple_ans_cap_mqes(cap));
}

static inline int
apple_ans_csts_ready(uint32_t csts)
{
	return ((csts & APPLE_ANS_CSTS_RDY) != 0);
}

static inline int
apple_ans_csts_fatal(uint32_t csts)
{
	return ((csts & APPLE_ANS_CSTS_CFS) != 0);
}

static inline uint32_t
apple_ans_csts_shutdown_status(uint32_t csts)
{
	return ((csts & APPLE_ANS_CSTS_SHST_MASK) >>
	    APPLE_ANS_CSTS_SHST_SHIFT);
}

static inline uint32_t
apple_ans_sq_bytes(uint16_t depth)
{
	return ((uint32_t)depth * APPLE_ANS_SQE_SIZE);
}

static inline uint32_t
apple_ans_cq_bytes(uint16_t depth)
{
	return ((uint32_t)depth * APPLE_ANS_CQE_SIZE);
}

/*
 * NVMe submission queue entry (64 bytes) and completion queue entry (16
 * bytes).  Fields are little-endian on arm64.  The T8103 linear submission
 * queue stores entries directly indexed by command tag; the tag is also
 * the NVMe command id used in the completion entry.
 */
struct apple_ans_sqe {
	uint8_t		opc;
	uint8_t		flags;
	uint16_t	cid;
	uint32_t	nsid;
	uint32_t	rsvd2;
	uint32_t	rsvd3;
	uint64_t	mptr;
	uint64_t	prp1;
	uint64_t	prp2;
	uint32_t	cdw10;
	uint32_t	cdw11;
	uint32_t	cdw12;
	uint32_t	cdw13;
	uint32_t	cdw14;
	uint32_t	cdw15;
};
_Static_assert(sizeof(struct apple_ans_sqe) == APPLE_ANS_SQE_SIZE,
    "SQE must be 64 bytes");

struct apple_ans_cqe {
	uint32_t	cdw0;
	uint32_t	rsvd1;
	uint16_t	sqhd;
	uint16_t	sqid;
	uint16_t	cid;
	uint16_t	status;
};
_Static_assert(sizeof(struct apple_ans_cqe) == APPLE_ANS_CQE_SIZE,
    "CQE must be 16 bytes");

static inline void
apple_ans_sqe_clear(struct apple_ans_sqe *sqe)
{
	uint8_t *p;
	size_t i;

	p = (uint8_t *)sqe;
	for (i = 0; i < sizeof(*sqe); i++)
		p[i] = 0;
}

/*
 * Build an Identify command.  CNS selects the structure (controller=1,
 * namespace=0, active namespace list=2); nsid is zero for controller
 * identify.  PRP1/PRP2 describe the 4 KiB result buffer.
 */
static inline int
apple_ans_sqe_init_identify(struct apple_ans_sqe *sqe, uint16_t cid,
    uint32_t nsid, uint32_t cns, uint64_t prp1, uint64_t prp2)
{
	if (sqe == NULL)
		return (-1);
	apple_ans_sqe_clear(sqe);
	sqe->opc = APPLE_ANS_OPC_IDENTIFY;
	sqe->cid = cid;
	sqe->nsid = nsid;
	sqe->prp1 = prp1;
	sqe->prp2 = prp2;
	sqe->cdw10 = cns;
	return (0);
}

/*
 * Build a Create IO Completion Queue command.  cdw10 holds QID in bits
 * 15:0 and the zero-based QSIZE in bits 31:16; cdw11 enables physically
 * contiguous queues (bit 0), interrupts (bit 1) and vector bits 31:16.
 */
static inline int
apple_ans_sqe_init_create_cq(struct apple_ans_sqe *sqe, uint16_t cid,
    uint16_t qid, uint16_t depth, uint64_t prp1, uint16_t irq_vector)
{
	if (sqe == NULL || qid == 0 || depth == 0 ||
	    depth > APPLE_ANS_NVME_MAX_QUEUE_DEPTH)
		return (-1);
	apple_ans_sqe_clear(sqe);
	sqe->opc = APPLE_ANS_OPC_CREATE_IO_CQ;
	sqe->cid = cid;
	sqe->prp1 = prp1;
	sqe->cdw10 = ((uint32_t)(depth - 1U) << 16) | qid;
	sqe->cdw11 = ((uint32_t)irq_vector << 16) | 0x3U;
	return (0);
}

/*
 * Build a Create IO Submission Queue command.  cdw10 is QID/QSIZE as for
 * Create CQ; cdw11 sets physically contiguous (bit 0) and CQID in bits
 * 31:16.  The priority bits stay zero (matching the Asahi T8103 path;
 * U-Boot additionally sets medium priority in bits 2:1).
 */
static inline int
apple_ans_sqe_init_create_sq(struct apple_ans_sqe *sqe, uint16_t cid,
    uint16_t qid, uint16_t depth, uint64_t prp1, uint16_t cqid)
{
	if (sqe == NULL || qid == 0 || cqid == 0 || depth == 0 ||
	    depth > APPLE_ANS_NVME_MAX_QUEUE_DEPTH)
		return (-1);
	apple_ans_sqe_clear(sqe);
	sqe->opc = APPLE_ANS_OPC_CREATE_IO_SQ;
	sqe->cid = cid;
	sqe->prp1 = prp1;
	sqe->cdw10 = ((uint32_t)(depth - 1U) << 16) | qid;
	sqe->cdw11 = ((uint32_t)cqid << 16) | 0x1U;
	return (0);
}

static inline int
apple_ans_sqe_init_delete_sq(struct apple_ans_sqe *sqe, uint16_t cid,
    uint16_t qid)
{
	if (sqe == NULL || qid == 0)
		return (-1);
	apple_ans_sqe_clear(sqe);
	sqe->opc = APPLE_ANS_OPC_DELETE_IO_SQ;
	sqe->cid = cid;
	sqe->cdw10 = qid;
	return (0);
}

static inline int
apple_ans_sqe_init_delete_cq(struct apple_ans_sqe *sqe, uint16_t cid,
    uint16_t qid)
{
	if (sqe == NULL || qid == 0)
		return (-1);
	apple_ans_sqe_clear(sqe);
	sqe->opc = APPLE_ANS_OPC_DELETE_IO_CQ;
	sqe->cid = cid;
	sqe->cdw10 = qid;
	return (0);
}

/*
 * The NVMMU TCB length field mirrors NVMe cdw12 bits 15:0 (the NLB field
 * for read/write commands, zero for admin commands).
 */
static inline uint16_t
apple_ans_sqe_tcb_length(const struct apple_ans_sqe *sqe)
{
	return ((uint16_t)(sqe->cdw12 & 0xffffU));
}

/*
 * Host-write opcodes need the TCB to-device DMA flag; all other data
 * commands (reads, identify, etc.) use the from-device flag.  Commands
 * without PRP1 use no DMA flag regardless of opcode.
 */
static inline int
apple_ans_opcode_is_host_write(uint8_t opc)
{
	switch (opc) {
	case 0x01:	/* Write */
	case 0x04:	/* Write Uncorrectable */
	case 0x08:	/* Write Zeroes */
	case 0x09:	/* Dataset Management */
		return (1);
	default:
		return (0);
	}
}

/*
 * Build the one- or two-page PRP pair for a buffer.  A transfer that fits
 * in the first page (or spans exactly one more page) is described directly
 * by PRP1/PRP2; larger transfers need a PRP list and are rejected (-1)
 * here.  On success *prp1 and *prp2 are set (PRP2 is zero for a single
 * page).  A zero-length transfer yields zero PRPs and succeeds.
 */
static inline int
apple_ans_prp_simple(uint64_t addr, uint32_t len, uint32_t page_size,
    uint64_t *prp1, uint64_t *prp2)
{
	uint32_t first;
	uint64_t second;

	if (prp1 == NULL || prp2 == NULL || page_size == 0 ||
	    (page_size & (page_size - 1U)) != 0)
		return (-1);
	*prp1 = 0;
	*prp2 = 0;
	if (len == 0)
		return (0);
	if (addr > (~(uint64_t)0) - (uint64_t)len)
		return (-1);
	*prp1 = addr;
	first = page_size - (uint32_t)(addr & ((uint64_t)page_size - 1U));
	if (len <= first)
		return (0);
	if (len - first > page_size)
		return (-1);
	second = (addr & ~((uint64_t)page_size - 1U)) + page_size;
	*prp2 = second;
	return (0);
}

/*
 * Minimal Identify Controller layout (4 KiB).  Only fields used during
 * bring-up are named; reserved regions preserve the NVMe-defined offsets.
 */
struct apple_ans_identify_ctrl {
	uint16_t	vid;
	uint16_t	ssvid;
	uint8_t		sn[20];
	uint8_t		mn[40];
	uint8_t		fr[8];
	uint8_t		rab;
	uint8_t		ieee[3];
	uint8_t		cmic;
	uint8_t		mdts;
	uint16_t	cntlid;
	uint32_t	ver;
	uint8_t		rsvd0[428];
	uint8_t		sqes;
	uint8_t		cqes;
	uint16_t	maxcmd;
	uint32_t	nn;
	uint8_t		rsvd1[APPLE_ANS_IDENTIFY_SIZE - 520];
};
_Static_assert(sizeof(struct apple_ans_identify_ctrl) ==
    APPLE_ANS_IDENTIFY_SIZE, "identify controller must be 4096 bytes");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ctrl, sn) == 4,
    "identify controller SN offset");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ctrl, mn) == 24,
    "identify controller MN offset");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ctrl, fr) == 64,
    "identify controller FR offset");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ctrl, sqes) ==
    512, "identify controller SQES offset");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ctrl, cqes) ==
    513, "identify controller CQES offset");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ctrl, nn) == 516,
    "identify controller NN offset");

/*
 * Minimal Identify Namespace layout (4 KiB).  FLBAS selects the LBA format
 * index (bits 3:0); each LBAF entry holds LBA data size as a power of two
 * in bits 23:16.
 */
struct apple_ans_identify_ns {
	uint64_t	nsze;
	uint64_t	ncap;
	uint64_t	nuse;
	uint8_t		nsfeat;
	uint8_t		nlbaf;
	uint8_t		flbas;
	uint8_t		mc;
	uint8_t		dpc;
	uint8_t		dps;
	uint8_t		nmic;
	uint8_t		rescap;
	uint8_t		fpi;
	uint8_t		dlfeat;
	uint8_t		rsvd0[94];
	uint32_t	lbaf[16];
	uint8_t		rsvd1[APPLE_ANS_IDENTIFY_SIZE - 192];
};
_Static_assert(sizeof(struct apple_ans_identify_ns) ==
    APPLE_ANS_IDENTIFY_SIZE, "identify namespace must be 4096 bytes");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ns, flbas) == 26,
    "identify namespace FLBAS offset");
_Static_assert(__builtin_offsetof(struct apple_ans_identify_ns, lbaf) == 128,
    "identify namespace LBAF offset");

/*
 * Copy an NVMe ASCII string field into dst, terminating on NUL (if any)
 * and trimming trailing spaces.  The destination is always NUL-terminated
 * when dstlen is nonzero.
 */
static inline void
apple_ans_copy_id_string(char *dst, size_t dstlen, const uint8_t *src,
    size_t srclen)
{
	size_t i, n;

	if (dst == NULL || dstlen == 0)
		return;
	n = 0;
	for (i = 0; i < srclen; i++) {
		if (src == NULL || src[i] == 0)
			break;
		if (n + 1 < dstlen)
			dst[n++] = (char)src[i];
	}
	while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t'))
		n--;
	dst[n] = '\0';
}

/*
 * Return the first active namespace id from an Identify CNS=2 payload
 * (a zero-terminated little-endian array of 32-bit namespace ids), or 0
 * if no active namespace is present.
 */
static inline uint32_t
apple_ans_active_ns_first(const uint32_t *nsids, size_t nentries)
{
	size_t i;

	if (nsids == NULL)
		return (0);
	for (i = 0; i < nentries; i++) {
		if (nsids[i] != 0)
			return (nsids[i]);
	}
	return (0);
}

/*
 * Resolve the namespace LBA size from FLBAS/LBAF and validate the format
 * index.  Returns 0 and sets *lba_size (bytes), or -1 on an invalid or
 * unsupported format (LBA data size exponent outside 9..16).
 */
static inline int
apple_ans_ns_lba_size(const struct apple_ans_identify_ns *ns,
    uint32_t *lba_size)
{
	uint8_t idx, lbads;
	uint32_t lbaf;

	if (ns == NULL || lba_size == NULL)
		return (-1);
	idx = (uint8_t)(ns->flbas & 0x0fU);
	if (idx > ns->nlbaf)
		return (-1);
	lbaf = ns->lbaf[idx];
	lbads = (uint8_t)((lbaf >> 16) & 0xffU);
	if (lbads < 9 || lbads > 16)
		return (-1);
	*lba_size = (1U << lbads);
	return (0);
}

/*
 * Compute namespace capacity in bytes from NSZE and the selected LBA
 * format, rejecting overflow and invalid formats.
 */
static inline int
apple_ans_ns_capacity_bytes(const struct apple_ans_identify_ns *ns,
    uint64_t *bytes)
{
	uint32_t lba_size;

	if (bytes == NULL || apple_ans_ns_lba_size(ns, &lba_size) != 0)
		return (-1);
	if (ns->nsze > (~(uint64_t)0) / (uint64_t)lba_size)
		return (-1);
	*bytes = ns->nsze * (uint64_t)lba_size;
	return (0);
}

/*
 * Completion status decoding: bit 0 is the phase tag, bits 15:1 are the
 * status field (zero means success).
 */
static inline uint16_t
apple_ans_cqe_status_code(uint16_t status)
{
	return ((uint16_t)(status >> 1));
}

static inline int
apple_ans_cqe_ok(uint16_t status)
{
	return ((status >> 1) == 0);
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
 * Try to consume a completion entry at the queue's current CQ head.
 * Returns 1 when a pending completion was taken (filling optional cid,
 * status and the new head value to ring to the CQ doorbell), 0 when no
 * completion is pending, or -1 on invalid arguments/state.
 */
static inline int
apple_ans_cqe_take(struct apple_ans_queue_state *q,
    const struct apple_ans_cqe *cqes, uint16_t *cid, uint16_t *status,
    uint16_t *new_head)
{
	const struct apple_ans_cqe *cqe;
	uint16_t head;

	if (q == NULL || cqes == NULL || q->depth == 0 ||
	    q->cq_head >= q->depth)
		return (-1);
	cqe = &cqes[q->cq_head];
	if (!apple_ans_cqe_pending(q, cqe->status))
		return (0);
	/*
	 * Order the phase-bit check before reading the remaining completion
	 * fields, matching the load/load ordering requirement for DMA-written
	 * completion queues.
	 */
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	if (cid != NULL)
		*cid = cqe->cid;
	if (status != NULL)
		*status = cqe->status;
	head = apple_ans_queue_advance_cq(q);
	if (new_head != NULL)
		*new_head = head;
	return (1);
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

/*
 * The admin queue owns the first APPLE_ANS_NVME_AQ_DEPTH tags (0..1); the
 * IO queue uses the remaining shared tags (2..63) even though its SQ array
 * has 64 slots indexed by tag.
 */
static inline int
apple_ans_admin_tag_valid(unsigned int tag)
{
	return (tag < APPLE_ANS_NVME_AQ_DEPTH);
}

static inline int
apple_ans_io_tag_valid(unsigned int tag)
{
	return (tag >= APPLE_ANS_NVME_AQ_DEPTH &&
	    tag < APPLE_ANS_NVME_MAX_QUEUE_DEPTH);
}

/*
 * Place one command in the linear submission queue and its NVMMU TCB.
 * The command id is forced to the tag, matching the T8103 shared-tag
 * model; returns the tag to write to the queue doorbell, or -1 on invalid
 * arguments.  Admin submissions accept tags 0..1 and IO submissions accept
 * tags 2..63; the caller uses the queue's own SQE and TCB arrays.
 */
static inline int
apple_ans_queue_submit(struct apple_ans_sqe *sqes,
    struct apple_ans_tcb *tcbs, unsigned int tag,
    const struct apple_ans_sqe *sqe, int write_to_device, int is_adminq)
{
	if (sqes == NULL || tcbs == NULL || sqe == NULL)
		return (-1);
	if (is_adminq ? !apple_ans_admin_tag_valid(tag) :
	    !apple_ans_io_tag_valid(tag))
		return (-1);
	sqes[tag] = *sqe;
	sqes[tag].cid = (uint16_t)tag;
	apple_ans_tcb_prepare(&tcbs[tag], (uint8_t)tag,
	    apple_ans_sqe_tcb_length(&sqes[tag]), sqes[tag].prp1,
	    sqes[tag].prp2, write_to_device);
	return ((int)tag);
}

#endif /* _APPLE_ANS_DESC_H_ */
