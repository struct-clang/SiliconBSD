/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Userland unit test for the pure Apple ANS2 TCB/queue, NVMe command and
 * identify helpers.  Runs in a FreeBSD build VM against a fake register
 * block and a small fake NVMe controller model; it never touches Apple
 * hardware and does not test any bus_space/busdma path.
 */

#include <sys/types.h>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "apple_ans.h"
#include "apple_ans_desc.h"

static unsigned int checks;
static unsigned int failures;

#define	CHECK(cond, ...) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);	\
		fprintf(stderr, __VA_ARGS__);				\
		fputc('\n', stderr);					\
	}								\
} while (0)

/*
 * Fake NVMe register block and TCB arrays.  The test keeps the model
 * deliberately small: registers are little-endian byte arrays (like the
 * device on arm64) and only the fields used by the descriptor helpers are
 * modelled.
 */
#define	FAKE_DMA_PA	0x90000000ULL
#define	FAKE_DMA_SIZE	(2 * APPLE_ANS_IDENTIFY_SIZE)

struct fake_ans {
	uint8_t			nvme[APPLE_ANS_NVME_WINDOW_MIN];
	struct apple_ans_tcb	admin_tcbs[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	struct apple_ans_tcb	io_tcbs[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	uint64_t		admin_tcbs_pa;
	uint64_t		io_tcbs_pa;
	unsigned int		nvmmu_invals;
	unsigned int		last_inval_tag;
	uint32_t		nvmmu_stat;
	/* Fake admin queue and DMA buffers for the bring-up model. */
	struct apple_ans_sqe	admin_sq[APPLE_ANS_NVME_AQ_DEPTH];
	struct apple_ans_cqe	admin_cq[APPLE_ANS_NVME_AQ_DEPTH];
	uint16_t		admin_cq_tail;
	uint8_t			admin_cq_phase;
	unsigned int		admin_submitted;
	uint8_t			dma[FAKE_DMA_SIZE];
	uint8_t			id_ctrl[APPLE_ANS_IDENTIFY_SIZE];
	uint8_t			id_ns[APPLE_ANS_IDENTIFY_SIZE];
	uint64_t		io_cq_pa;
	uint64_t		io_sq_pa;
};

static uint32_t
fake_read32(const struct fake_ans *f, size_t off)
{
	uint32_t v;

	CHECK(off + sizeof(v) <= sizeof(f->nvme), "read32 offset 0x%zx", off);
	if (off + sizeof(v) > sizeof(f->nvme))
		return (0);
	memcpy(&v, f->nvme + off, sizeof(v));
	return (v);
}

static void
fake_write32(struct fake_ans *f, size_t off, uint32_t v)
{
	CHECK(off + sizeof(v) <= sizeof(f->nvme), "write32 offset 0x%zx", off);
	if (off + sizeof(v) <= sizeof(f->nvme))
		memcpy(f->nvme + off, &v, sizeof(v));
}

static uint64_t
fake_read64(const struct fake_ans *f, size_t off)
{
	uint64_t v;

	CHECK(off + sizeof(v) <= sizeof(f->nvme), "read64 offset 0x%zx", off);
	if (off + sizeof(v) > sizeof(f->nvme))
		return (0);
	memcpy(&v, f->nvme + off, sizeof(v));
	return (v);
}

static void
fake_write64(struct fake_ans *f, size_t off, uint64_t v)
{
	CHECK(off + sizeof(v) <= sizeof(f->nvme), "write64 offset 0x%zx", off);
	if (off + sizeof(v) <= sizeof(f->nvme))
		memcpy(f->nvme + off, &v, sizeof(v));
}

static void
fake_inval_tcb(struct fake_ans *f, unsigned int tag)
{
	f->nvmmu_invals++;
	f->last_inval_tag = tag;
	fake_write32(f, APPLE_ANS_NVMMU_TCB_INVAL, tag);
	/* The invalidation status register is expected to read back zero. */
	CHECK(fake_read32(f, APPLE_ANS_NVMMU_TCB_STAT) == 0,
	    "NVMMU TCB_STAT not clear after invalidation");
}

static void
test_constants_and_layout(void)
{
	CHECK(sizeof(struct apple_ans_tcb) == APPLE_ANS_TCB_PITCH,
	    "TCB size %zu != pitch %u", sizeof(struct apple_ans_tcb),
	    APPLE_ANS_TCB_PITCH);
	CHECK(sizeof(struct apple_ans_tcb) == 128, "TCB size not 128");
	CHECK(offsetof(struct apple_ans_tcb, opcode) == 0, "opcode offset");
	CHECK(offsetof(struct apple_ans_tcb, dma_flags) == 1, "flags offset");
	CHECK(offsetof(struct apple_ans_tcb, command_id) == 2, "cid offset");
	CHECK(offsetof(struct apple_ans_tcb, length) == 4, "length offset");
	CHECK(offsetof(struct apple_ans_tcb, prp1) == 24, "prp1 offset");
	CHECK(offsetof(struct apple_ans_tcb, prp2) == 32, "prp2 offset");
	CHECK(offsetof(struct apple_ans_tcb, aes_iv) == 56, "aes_iv offset");
	CHECK(offsetof(struct apple_ans_tcb, aes_reserved) == 64,
	    "aes_reserved offset");
	CHECK(APPLE_ANS_NVME_MAX_QUEUE_DEPTH == 64, "max depth");
	CHECK(APPLE_ANS_TCB_ARRAY_SIZE == 0x2000, "per-queue TCB array size");
	CHECK(APPLE_ANS_TCB_ARRAY_SIZE ==
	    64 * APPLE_ANS_TCB_PITCH, "TCB array geometry");
	CHECK(APPLE_ANS_NVMMU_TCB_INVAL + sizeof(uint32_t) <=
	    APPLE_ANS_NVME_WINDOW_MIN, "inval register in nvme window");
	CHECK(APPLE_ANS_COPROC_CPU_CONTROL + sizeof(uint32_t) <=
	    APPLE_ANS_COPROC_WINDOW_MIN, "coproc register in ans window");
	CHECK(APPLE_ANS_BOOT_STATUS_OK == 0xde71ce55U, "boot status value");
	CHECK(APPLE_ANS_TCB_DMA_FROM_DEVICE == (1U << 0),
	    "from-device flag bit");
	CHECK(APPLE_ANS_TCB_DMA_TO_DEVICE == (1U << 1), "to-device flag bit");
}

static void
test_boot_helpers(void)
{
	CHECK(apple_ans_boot_status_ok(APPLE_ANS_BOOT_STATUS_OK) == 1,
	    "boot status OK recognised");
	CHECK(apple_ans_boot_status_ok(0) == 0, "zero boot status not OK");
	CHECK(apple_ans_boot_status_ok(0xde71ce54U) == 0,
	    "boot status off-by-one not OK");
	CHECK(apple_ans_boot_status_ok(0xffffffffU) == 0,
	    "all-ones boot status not OK");

	CHECK(apple_ans_boot_needs_shutdown(1) == 1,
	    "running RTKit must be shut down before reset");
	CHECK(apple_ans_boot_needs_shutdown(0) == 0,
	    "stopped RTKit needs no shutdown");

	/* Running RTKit: always shut down then reset, CPU RUN bit irrelevant. */
	CHECK(apple_ans_boot_action(1, 1) == APPLE_ANS_BOOT_ACTION_RESET,
	    "running+CPU running must reset after shutdown");
	CHECK(apple_ans_boot_action(1, 0) == APPLE_ANS_BOOT_ACTION_RESET,
	    "running+CPU stopped must reset after shutdown");
	/* Stopped RTKit and stopped CPU: full reset + RUN + boot. */
	CHECK(apple_ans_boot_action(0, 0) == APPLE_ANS_BOOT_ACTION_RESET,
	    "stopped RTKit+CPU stopped must reset");
	/* Stopped RTKit but CPU already running: never assert reset. */
	CHECK(apple_ans_boot_action(0, 1) == APPLE_ANS_BOOT_ACTION_WAKE,
	    "stopped RTKit+CPU running must wake without reset");
}

static void
test_register_values_and_fake_regs(void)
{
	struct fake_ans f;

	memset(&f, 0, sizeof(f));
	CHECK(apple_ans_linear_sq_ctrl_value() == 1, "linear SQ enable value");
	CHECK(apple_ans_max_pend_cmds_value(64) == 0x00400040U,
	    "max pending commands value 0x%08x",
	    apple_ans_max_pend_cmds_value(64));
	CHECK(apple_ans_nvmmu_num_tcbs_value(64) == 63,
	    "NVMMU NUM_TCBS value 0x%x", apple_ans_nvmmu_num_tcbs_value(64));
	CHECK(apple_ans_aqa_value(2) == 0x00010001U,
	    "AQA admin depth 2 value 0x%08x", apple_ans_aqa_value(2));
	CHECK(apple_ans_aqa_value(64) == 0x003f003fU,
	    "AQA max depth value 0x%08x", apple_ans_aqa_value(64));

	fake_write32(&f, APPLE_ANS_LINEAR_SQ_CTRL,
	    apple_ans_linear_sq_ctrl_value());
	fake_write32(&f, APPLE_ANS_MAX_PEND_CMDS_CTRL,
	    apple_ans_max_pend_cmds_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	fake_write32(&f, APPLE_ANS_NVMMU_NUM_TCBS,
	    apple_ans_nvmmu_num_tcbs_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	fake_write32(&f, APPLE_ANS_BOOT_STATUS, APPLE_ANS_BOOT_STATUS_OK);
	fake_write32(&f, APPLE_ANS_MODESEL, 0);
	fake_write32(&f, APPLE_ANS_LINEAR_ASQ_DB, 0);
	fake_write32(&f, APPLE_ANS_LINEAR_IOSQ_DB, 0);
	fake_write32(&f, APPLE_ANS_ACQ_DB, 0);
	fake_write32(&f, APPLE_ANS_IOCQ_DB, 0);

	CHECK(fake_read32(&f, APPLE_ANS_LINEAR_SQ_CTRL) == 1,
	    "linear SQ ctrl readback");
	CHECK(fake_read32(&f, APPLE_ANS_MAX_PEND_CMDS_CTRL) == 0x00400040U,
	    "max pending readback");
	CHECK(fake_read32(&f, APPLE_ANS_NVMMU_NUM_TCBS) == 63,
	    "NVMMU count readback");
	CHECK(fake_read32(&f, APPLE_ANS_BOOT_STATUS) == 0xde71ce55U,
	    "boot status readback");
	CHECK(fake_read32(&f, APPLE_ANS_MODESEL) == 0, "modesel readback");
}

static void
test_queue_ring(void)
{
	struct apple_ans_queue_state q;
	uint16_t head;

	CHECK(apple_ans_queue_init(&q, 2) == 0, "init admin depth 2");
	CHECK(q.depth == 2 && q.cq_head == 0 && q.cq_phase == 1,
	    "initial ring state");
	CHECK(apple_ans_cqe_pending(&q, 1) == 1, "phase-1 CQE pending");
	CHECK(apple_ans_cqe_pending(&q, 0) == 0, "phase-0 CQE not pending");
	CHECK(apple_ans_cqe_pending(&q, 0x0001) == 1,
	    "only status bit 0 is the phase bit");

	head = apple_ans_queue_advance_cq(&q);
	CHECK(head == 1 && q.cq_head == 1 && q.cq_phase == 1,
	    "advance head 0->1");
	head = apple_ans_queue_advance_cq(&q);
	CHECK(head == 0 && q.cq_head == 0 && q.cq_phase == 0,
	    "wrap head 1->0 and toggle phase");
	CHECK(apple_ans_cqe_pending(&q, 0) == 1, "phase-0 CQE pending after wrap");
	CHECK(apple_ans_cqe_pending(&q, 1) == 0, "phase-1 CQE not pending");

	CHECK(apple_ans_queue_init(&q, 0) == -1, "reject depth 0");
	CHECK(apple_ans_queue_init(&q, 65) == -1, "reject depth 65");
	CHECK(apple_ans_queue_init(&q, 64) == 0, "accept depth 64");
	CHECK(q.depth == 64 && q.cq_head == 0 && q.cq_phase == 1,
	    "depth 64 ring state");
	CHECK(apple_ans_queue_init(NULL, 2) == -1, "reject NULL queue");
}

static void
test_tcb_prepare(void)
{
	static struct apple_ans_tcb tcbs[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	uint8_t zero[APPLE_ANS_TCB_PITCH];
	uint64_t prp1 = 0x1122334455667000ULL;
	uint64_t prp2 = 0x00000000aabbccd0ULL;
	unsigned int tag;

	memset(tcbs, 0xa5, sizeof(tcbs));
	memset(zero, 0, sizeof(zero));

	/* Non-DMA command (identify controller style): flags must be zero. */
	apple_ans_tcb_prepare(&tcbs[0], 0, 0, 0, 0, 0);
	CHECK(memcmp(&tcbs[0], zero, sizeof(zero)) == 0,
	    "non-DMA TCB must be all zero except zero tag");
	CHECK(apple_ans_tcb_at(tcbs, 0) == &tcbs[0], "TCB tag 0 lookup");

	/* Host read from controller: from-device bit 0. */
	apple_ans_tcb_prepare(&tcbs[1], 1, 0x1234, prp1, prp2, 0);
	CHECK(tcbs[1].opcode == 0, "TCB opcode must be 0");
	CHECK(tcbs[1].command_id == 1, "TCB command id");
	CHECK(tcbs[1].length == 0x1234, "TCB length");
	CHECK(tcbs[1].prp1 == prp1, "TCB prp1");
	CHECK(tcbs[1].prp2 == prp2, "TCB prp2");
	CHECK(tcbs[1].dma_flags == APPLE_ANS_TCB_DMA_FROM_DEVICE,
	    "read flags 0x%x", tcbs[1].dma_flags);
	CHECK(tcbs[1].dma_flags == 1, "read flag bit 0");
	CHECK(tcbs[1].reserved0 == 0, "reserved0 byte");
	for (tag = 0; tag < sizeof(tcbs[1].reserved1); tag++)
		CHECK(tcbs[1].reserved1[tag] == 0, "reserved1 byte %u", tag);
	for (tag = 0; tag < sizeof(tcbs[1].reserved2); tag++)
		CHECK(tcbs[1].reserved2[tag] == 0, "reserved2 byte %u", tag);
	for (tag = 0; tag < sizeof(tcbs[1].aes_iv); tag++)
		CHECK(tcbs[1].aes_iv[tag] == 0, "aes_iv byte %u", tag);
	for (tag = 0; tag < sizeof(tcbs[1].aes_reserved); tag++)
		CHECK(tcbs[1].aes_reserved[tag] == 0, "aes_reserved byte %u",
		    tag);

	/* Host write to controller: to-device bit 1. */
	apple_ans_tcb_prepare(&tcbs[2], 2, 0x0200, prp1, 0, 1);
	CHECK(tcbs[2].command_id == 2, "TCB write command id");
	CHECK(tcbs[2].length == 0x0200, "TCB write length");
	CHECK(tcbs[2].prp1 == prp1 && tcbs[2].prp2 == 0, "TCB write PRPs");
	CHECK(tcbs[2].dma_flags == APPLE_ANS_TCB_DMA_TO_DEVICE,
	    "write flags 0x%x", tcbs[2].dma_flags);
	CHECK(tcbs[2].dma_flags == 2, "write flag bit 1");

	/* A write command with no PRP is still a non-DMA command. */
	apple_ans_tcb_prepare(&tcbs[3], 3, 0, 0, 0, 1);
	CHECK(tcbs[3].dma_flags == 0, "write without PRP must have no flags");

	/* Preparation must clear stale bytes from a previously used slot. */
	apple_ans_tcb_prepare(&tcbs[4], 4, 10, prp1, prp1, 1);
	apple_ans_tcb_prepare(&tcbs[4], 5, 20, 0, 0, 0);
	CHECK(tcbs[4].dma_flags == 0 && tcbs[4].prp1 == 0 &&
	    tcbs[4].prp2 == 0 && tcbs[4].command_id == 5,
	    "TCB reuse did not clear stale fields");

	/* Every tag in the shared 64-tag space maps to a distinct TCB slot. */
	for (tag = 0; tag < APPLE_ANS_NVME_MAX_QUEUE_DEPTH; tag++) {
		struct apple_ans_tcb *t;

		t = apple_ans_tcb_at(tcbs, tag);
		CHECK(t == &tcbs[tag], "TCB tag %u lookup", tag);
		apple_ans_tcb_prepare(t, (uint8_t)tag, (uint16_t)(tag + 1),
		    prp1 + tag, prp2 + tag, (tag & 1) != 0);
		CHECK(t->command_id == tag, "TCB loop command id %u", tag);
		CHECK(t->length == (uint16_t)(tag + 1),
		    "TCB loop length %u", tag);
		CHECK(t->dma_flags == ((tag & 1) ?
		    APPLE_ANS_TCB_DMA_TO_DEVICE :
		    APPLE_ANS_TCB_DMA_FROM_DEVICE),
		    "TCB loop flags %u", tag);
	}
	CHECK(apple_ans_tcb_at(tcbs, 64) == NULL, "reject TCB tag 64");
	CHECK(apple_ans_tcb_at(NULL, 0) == NULL, "reject NULL TCB array");
	CHECK(APPLE_ANS_NVME_MAX_QUEUE_DEPTH * sizeof(struct apple_ans_tcb) ==
	    APPLE_ANS_TCB_ARRAY_SIZE, "TCB array geometry");
}

static void
test_fake_linear_queues(void)
{
	struct fake_ans f;
	struct apple_ans_queue_state adminq, ioq;
	struct apple_ans_tcb *t;
	unsigned int tag, i;

	memset(&f, 0, sizeof(f));
	f.admin_tcbs_pa = 0x80000000ULL;
	f.io_tcbs_pa = 0x80010000ULL;
	CHECK(apple_ans_queue_init(&adminq, APPLE_ANS_NVME_AQ_DEPTH) == 0,
	    "init fake adminq");
	CHECK(apple_ans_queue_init(&ioq,
	    APPLE_ANS_NVME_MAX_QUEUE_DEPTH) == 0, "init fake ioq");

	fake_write32(&f, APPLE_ANS_LINEAR_SQ_CTRL,
	    apple_ans_linear_sq_ctrl_value());
	fake_write32(&f, APPLE_ANS_MAX_PEND_CMDS_CTRL,
	    apple_ans_max_pend_cmds_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	fake_write32(&f, APPLE_ANS_NVMMU_NUM_TCBS,
	    apple_ans_nvmmu_num_tcbs_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	fake_write64(&f, APPLE_ANS_NVMMU_ASQ_TCB_BASE, f.admin_tcbs_pa);
	fake_write64(&f, APPLE_ANS_NVMMU_IOSQ_TCB_BASE, f.io_tcbs_pa);
	CHECK(fake_read64(&f, APPLE_ANS_NVMMU_ASQ_TCB_BASE) ==
	    f.admin_tcbs_pa, "ASQ TCB base readback");
	CHECK(fake_read64(&f, APPLE_ANS_NVMMU_IOSQ_TCB_BASE) ==
	    f.io_tcbs_pa, "IOSQ TCB base readback");

	/* Admin tag 0: no DMA. */
	t = apple_ans_tcb_at(f.admin_tcbs, 0);
	CHECK(t != NULL, "admin TCB 0");
	apple_ans_tcb_prepare(t, 0, 0, 0, 0, 0);
	fake_write32(&f, APPLE_ANS_LINEAR_ASQ_DB, 0);
	CHECK(fake_read32(&f, APPLE_ANS_LINEAR_ASQ_DB) == 0,
	    "admin doorbell tag 0");
	CHECK(t->dma_flags == 0 && t->prp1 == 0, "admin tag 0 no DMA");

	/* Admin tag 1: read with PRPs. */
	t = apple_ans_tcb_at(f.admin_tcbs, 1);
	apple_ans_tcb_prepare(t, 1, 512, 0x80020000ULL, 0, 0);
	fake_write32(&f, APPLE_ANS_LINEAR_ASQ_DB, 1);
	CHECK(fake_read32(&f, APPLE_ANS_LINEAR_ASQ_DB) == 1,
	    "admin doorbell tag 1");
	CHECK(t->command_id == 1 && t->length == 512 &&
	    t->prp1 == 0x80020000ULL &&
	    t->dma_flags == APPLE_ANS_TCB_DMA_FROM_DEVICE,
	    "admin tag 1 TCB fields");

	/* Complete admin tag 0: invalidate TCB, CQ phase 1, doorbell update. */
	fake_inval_tcb(&f, 0);
	CHECK(f.nvmmu_invals == 1 && f.last_inval_tag == 0,
	    "admin invalidation count/tag");
	apple_ans_tcb_clear(&f.admin_tcbs[0]);
	CHECK(apple_ans_cqe_pending(&adminq, 1) == 1,
	    "admin CQE 0 pending phase 1");
	fake_write32(&f, APPLE_ANS_ACQ_DB, apple_ans_queue_advance_cq(&adminq));
	CHECK(fake_read32(&f, APPLE_ANS_ACQ_DB) == 1 &&
	    adminq.cq_phase == 1, "admin CQ head 1 phase 1");

	/* Complete admin tag 1: head wraps to 0 and phase becomes 0. */
	fake_inval_tcb(&f, 1);
	CHECK(f.nvmmu_invals == 2 && f.last_inval_tag == 1,
	    "admin second invalidation");
	apple_ans_tcb_clear(&f.admin_tcbs[1]);
	CHECK(apple_ans_cqe_pending(&adminq, 1) == 1,
	    "admin CQE 1 pending phase 1");
	fake_write32(&f, APPLE_ANS_ACQ_DB, apple_ans_queue_advance_cq(&adminq));
	CHECK(fake_read32(&f, APPLE_ANS_ACQ_DB) == 0 &&
	    adminq.cq_head == 0 && adminq.cq_phase == 0,
	    "admin CQ head wrapped, phase 0");
	CHECK(apple_ans_cqe_pending(&adminq, 0) == 1,
	    "admin CQE phase 0 pending");
	CHECK(apple_ans_cqe_pending(&adminq, 1) == 0,
	    "admin CQE phase 1 no longer pending");

	/* IO tag 2: host write, separate TCB array from admin. */
	f.admin_tcbs[2].command_id = 0xaa;
	t = apple_ans_tcb_at(f.io_tcbs, 2);
	CHECK(t != NULL && t != &f.admin_tcbs[2], "IO TCB 2 isolated");
	apple_ans_tcb_prepare(t, 2, 4096, 0x80030000ULL, 0, 1);
	fake_write32(&f, APPLE_ANS_LINEAR_IOSQ_DB, 2);
	CHECK(fake_read32(&f, APPLE_ANS_LINEAR_IOSQ_DB) == 2,
	    "IO doorbell tag 2");
	CHECK(t->command_id == 2 && t->length == 4096 &&
	    t->prp1 == 0x80030000ULL &&
	    t->dma_flags == APPLE_ANS_TCB_DMA_TO_DEVICE,
	    "IO tag 2 TCB fields");
	CHECK(f.admin_tcbs[0].command_id == 0 &&
	    f.admin_tcbs[1].command_id == 0 &&
	    f.admin_tcbs[2].command_id == 0xaa,
	    "IO TCB did not touch admin TCBs");

	/* Invalidate IO tag 2 and run a full 64-entry CQ wrap. */
	fake_inval_tcb(&f, 2);
	CHECK(f.nvmmu_invals == 3 && f.last_inval_tag == 2,
	    "IO invalidation");
	apple_ans_tcb_clear(&f.io_tcbs[2]);
	for (i = 0; i < APPLE_ANS_NVME_MAX_QUEUE_DEPTH; i++) {
		uint8_t want_phase;

		want_phase = ioq.cq_phase;
		CHECK(apple_ans_cqe_pending(&ioq, want_phase) == 1,
		    "IO CQE %u phase %u pending", i, want_phase);
		CHECK(apple_ans_cqe_pending(&ioq,
		    (uint16_t)(want_phase ^ 1U)) == 0,
		    "IO CQE %u opposite phase not pending", i);
		fake_write32(&f, APPLE_ANS_IOCQ_DB,
		    apple_ans_queue_advance_cq(&ioq));
		CHECK(fake_read32(&f, APPLE_ANS_IOCQ_DB) == ioq.cq_head,
		    "IO CQ doorbell head %u", i);
		if (i == APPLE_ANS_NVME_MAX_QUEUE_DEPTH - 1)
			CHECK(ioq.cq_head == 0 && ioq.cq_phase == 0,
			    "IO CQ wraps at 64 entries and toggles phase");
	}
	CHECK(ioq.cq_head == 0 && ioq.cq_phase == 0,
	    "IO CQ phase toggled once after 64 advances");

	/* Shared tag space: IO tags start above the reserved admin tags. */
	CHECK(APPLE_ANS_NVME_AQ_DEPTH == 2, "admin reserves two tags");
	for (tag = APPLE_ANS_NVME_AQ_DEPTH;
	    tag < APPLE_ANS_NVME_MAX_QUEUE_DEPTH; tag++) {
		t = apple_ans_tcb_at(f.io_tcbs, tag);
		CHECK(t == &f.io_tcbs[tag], "shared tag %u maps", tag);
	}
}


static void
test_nvme_constants_and_control(void)
{
	uint64_t cap;
	uint32_t cc;

	CHECK(APPLE_ANS_REG_CAP == 0, "CAP register offset");
	CHECK(APPLE_ANS_REG_VS == 0x8, "VS register offset");
	CHECK(APPLE_ANS_REG_CC == 0x14, "CC register offset");
	CHECK(APPLE_ANS_REG_CSTS == 0x1c, "CSTS register offset");
	CHECK(APPLE_ANS_REG_AQA == 0x24, "AQA register offset");
	CHECK(APPLE_ANS_REG_ASQ == 0x28, "ASQ register offset");
	CHECK(APPLE_ANS_REG_ACQ == 0x30, "ACQ register offset");
	CHECK(APPLE_ANS_SQE_SIZE == 64, "SQE size");
	CHECK(APPLE_ANS_CQE_SIZE == 16, "CQE size");
	CHECK(APPLE_ANS_IDENTIFY_SIZE == 4096, "identify payload size");
	CHECK(sizeof(struct apple_ans_sqe) == 64, "SQE struct size %zu",
	    sizeof(struct apple_ans_sqe));
	CHECK(sizeof(struct apple_ans_cqe) == 16, "CQE struct size %zu",
	    sizeof(struct apple_ans_cqe));
	CHECK(sizeof(struct apple_ans_identify_ctrl) == 4096,
	    "identify controller struct size");
	CHECK(sizeof(struct apple_ans_identify_ns) == 4096,
	    "identify namespace struct size");
	CHECK(offsetof(struct apple_ans_sqe, opc) == 0, "SQE opc offset");
	CHECK(offsetof(struct apple_ans_sqe, cid) == 2, "SQE cid offset");
	CHECK(offsetof(struct apple_ans_sqe, nsid) == 4, "SQE nsid offset");
	CHECK(offsetof(struct apple_ans_sqe, mptr) == 16, "SQE mptr offset");
	CHECK(offsetof(struct apple_ans_sqe, prp1) == 24, "SQE prp1 offset");
	CHECK(offsetof(struct apple_ans_sqe, prp2) == 32, "SQE prp2 offset");
	CHECK(offsetof(struct apple_ans_sqe, cdw10) == 40, "SQE cdw10 offset");
	CHECK(offsetof(struct apple_ans_sqe, cdw12) == 48, "SQE cdw12 offset");
	CHECK(offsetof(struct apple_ans_sqe, cdw15) == 60, "SQE cdw15 offset");
	CHECK(offsetof(struct apple_ans_cqe, cdw0) == 0, "CQE cdw0 offset");
	CHECK(offsetof(struct apple_ans_cqe, sqhd) == 8, "CQE sqhd offset");
	CHECK(offsetof(struct apple_ans_cqe, cid) == 12, "CQE cid offset");
	CHECK(offsetof(struct apple_ans_cqe, status) == 14,
	    "CQE status offset");
	CHECK(offsetof(struct apple_ans_identify_ctrl, sn) == 4,
	    "identify controller SN offset");
	CHECK(offsetof(struct apple_ans_identify_ctrl, mn) == 24,
	    "identify controller MN offset");
	CHECK(offsetof(struct apple_ans_identify_ctrl, fr) == 64,
	    "identify controller FR offset");
	CHECK(offsetof(struct apple_ans_identify_ctrl, sqes) == 512,
	    "identify controller SQES offset");
	CHECK(offsetof(struct apple_ans_identify_ctrl, cqes) == 513,
	    "identify controller CQES offset");
	CHECK(offsetof(struct apple_ans_identify_ctrl, nn) == 516,
	    "identify controller NN offset");
	CHECK(offsetof(struct apple_ans_identify_ns, nsze) == 0,
	    "identify namespace NSZE offset");
	CHECK(offsetof(struct apple_ans_identify_ns, flbas) == 26,
	    "identify namespace FLBAS offset");
	CHECK(offsetof(struct apple_ans_identify_ns, lbaf) == 128,
	    "identify namespace LBAF offset");

	cc = apple_ans_cc_value(0);
	CHECK(cc == 0x00460001U, "CC enable value 0x%08x", cc);
	CHECK((cc & APPLE_ANS_CC_EN) != 0, "CC.EN set");
	CHECK(apple_ans_cc_value(1) == 0x00460081U, "CC MPS=1 value 0x%08x",
	    apple_ans_cc_value(1));
	CHECK(apple_ans_cc_value(0xf) == 0x00460781U,
	    "CC MPS=15 value 0x%08x", apple_ans_cc_value(0xf));
	CHECK(apple_ans_cc_disable(cc) == 0x00460000U,
	    "CC disable clears EN only");
	CHECK(apple_ans_cc_shutdown(cc) == 0x00464001U,
	    "CC shutdown sets SHN normal 0x%08x", apple_ans_cc_shutdown(cc));
	CHECK(apple_ans_cc_shutdown(0x00460000U) == 0x00464000U,
	    "CC shutdown preserves EN=0");
	CHECK(apple_ans_cc_shutdown(0x00460081U | (3U << 14)) ==
	    (0x00460081U | (1U << 14)), "CC shutdown replaces SHN bits");

	cap = 0x00000000100007ffULL;
	CHECK(apple_ans_cap_mqes(cap) == 0x7ff, "CAP MQES");
	CHECK(apple_ans_cap_timeout(cap) == 0x10, "CAP timeout");
	CHECK(apple_ans_cap_dstrd(cap) == 0, "CAP DSTRD");
	CHECK(apple_ans_cap_mpsmin(cap) == 0, "CAP MPSMIN");
	CHECK(apple_ans_cap_mpsmax(cap) == 0, "CAP MPSMAX");
	CHECK(apple_ans_cap_supports_depth(cap, 64) == 1,
	    "CAP supports depth 64");
	CHECK(apple_ans_cap_supports_depth(cap, 1) == 1,
	    "CAP supports depth 1");
	CHECK(apple_ans_cap_supports_depth(cap, 0) == 0,
	    "CAP rejects depth 0");
	CHECK(apple_ans_cap_supports_depth(cap, 65) == 0,
	    "CAP rejects depth 65");

	cap = (3ULL << 52) | (1ULL << 48) | (5ULL << 32) |
	    (0x22ULL << 24) | 0x123ULL;
	CHECK(apple_ans_cap_mqes(cap) == 0x123, "CAP MQES high");
	CHECK(apple_ans_cap_timeout(cap) == 0x22, "CAP timeout high");
	CHECK(apple_ans_cap_dstrd(cap) == 5, "CAP DSTRD high");
	CHECK(apple_ans_cap_mpsmin(cap) == 1, "CAP MPSMIN high");
	CHECK(apple_ans_cap_mpsmax(cap) == 3, "CAP MPSMAX high");
	CHECK(apple_ans_cap_supports_depth(cap, 0x124) == 0,
	    "CAP depth above 64 rejected even if MQES allows");
	CHECK(apple_ans_cap_supports_depth(0x10000000ULL, 1) == 1,
	    "CAP MQES=0 supports depth 1");
	CHECK(apple_ans_cap_supports_depth(0x10000000ULL, 2) == 0,
	    "CAP MQES=0 rejects depth 2");

	CHECK(apple_ans_csts_ready(APPLE_ANS_CSTS_RDY) == 1, "CSTS ready");
	CHECK(apple_ans_csts_ready(0) == 0, "CSTS not ready");
	CHECK(apple_ans_csts_ready(0x3) == 1, "CSTS ready with CFS");
	CHECK(apple_ans_csts_fatal(APPLE_ANS_CSTS_CFS) == 1, "CSTS fatal");
	CHECK(apple_ans_csts_fatal(APPLE_ANS_CSTS_RDY) == 0,
	    "CSTS ready not fatal");
	CHECK(apple_ans_csts_shutdown_status(0) == 0, "CSTS SHST zero");
	CHECK(apple_ans_csts_shutdown_status(1U << 2) == 1,
	    "CSTS SHST normal");
	CHECK(apple_ans_csts_shutdown_status(3U << 2) == 3,
	    "CSTS SHST complete");
	CHECK(apple_ans_csts_shutdown_status(0xffffffffU) == 3,
	    "CSTS SHST masks bits");

	CHECK(apple_ans_sq_bytes(2) == 128, "admin SQ bytes");
	CHECK(apple_ans_cq_bytes(2) == 32, "admin CQ bytes");
	CHECK(apple_ans_sq_bytes(64) == 4096, "IO SQ bytes");
	CHECK(apple_ans_cq_bytes(64) == 1024, "IO CQ bytes");
	CHECK(apple_ans_sq_bytes(0) == 0 && apple_ans_cq_bytes(0) == 0,
	    "zero depth queue bytes");

	CHECK(apple_ans_cqe_ok(0x0001) == 1, "phase-1 success is ok");
	CHECK(apple_ans_cqe_ok(0x0000) == 1, "phase-0 success is ok");
	CHECK(apple_ans_cqe_ok(0x0003) == 0, "error status not ok");
	CHECK(apple_ans_cqe_status_code(0x0001) == 0,
	    "success status code zero");
	CHECK(apple_ans_cqe_status_code(0x0000) == 0,
	    "phase-0 success status code zero");
	CHECK(apple_ans_cqe_status_code(0x0003) == 1,
	    "invalid opcode status code 1");
	CHECK(apple_ans_cqe_status_code((0x0123U << 1) | 1U) == 0x0123,
	    "status code extraction");
	CHECK(apple_ans_cqe_status_code(0xffff) == 0x7fff,
	    "status code masks phase bit");
}

static void
test_sqe_and_identify_helpers(void)
{
	struct apple_ans_sqe s;
	struct apple_ans_identify_ns idn;
	uint64_t prp1, prp2, bytes;
	uint32_t lba, nsids[4];
	uint8_t raw[20];
	char buf[16];

	memset(&s, 0xa5, sizeof(s));
	CHECK(apple_ans_sqe_init_identify(&s, 0x1234, 1,
	    APPLE_ANS_ID_CNS_NS, 0x80000000ULL, 0x80001000ULL) == 0,
	    "identify builder");
	CHECK(s.opc == APPLE_ANS_OPC_IDENTIFY, "identify opcode");
	CHECK(s.cid == 0x1234, "identify cid");
	CHECK(s.nsid == 1, "identify nsid");
	CHECK(s.prp1 == 0x80000000ULL && s.prp2 == 0x80001000ULL,
	    "identify PRPs");
	CHECK(s.cdw10 == APPLE_ANS_ID_CNS_NS, "identify CNS");
	CHECK(s.flags == 0 && s.rsvd2 == 0 && s.rsvd3 == 0 && s.mptr == 0 &&
	    s.cdw11 == 0 && s.cdw12 == 0 && s.cdw13 == 0 &&
	    s.cdw14 == 0 && s.cdw15 == 0, "identify zeroed fields");
	CHECK(apple_ans_sqe_init_identify(NULL, 0, 0, 0, 0, 0) == -1,
	    "identify builder NULL");
	CHECK(apple_ans_sqe_init_identify(&s, 2, 0,
	    APPLE_ANS_ID_CNS_CTRL, 0x12345000ULL, 0) == 0,
	    "identify controller builder");
	CHECK(s.cdw10 == APPLE_ANS_ID_CNS_CTRL && s.prp2 == 0 &&
	    s.prp1 == 0x12345000ULL, "identify controller fields");

	memset(&s, 0xa5, sizeof(s));
	CHECK(apple_ans_sqe_init_create_cq(&s, 0x22, 1, 64,
	    0x80010000ULL, 0) == 0, "create CQ builder");
	CHECK(s.opc == APPLE_ANS_OPC_CREATE_IO_CQ, "create CQ opcode");
	CHECK(s.cid == 0x22 && s.prp1 == 0x80010000ULL, "create CQ cid/PRP");
	CHECK(s.cdw10 == ((63U << 16) | 1U), "create CQ cdw10 0x%08x", s.cdw10);
	CHECK(s.cdw11 == 0x3U, "create CQ cdw11 0x%08x", s.cdw11);
	CHECK(s.cdw12 == 0 && s.prp2 == 0, "create CQ zero fields");
	CHECK(apple_ans_sqe_init_create_cq(&s, 0x23, 1, 64,
	    0x80040000ULL, 7) == 0, "create CQ vector builder");
	CHECK(s.cdw11 == ((7U << 16) | 3U), "create CQ vector bits 0x%08x",
	    s.cdw11);
	CHECK(apple_ans_sqe_init_create_cq(NULL, 0, 1, 64, 0, 0) == -1,
	    "create CQ NULL");
	CHECK(apple_ans_sqe_init_create_cq(&s, 0, 0, 64, 0, 0) == -1,
	    "create CQ qid 0");
	CHECK(apple_ans_sqe_init_create_cq(&s, 0, 1, 0, 0, 0) == -1,
	    "create CQ depth 0");
	CHECK(apple_ans_sqe_init_create_cq(&s, 0, 1, 65, 0, 0) == -1,
	    "create CQ depth 65");

	memset(&s, 0xa5, sizeof(s));
	CHECK(apple_ans_sqe_init_create_sq(&s, 0x33, 1, 64,
	    0x80050000ULL, 1) == 0, "create SQ builder");
	CHECK(s.opc == APPLE_ANS_OPC_CREATE_IO_SQ, "create SQ opcode");
	CHECK(s.cid == 0x33 && s.prp1 == 0x80050000ULL, "create SQ cid/PRP");
	CHECK(s.cdw10 == ((63U << 16) | 1U), "create SQ cdw10 0x%08x", s.cdw10);
	CHECK(s.cdw11 == ((1U << 16) | 1U), "create SQ cdw11 0x%08x", s.cdw11);
	CHECK(apple_ans_sqe_init_create_sq(NULL, 0, 1, 64, 0, 1) == -1,
	    "create SQ NULL");
	CHECK(apple_ans_sqe_init_create_sq(&s, 0, 0, 64, 0, 1) == -1,
	    "create SQ qid 0");
	CHECK(apple_ans_sqe_init_create_sq(&s, 0, 1, 64, 0, 0) == -1,
	    "create SQ cqid 0");
	CHECK(apple_ans_sqe_init_create_sq(&s, 0, 1, 0, 0, 1) == -1,
	    "create SQ depth 0");
	CHECK(apple_ans_sqe_init_create_sq(&s, 0, 1, 65, 0, 1) == -1,
	    "create SQ depth 65");

	memset(&s, 0xa5, sizeof(s));
	CHECK(apple_ans_sqe_init_delete_sq(&s, 0x44, 1) == 0,
	    "delete SQ builder");
	CHECK(s.opc == APPLE_ANS_OPC_DELETE_IO_SQ && s.cid == 0x44 &&
	    s.cdw10 == 1 && s.cdw11 == 0 && s.prp1 == 0 && s.prp2 == 0,
	    "delete SQ fields");
	CHECK(apple_ans_sqe_init_delete_sq(NULL, 0, 1) == -1,
	    "delete SQ NULL");
	CHECK(apple_ans_sqe_init_delete_sq(&s, 0, 0) == -1,
	    "delete SQ qid 0");
	memset(&s, 0xa5, sizeof(s));
	CHECK(apple_ans_sqe_init_delete_cq(&s, 0x45, 1) == 0,
	    "delete CQ builder");
	CHECK(s.opc == APPLE_ANS_OPC_DELETE_IO_CQ && s.cid == 0x45 &&
	    s.cdw10 == 1 && s.cdw11 == 0 && s.prp1 == 0 && s.prp2 == 0,
	    "delete CQ fields");
	CHECK(apple_ans_sqe_init_delete_cq(NULL, 0, 1) == -1,
	    "delete CQ NULL");
	CHECK(apple_ans_sqe_init_delete_cq(&s, 0, 0) == -1,
	    "delete CQ qid 0");

	memset(&s, 0xff, sizeof(s));
	s.cdw12 = 0xdead0040U;
	CHECK(apple_ans_sqe_tcb_length(&s) == 0x0040,
	    "TCB length mirrors cdw12 bits 15:0");
	s.cdw12 = 0;
	CHECK(apple_ans_sqe_tcb_length(&s) == 0, "TCB length zero");

	CHECK(apple_ans_opcode_is_host_write(0x01) == 1, "write is host write");
	CHECK(apple_ans_opcode_is_host_write(0x04) == 1,
	    "write uncorrectable is host write");
	CHECK(apple_ans_opcode_is_host_write(0x08) == 1,
	    "write zeroes is host write");
	CHECK(apple_ans_opcode_is_host_write(0x09) == 1,
	    "dataset management is host write");
	CHECK(apple_ans_opcode_is_host_write(0x00) == 0, "flush not host write");
	CHECK(apple_ans_opcode_is_host_write(0x02) == 0, "read not host write");
	CHECK(apple_ans_opcode_is_host_write(0x05) == 0,
	    "compare not host write");
	CHECK(apple_ans_opcode_is_host_write(0x06) == 0,
	    "identify not host write");
	CHECK(apple_ans_opcode_is_host_write(0x0c) == 0,
	    "verify not host write");

	CHECK(apple_ans_prp_simple(0x80000100ULL, 3840, 4096,
	    &prp1, &prp2) == 0, "PRP exactly one page from offset");
	CHECK(prp1 == 0x80000100ULL && prp2 == 0,
	    "PRP single page from offset");
	CHECK(apple_ans_prp_simple(0x80000100ULL, 3841, 4096,
	    &prp1, &prp2) == 0, "PRP spills one byte into second page");
	CHECK(prp1 == 0x80000100ULL && prp2 == 0x80001000ULL,
	    "PRP second page aligned");
	CHECK(apple_ans_prp_simple(0x80000100ULL, 3840 + 4096, 4096,
	    &prp1, &prp2) == 0, "PRP two pages from offset");
	CHECK(prp1 == 0x80000100ULL && prp2 == 0x80001000ULL,
	    "PRP two-page pair");
	CHECK(apple_ans_prp_simple(0x80000100ULL, 3841 + 4096, 4096,
	    &prp1, &prp2) == -1, "PRP three pages rejected");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 4096, 4096,
	    &prp1, &prp2) == 0, "PRP aligned single page");
	CHECK(prp1 == 0x80000000ULL && prp2 == 0, "PRP aligned single fields");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 8192, 4096,
	    &prp1, &prp2) == 0, "PRP aligned two pages");
	CHECK(prp1 == 0x80000000ULL && prp2 == 0x80001000ULL,
	    "PRP aligned two-page fields");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 8193, 4096,
	    &prp1, &prp2) == -1, "PRP aligned three pages rejected");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 0, 4096,
	    &prp1, &prp2) == 0, "PRP zero length");
	CHECK(prp1 == 0 && prp2 == 0, "PRP zero length no addresses");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 16, 0,
	    &prp1, &prp2) == -1, "PRP page size zero rejected");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 16, 1000,
	    &prp1, &prp2) == -1, "PRP non-power-of-two page rejected");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 16, 4096,
	    NULL, &prp2) == -1, "PRP NULL prp1 rejected");
	CHECK(apple_ans_prp_simple(0x80000000ULL, 16, 4096,
	    &prp1, NULL) == -1, "PRP NULL prp2 rejected");
	CHECK(apple_ans_prp_simple(~(uint64_t)0 - 1, 16, 4096,
	    &prp1, &prp2) == -1, "PRP address overflow rejected");

	memset(raw, ' ', sizeof(raw));
	memcpy(raw, "C02TEST0001", 11);
	memset(buf, 'x', sizeof(buf));
	apple_ans_copy_id_string(buf, sizeof(buf), raw, sizeof(raw));
	CHECK(strcmp(buf, "C02TEST0001") == 0, "trim identify string 0x%02x",
	    (unsigned char)buf[11]);
	memset(raw, 'Z', sizeof(raw));
	memset(buf, 'x', sizeof(buf));
	apple_ans_copy_id_string(buf, 8, raw, sizeof(raw));
	CHECK(strlen(buf) == 7 && strncmp(buf, "ZZZZZZZ", 7) == 0,
	    "truncate identify string");
	memset(raw, ' ', sizeof(raw));
	memcpy(raw, "AB\0CD", 5);
	apple_ans_copy_id_string(buf, sizeof(buf), raw, sizeof(raw));
	CHECK(strcmp(buf, "AB") == 0, "NUL terminates identify string");
	memset(raw, ' ', sizeof(raw));
	apple_ans_copy_id_string(buf, sizeof(buf), raw, sizeof(raw));
	CHECK(buf[0] == '\0', "all-space identify string empty");
	memset(raw, 'Z', sizeof(raw));
	memset(buf, 'x', sizeof(buf));
	apple_ans_copy_id_string(buf, 1, raw, sizeof(raw));
	CHECK(buf[0] == '\0', "one-byte destination stays empty");
	apple_ans_copy_id_string(buf, sizeof(buf), NULL, sizeof(raw));
	CHECK(buf[0] == '\0', "NULL source yields empty string");
	apple_ans_copy_id_string(NULL, 10, raw, sizeof(raw));

	memset(&idn, 0, sizeof(idn));
	idn.nsze = 0x4000ULL;
	idn.nlbaf = 3;
	idn.flbas = 2;
	idn.lbaf[0] = (9U << 16);
	idn.lbaf[1] = (10U << 16);
	idn.lbaf[2] = (12U << 16);
	idn.lbaf[3] = (12U << 16);
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == 0, "namespace LBA size");
	CHECK(lba == 4096, "namespace LBA size 4K got %u", lba);
	CHECK(apple_ans_ns_capacity_bytes(&idn, &bytes) == 0,
	    "namespace capacity bytes");
	CHECK(bytes == 0x4000ULL * 4096ULL, "namespace capacity 64 MiB");
	idn.flbas = 0;
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == 0 && lba == 512,
	    "namespace 512-byte format");
	idn.flbas = 0x12; /* metadata bit set, format index 2 */
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == 0 && lba == 4096,
	    "FLBAS metadata bit ignored");
	idn.nlbaf = 1;
	idn.flbas = 2;
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == -1,
	    "reject format index above NLBAF");
	idn.nlbaf = 3;
	idn.flbas = 16;
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == 0 && lba == 512,
	    "FLBAS index masked to low 4 bits");
	idn.flbas = 0;
	idn.lbaf[0] = (8U << 16);
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == -1,
	    "reject LBA data size below 512");
	idn.lbaf[0] = (17U << 16);
	CHECK(apple_ans_ns_lba_size(&idn, &lba) == -1,
	    "reject LBA data size above 64K");
	idn.lbaf[0] = (12U << 16);
	idn.nsze = 0;
	CHECK(apple_ans_ns_capacity_bytes(&idn, &bytes) == 0 && bytes == 0,
	    "zero namespace capacity");
	idn.nsze = ~(uint64_t)0;
	CHECK(apple_ans_ns_capacity_bytes(&idn, &bytes) == -1,
	    "reject namespace capacity overflow");
	idn.nsze = 0x4000ULL;
	CHECK(apple_ans_ns_lba_size(NULL, &lba) == -1,
	    "reject NULL namespace");
	CHECK(apple_ans_ns_lba_size(&idn, NULL) == -1,
	    "reject NULL LBA out");
	CHECK(apple_ans_ns_capacity_bytes(&idn, NULL) == -1,
	    "reject NULL capacity out");

	nsids[0] = 0;
	nsids[1] = 0;
	nsids[2] = 3;
	nsids[3] = 7;
	CHECK(apple_ans_active_ns_first(nsids, 4) == 3,
	    "first active namespace id");
	nsids[0] = 1;
	nsids[1] = 2;
	CHECK(apple_ans_active_ns_first(nsids, 4) == 1,
	    "first active namespace id wins");
	nsids[0] = 0;
	nsids[1] = 0;
	nsids[2] = 0;
	nsids[3] = 0;
	CHECK(apple_ans_active_ns_first(nsids, 4) == 0,
	    "empty active namespace list");
	nsids[0] = 2;
	CHECK(apple_ans_active_ns_first(nsids, 0) == 0,
	    "zero-length active namespace list");
	CHECK(apple_ans_active_ns_first(NULL, 4) == 0,
	    "NULL active namespace list");
}

