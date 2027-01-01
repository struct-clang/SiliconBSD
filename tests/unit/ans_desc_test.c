/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Userland unit test for the pure Apple ANS2 TCB/queue descriptor helpers.
 * Runs in a FreeBSD build VM against a fake register block; it never
 * touches Apple hardware and does not test any bus_space/busdma path.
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
struct fake_ans {
	uint8_t			nvme[APPLE_ANS_NVME_WINDOW_MIN];
	struct apple_ans_tcb	admin_tcbs[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	struct apple_ans_tcb	io_tcbs[APPLE_ANS_NVME_MAX_QUEUE_DEPTH];
	uint64_t		admin_tcbs_pa;
	uint64_t		io_tcbs_pa;
	unsigned int		nvmmu_invals;
	unsigned int		last_inval_tag;
	uint32_t		nvmmu_stat;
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

int
main(void)
{
	test_constants_and_layout();
	test_boot_helpers();
	test_register_values_and_fake_regs();
	test_queue_ring();
	test_tcb_prepare();
	test_fake_linear_queues();

	if (failures != 0) {
		printf("ANS_DESC_UNIT_RESULT=FAIL checks=%u failures=%u\n",
		    checks, failures);
		return (1);
	}
	printf("ANS_DESC_UNIT_RESULT=PASS checks=%u failures=0\n", checks);
	return (0);
}