/*
 * Emulate one admin command: queue_submit fills the SQE/TCB, the fake
 * controller validates them, produces a CQE, and the host consumes it,
 * invalidates the TCB and rings the CQ doorbell.
 */
static void
fake_submit_admin(struct fake_ans *f, struct apple_ans_queue_state *hostq,
    struct apple_ans_tcb *tcbs, unsigned int tag,
    const struct apple_ans_sqe *sqe, int write_to_device, uint16_t expect_sc)
{
	struct apple_ans_sqe *s;
	struct apple_ans_tcb *t;
	struct apple_ans_cqe *cqe;
	uint16_t sc, cid, status, new_head, want_status;
	uint8_t phase;
	int rc, db;

	CHECK(tag < APPLE_ANS_NVME_AQ_DEPTH, "admin tag bounds %u", tag);
	db = apple_ans_queue_submit(f->admin_sq, tcbs, tag, sqe,
	    write_to_device, 1);
	CHECK(db == (int)tag, "queue_submit returns tag %u", tag);
	s = &f->admin_sq[tag];
	t = apple_ans_tcb_at(tcbs, tag);
	CHECK(s->cid == (uint16_t)tag, "SQE cid forced to tag %u", tag);
	CHECK(t != NULL, "admin TCB present");
	if (t == NULL)
		return;
	CHECK(t->opcode == 0, "TCB opcode zero");
	CHECK(t->command_id == tag, "TCB command_id tag %u", tag);
	CHECK(t->length == apple_ans_sqe_tcb_length(s),
	    "TCB length mirrors cdw12");
	CHECK(t->prp1 == s->prp1 && t->prp2 == s->prp2, "TCB PRPs");
	CHECK(t->dma_flags == (s->prp1 == 0 ? 0 :
	    (write_to_device ? APPLE_ANS_TCB_DMA_TO_DEVICE :
	    APPLE_ANS_TCB_DMA_FROM_DEVICE)),
	    "TCB DMA flags 0x%x", t->dma_flags);

	fake_write32(f, APPLE_ANS_LINEAR_ASQ_DB, (uint32_t)db);
	CHECK(fake_read32(f, APPLE_ANS_LINEAR_ASQ_DB) == (uint32_t)tag,
	    "admin SQ doorbell %u", tag);

	sc = 0;
	switch (s->opc) {
	case APPLE_ANS_OPC_IDENTIFY:
		if (s->cdw10 == APPLE_ANS_ID_CNS_CTRL && s->nsid == 0 &&
		    s->prp1 == FAKE_DMA_PA && s->prp2 == 0)
			memcpy(f->dma, f->id_ctrl, APPLE_ANS_IDENTIFY_SIZE);
		else if (s->cdw10 == APPLE_ANS_ID_CNS_NS && s->nsid == 1 &&
		    s->prp1 == FAKE_DMA_PA + APPLE_ANS_IDENTIFY_SIZE &&
		    s->prp2 == 0)
			memcpy(f->dma + APPLE_ANS_IDENTIFY_SIZE, f->id_ns,
			    APPLE_ANS_IDENTIFY_SIZE);
		else
			sc = 2;
		break;
	case APPLE_ANS_OPC_CREATE_IO_CQ:
		if (s->cdw10 ==
		    (((uint32_t)APPLE_ANS_NVME_MAX_QUEUE_DEPTH - 1U) << 16 | 1U) &&
		    s->cdw11 == 0x3U && s->prp1 == f->io_cq_pa)
			;
		else
			sc = 2;
		break;
	case APPLE_ANS_OPC_CREATE_IO_SQ:
		if (s->cdw10 ==
		    (((uint32_t)APPLE_ANS_NVME_MAX_QUEUE_DEPTH - 1U) << 16 | 1U) &&
		    s->cdw11 == ((1U << 16) | 1U) &&
		    s->prp1 == f->io_sq_pa)
			;
		else
			sc = 2;
		break;
	case APPLE_ANS_OPC_DELETE_IO_SQ:
	case APPLE_ANS_OPC_DELETE_IO_CQ:
		if (s->cdw10 == 1U && s->prp1 == 0 && s->prp2 == 0)
			;
		else
			sc = 2;
		break;
	default:
		sc = 1;
		break;
	}
	CHECK(sc == expect_sc, "completion status code %u != expected %u",
	    sc, expect_sc);

	phase = f->admin_cq_phase;
	want_status = (uint16_t)(((uint16_t)sc << 1) | (phase & 1U));
	cqe = &f->admin_cq[f->admin_cq_tail];
	memset(cqe, 0, sizeof(*cqe));
	cqe->cid = (uint16_t)tag;
	cqe->status = want_status;
	f->admin_cq_tail++;
	if (f->admin_cq_tail >= APPLE_ANS_NVME_AQ_DEPTH) {
		f->admin_cq_tail = 0;
		f->admin_cq_phase ^= 1U;
	}
	f->admin_submitted++;

	cid = 0xffff;
	status = 0xffff;
	new_head = 0xffff;
	rc = apple_ans_cqe_take(hostq, f->admin_cq, &cid, &status,
	    &new_head);
	CHECK(rc == 1, "CQE take returned %d", rc);
	if (rc == 1) {
		CHECK(cid == tag, "CQE cid %u != tag %u", cid, tag);
		CHECK(status == want_status,
		    "CQE status 0x%04x != 0x%04x", status, want_status);
		CHECK(apple_ans_cqe_status_code(status) == sc,
		    "CQE status code %u", apple_ans_cqe_status_code(status));
		CHECK(apple_ans_cqe_ok(status) == (sc == 0),
		    "CQE ok flag mismatch");
		CHECK(new_head == hostq->cq_head, "CQ head %u", new_head);
		CHECK(hostq->cq_phase == f->admin_cq_phase,
		    "CQ phase sync host %u ctrl %u", hostq->cq_phase,
		    f->admin_cq_phase);
		fake_write32(f, APPLE_ANS_ACQ_DB, new_head);
		CHECK(fake_read32(f, APPLE_ANS_ACQ_DB) == new_head,
		    "admin CQ doorbell");
	}
	fake_inval_tcb(f, tag);
	apple_ans_tcb_clear(t);
}

static void
test_fake_admin_queue_init(void)
{
	union {
		struct apple_ans_identify_ctrl c;
		uint8_t b[APPLE_ANS_IDENTIFY_SIZE];
	} idc;
	union {
		struct apple_ans_identify_ns n;
		uint8_t b[APPLE_ANS_IDENTIFY_SIZE];
	} idn;
	struct apple_ans_identify_ctrl idc_out;
	struct apple_ans_identify_ns idn_out;
	struct apple_ans_queue_state adminq, freshq;
	struct apple_ans_sqe local_sqes[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	struct apple_ans_tcb local_tcbs[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	struct apple_ans_sqe sqe;
	struct fake_ans f;
	uint64_t admin_sq_pa = 0x80000000ULL;
	uint64_t admin_cq_pa = 0x80010000ULL;
	uint64_t admin_tcb_pa = 0x80020000ULL;
	uint64_t io_tcb_pa = 0x80030000ULL;
	uint64_t bytes;
	uint32_t lba;
	char str[48];

	memset(&f, 0, sizeof(f));
	f.io_cq_pa = 0x80040000ULL;
	f.io_sq_pa = 0x80050000ULL;
	f.admin_tcbs_pa = admin_tcb_pa;
	f.io_tcbs_pa = io_tcb_pa;

	memset(&idc.b, 0x20, sizeof(idc.b));
	memcpy(idc.c.sn, "C02SILICON01", 12);
	memcpy(idc.c.mn, "SiliconBSD ANS2 Test NVMe", 25);
	memcpy(idc.c.fr, "SBLD0001", 8);
	idc.c.vid = 0x106b;
	idc.c.ssvid = 0x106b;
	idc.c.sqes = 6;
	idc.c.cqes = 4;
	idc.c.nn = 1;
	idc.c.ver = 0x00010400U;
	memcpy(f.id_ctrl, idc.b, sizeof(idc.b));

	memset(&idn.b, 0, sizeof(idn.b));
	idn.n.nsze = 0x4000ULL;
	idn.n.ncap = 0x4000ULL;
	idn.n.nuse = 0x4000ULL;
	idn.n.nlbaf = 3;
	idn.n.flbas = 2;
	idn.n.lbaf[0] = (9U << 16);
	idn.n.lbaf[1] = (10U << 16);
	idn.n.lbaf[2] = (12U << 16);
	idn.n.lbaf[3] = (12U << 16);
	memcpy(f.id_ns, idn.b, sizeof(idn.b));

	/* Controller/boot bring-up register sequence (T8103). */
	fake_write64(&f, APPLE_ANS_REG_CAP, 0x00000000100007ffULL);
	CHECK(apple_ans_cap_supports_depth(
	    fake_read64(&f, APPLE_ANS_REG_CAP),
	    APPLE_ANS_NVME_MAX_QUEUE_DEPTH) == 1, "CAP supports 64-tag IO");
	fake_write32(&f, APPLE_ANS_LINEAR_SQ_CTRL,
	    apple_ans_linear_sq_ctrl_value());
	fake_write32(&f, APPLE_ANS_MAX_PEND_CMDS_CTRL,
	    apple_ans_max_pend_cmds_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	fake_write32(&f, APPLE_ANS_NVMMU_NUM_TCBS,
	    apple_ans_nvmmu_num_tcbs_value(APPLE_ANS_NVME_MAX_QUEUE_DEPTH));
	fake_write32(&f, APPLE_ANS_REG_AQA,
	    apple_ans_aqa_value(APPLE_ANS_NVME_AQ_DEPTH));
	fake_write64(&f, APPLE_ANS_REG_ASQ, admin_sq_pa);
	fake_write64(&f, APPLE_ANS_REG_ACQ, admin_cq_pa);
	fake_write64(&f, APPLE_ANS_NVMMU_ASQ_TCB_BASE, admin_tcb_pa);
	fake_write64(&f, APPLE_ANS_NVMMU_IOSQ_TCB_BASE, io_tcb_pa);
	fake_write32(&f, APPLE_ANS_REG_CC, apple_ans_cc_value(0));
	fake_write32(&f, APPLE_ANS_REG_CSTS, APPLE_ANS_CSTS_RDY);

	CHECK(fake_read32(&f, APPLE_ANS_LINEAR_SQ_CTRL) == 1,
	    "LINEAR_SQ_CTRL value");
	CHECK(fake_read32(&f, APPLE_ANS_MAX_PEND_CMDS_CTRL) == 0x00400040U,
	    "MAX_PEND_CMDS_CTRL value");
	CHECK(fake_read32(&f, APPLE_ANS_NVMMU_NUM_TCBS) == 63,
	    "NVMMU NUM_TCBS value");
	CHECK(fake_read32(&f, APPLE_ANS_REG_AQA) == 0x00010001U,
	    "AQA value");
	CHECK(fake_read64(&f, APPLE_ANS_REG_ASQ) == admin_sq_pa,
	    "ASQ base");
	CHECK(fake_read64(&f, APPLE_ANS_REG_ACQ) == admin_cq_pa,
	    "ACQ base");
	CHECK(fake_read64(&f, APPLE_ANS_NVMMU_ASQ_TCB_BASE) == admin_tcb_pa,
	    "ASQ TCB base");
	CHECK(fake_read64(&f, APPLE_ANS_NVMMU_IOSQ_TCB_BASE) == io_tcb_pa,
	    "IOSQ TCB base");
	CHECK(fake_read32(&f, APPLE_ANS_REG_CC) == 0x00460001U,
	    "CC enable value");
	CHECK(apple_ans_csts_ready(fake_read32(&f, APPLE_ANS_REG_CSTS)) == 1,
	    "CSTS ready after enable");
	CHECK(apple_ans_csts_fatal(fake_read32(&f, APPLE_ANS_REG_CSTS)) == 0,
	    "CSTS not fatal");

	CHECK(apple_ans_queue_init(&adminq, APPLE_ANS_NVME_AQ_DEPTH) == 0,
	    "init fake adminq");
	f.admin_cq_tail = 0;
	f.admin_cq_phase = 1;

	/* Tag 0: Identify Controller. */
	CHECK(apple_ans_sqe_init_identify(&sqe, 0, 0,
	    APPLE_ANS_ID_CNS_CTRL, FAKE_DMA_PA, 0) == 0, "identify ctrl SQE");
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 0, &sqe, 0, 0);
	CHECK(f.admin_submitted == 1, "controller processed one command");
	memcpy(&idc_out, f.dma, sizeof(idc_out));
	apple_ans_copy_id_string(str, sizeof(str), idc_out.sn,
	    sizeof(idc_out.sn));
	CHECK(strcmp(str, "C02SILICON01") == 0, "identify serial '%s'", str);
	apple_ans_copy_id_string(str, sizeof(str), idc_out.mn,
	    sizeof(idc_out.mn));
	CHECK(strcmp(str, "SiliconBSD ANS2 Test NVMe") == 0,
	    "identify model '%s'", str);
	apple_ans_copy_id_string(str, sizeof(str), idc_out.fr,
	    sizeof(idc_out.fr));
	CHECK(strcmp(str, "SBLD0001") == 0, "identify firmware '%s'", str);
	CHECK(idc_out.vid == 0x106b && idc_out.sqes == 6 &&
	    idc_out.cqes == 4 && idc_out.nn == 1 &&
	    idc_out.ver == 0x00010400U, "identify controller fields");

	/* Tag 1: Identify Namespace 1 (wraps admin CQ phase to 0). */
	CHECK(apple_ans_sqe_init_identify(&sqe, 1, 1,
	    APPLE_ANS_ID_CNS_NS, FAKE_DMA_PA + APPLE_ANS_IDENTIFY_SIZE,
	    0) == 0, "identify ns SQE");
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 1, &sqe, 0, 0);
	CHECK(f.admin_submitted == 2, "two commands completed");
	CHECK(adminq.cq_head == 0 && adminq.cq_phase == 0,
	    "admin CQ wrapped phase 0");
	memcpy(&idn_out, f.dma + APPLE_ANS_IDENTIFY_SIZE, sizeof(idn_out));
	CHECK(idn_out.nsze == 0x4000ULL && idn_out.nlbaf == 3 &&
	    idn_out.flbas == 2, "identify namespace fields");
	CHECK(apple_ans_ns_lba_size(&idn_out, &lba) == 0 && lba == 4096,
	    "namespace LBA size from DMA buffer");
	CHECK(apple_ans_ns_capacity_bytes(&idn_out, &bytes) == 0 &&
	    bytes == 0x4000ULL * 4096ULL,
	    "namespace capacity from DMA buffer");

	/* Create IO CQ, Create IO SQ (phase 0 -> 1), then delete both. */
	CHECK(apple_ans_sqe_init_create_cq(&sqe, 0, 1,
	    APPLE_ANS_NVME_MAX_QUEUE_DEPTH, f.io_cq_pa, 0) == 0,
	    "create CQ SQE");
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 0, &sqe, 0, 0);
	CHECK(apple_ans_sqe_init_create_sq(&sqe, 1, 1,
	    APPLE_ANS_NVME_MAX_QUEUE_DEPTH, f.io_sq_pa, 1) == 0,
	    "create SQ SQE");
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 1, &sqe, 0, 0);
	CHECK(adminq.cq_head == 0 && adminq.cq_phase == 1,
	    "admin CQ wrapped phase 1");
	CHECK(apple_ans_sqe_init_delete_sq(&sqe, 0, 1) == 0,
	    "delete SQ SQE");
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 0, &sqe, 0, 0);
	CHECK(apple_ans_sqe_init_delete_cq(&sqe, 1, 1) == 0,
	    "delete CQ SQE");
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 1, &sqe, 0, 0);
	CHECK(f.admin_submitted == 6, "six admin commands completed");
	CHECK(f.nvmmu_invals == 6, "six NVMMU TCB invalidations");
	CHECK(adminq.cq_head == 0 && adminq.cq_phase == 0,
	    "admin CQ phase after six commands");

	/* Controller error completion: unknown opcode -> status code 1. */
	memset(&sqe, 0, sizeof(sqe));
	sqe.opc = 0x7f;
	fake_submit_admin(&f, &adminq, f.admin_tcbs, 0, &sqe, 0, 1);
	CHECK(f.admin_submitted == 7, "error command completed");
	CHECK(f.nvmmu_invals == 7, "seven NVMMU TCB invalidations");

	/* No completion pending on a fresh queue with zeroed CQ entries. */
	CHECK(apple_ans_queue_init(&freshq, APPLE_ANS_NVME_AQ_DEPTH) == 0,
	    "init fresh queue for no-pending test");
	memset(f.admin_cq, 0, sizeof(f.admin_cq));
	{
		uint16_t cid = 0xffff, status = 0xffff, nh = 0xffff;

		CHECK(apple_ans_cqe_take(&freshq, f.admin_cq, &cid,
		    &status, &nh) == 0, "no pending completion returns 0");
		CHECK(freshq.cq_head == 0 && freshq.cq_phase == 1 &&
		    cid == 0xffff && status == 0xffff && nh == 0xffff,
		    "no-pending leaves state unchanged");
		CHECK(apple_ans_cqe_take(NULL, f.admin_cq, NULL, NULL,
		    NULL) == -1, "cqe_take NULL queue");
		CHECK(apple_ans_cqe_take(&freshq, NULL, NULL, NULL,
		    NULL) == -1, "cqe_take NULL cqes");
		freshq.depth = 0;
		CHECK(apple_ans_cqe_take(&freshq, f.admin_cq, NULL, NULL,
		    NULL) == -1, "cqe_take zero depth");
		freshq.depth = 2;
		freshq.cq_head = 2;
		CHECK(apple_ans_cqe_take(&freshq, f.admin_cq, NULL, NULL,
		    NULL) == -1, "cqe_take head out of range");
	}

	/* queue_submit bounds and forced command id in the 64-tag space. */
	CHECK(apple_ans_sqe_init_identify(&sqe, 0xffff, 1,
	    APPLE_ANS_ID_CNS_NS, 0x80000000ULL, 0) == 0,
	    "local identify SQE");
	memset(local_sqes, 0, sizeof(local_sqes));
	memset(local_tcbs, 0, sizeof(local_tcbs));
	sqe.cdw12 = 0x00000007U;
	CHECK(apple_ans_admin_tag_valid(0) == 1 &&
	    apple_ans_admin_tag_valid(1) == 1, "admin tags 0/1 valid");
	CHECK(apple_ans_admin_tag_valid(2) == 0, "admin tag 2 invalid");
	CHECK(apple_ans_io_tag_valid(2) == 1 &&
	    apple_ans_io_tag_valid(63) == 1, "IO tags 2..63 valid");
	CHECK(apple_ans_io_tag_valid(0) == 0 &&
	    apple_ans_io_tag_valid(1) == 0, "IO tags 0/1 invalid");
	CHECK(apple_ans_io_tag_valid(64) == 0, "IO tag 64 invalid");

	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 2, &sqe,
	    0, 0) == 2, "submit IO tag 2");
	CHECK(local_sqes[2].cid == 2 && local_sqes[2].opc == 0x06 &&
	    local_sqes[2].cdw12 == 7, "submit copies SQE and forces cid");
	CHECK(local_tcbs[2].command_id == 2 && local_tcbs[2].length == 7 &&
	    local_tcbs[2].prp1 == 0x80000000ULL &&
	    local_tcbs[2].dma_flags == APPLE_ANS_TCB_DMA_FROM_DEVICE,
	    "submit prepares matching TCB");
	CHECK(local_sqes[0].cid == 0 && local_sqes[1].cid == 0,
	    "submit tag 2 did not touch tags 0/1");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 63,
	    &sqe, 1, 0) == 63, "submit tag 63");
	CHECK(local_sqes[63].cid == 63 && local_tcbs[63].command_id == 63 &&
	    local_tcbs[63].dma_flags == APPLE_ANS_TCB_DMA_TO_DEVICE,
	    "tag 63 TCB fields");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 64, &sqe,
	    0, 0) == -1, "reject IO tag 64");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 0, &sqe,
	    0, 0) == -1, "reject IO tag 0");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 1, &sqe,
	    0, 0) == -1, "reject IO tag 1");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 0, &sqe,
	    0, 1) == 0, "submit admin tag 0");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 1, &sqe,
	    0, 1) == 1, "submit admin tag 1");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 2, &sqe,
	    0, 1) == -1, "reject admin tag 2");
	CHECK(apple_ans_queue_submit(NULL, local_tcbs, 0, &sqe, 0, 1) == -1,
	    "reject NULL sqes");
	CHECK(apple_ans_queue_submit(local_sqes, NULL, 0, &sqe, 0, 1) == -1,
	    "reject NULL tcbs");
	CHECK(apple_ans_queue_submit(local_sqes, local_tcbs, 0, NULL,
	    0, 1) == -1, "reject NULL sqe");
}

int
main(void)
{
	test_constants_and_layout();
	test_boot_helpers();
	test_register_values_and_fake_regs();
	test_queue_ring();
	test_tcb_prepare();
	test_fake_linear_queues();
	test_nvme_constants_and_control();
	test_sqe_and_identify_helpers();
	test_fake_admin_queue_init();

	if (failures != 0) {
		printf("ANS_DESC_UNIT_RESULT=FAIL checks=%u failures=%u\n",
		    checks, failures);
		return (1);
	}
	printf("ANS_DESC_UNIT_RESULT=PASS checks=%u failures=0\n", checks);
	return (0);
}
