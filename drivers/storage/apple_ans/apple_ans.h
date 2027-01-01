/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple ANS2 NVMe platform controller constants and descriptor layouts.
 *
 * This is an independent FreeBSD implementation written from publicly
 * documented hardware behaviour and the NVMe specification.  The GPL-2.0
 * Linux driver (drivers/nvme/host/apple.c) and GPL-2.0+ U-Boot driver
 * (drivers/nvme/nvme_apple.c) were consulted only as factual descriptions
 * of register offsets, bit positions and descriptor layout; no code is
 * copied.  See apple_ans.c for the full notice.
 */

#ifndef _APPLE_ANS_H_
#define _APPLE_ANS_H_

#include <sys/types.h>

/*
 * The T8103 DT node has two MMIO windows ("nvme" and "ans").  Minimum
 * window sizes checked by the driver; the "ans" window is the ASC
 * coprocessor control block also used by the mailbox/RTKit stack.
 */
#define	APPLE_ANS_NVME_WINDOW_MIN	0x40000
#define	APPLE_ANS_COPROC_WINDOW_MIN	0x4000

/* ASC/coprocessor ("ans") register used to start/stop the ANS CPU. */
#define	APPLE_ANS_COPROC_CPU_CONTROL		0x0044
#define	APPLE_ANS_COPROC_CPU_CONTROL_RUN	(1U << 4)

/*
 * T8103 NVMe register offsets (relative to the "nvme" window).  Standard
 * NVMe CAP/VS/CC/CSTS/AQA/ASQ/ACQ offsets come from <dev/nvme/nvme.h>.
 */
#define	APPLE_ANS_MAX_PEND_CMDS_CTRL	0x01210	/* T8103 queue depth */
#define	APPLE_ANS_BOOT_STATUS		0x01300
#define	APPLE_ANS_BOOT_STATUS_OK	0xde71ce55U
#define	APPLE_ANS_MODESEL		0x01304
#define	APPLE_ANS_UNKNOWN_CTRL		0x24008
#define	APPLE_ANS_PRP_NULL_CHECK	(1U << 11)
#define	APPLE_ANS_LINEAR_SQ_CTRL	0x24908
#define	APPLE_ANS_LINEAR_SQ_EN		(1U << 0)
#define	APPLE_ANS_LINEAR_ASQ_DB		0x2490c
#define	APPLE_ANS_LINEAR_IOSQ_DB	0x24910
#define	APPLE_ANS_ACQ_DB		0x01004
#define	APPLE_ANS_IOCQ_DB		0x0100c

/*
 * Standard NVMe controller registers within the "nvme" window and bit
 * definitions used by the queue/controller setup path.  The offsets match
 * <dev/nvme/nvme.h>; they are repeated here so the pure helpers remain
 * self-contained for the userland unit test.
 */
#define	APPLE_ANS_REG_CAP		0x0000	/* 64-bit capabilities */
#define	APPLE_ANS_REG_VS		0x0008	/* 32-bit version */
#define	APPLE_ANS_REG_CC		0x0014	/* 32-bit controller config */
#define	APPLE_ANS_REG_CSTS		0x001c	/* 32-bit controller status */
#define	APPLE_ANS_REG_AQA		0x0024	/* 32-bit admin queue attrs */
#define	APPLE_ANS_REG_ASQ		0x0028	/* 64-bit admin SQ base */
#define	APPLE_ANS_REG_ACQ		0x0030	/* 64-bit admin CQ base */

#define	APPLE_ANS_CC_EN			(1U << 0)
#define	APPLE_ANS_CC_MPS_SHIFT		7
#define	APPLE_ANS_CC_MPS_MASK		0xfU
#define	APPLE_ANS_CC_SHN_SHIFT		14
#define	APPLE_ANS_CC_SHN_MASK		(3U << APPLE_ANS_CC_SHN_SHIFT)
#define	APPLE_ANS_CC_SHN_NORMAL		(1U << APPLE_ANS_CC_SHN_SHIFT)
#define	APPLE_ANS_CC_IOSQES_SHIFT	16
#define	APPLE_ANS_CC_IOCQES_SHIFT	20

#define	APPLE_ANS_CSTS_RDY		(1U << 0)
#define	APPLE_ANS_CSTS_CFS		(1U << 1)
#define	APPLE_ANS_CSTS_SHST_SHIFT	2
#define	APPLE_ANS_CSTS_SHST_MASK	(3U << APPLE_ANS_CSTS_SHST_SHIFT)

/*
 * NVMe command/completion queue entry sizes and identify payload size.
 * T8103 linear submission queues store one 64-byte SQE per command tag at
 * offset tag * APPLE_ANS_SQE_SIZE; completion queues store 16-byte CQEs.
 */
#define	APPLE_ANS_SQE_SIZE		64
#define	APPLE_ANS_CQE_SIZE		16
#define	APPLE_ANS_IDENTIFY_SIZE		4096

/* NVMe admin opcodes used before IO queues exist. */
#define	APPLE_ANS_OPC_DELETE_IO_SQ	0x00
#define	APPLE_ANS_OPC_CREATE_IO_SQ	0x01
#define	APPLE_ANS_OPC_DELETE_IO_CQ	0x04
#define	APPLE_ANS_OPC_CREATE_IO_CQ	0x05
#define	APPLE_ANS_OPC_IDENTIFY		0x06

/* Identify CNS (controller or namespace structure) values. */
#define	APPLE_ANS_ID_CNS_NS		0x00
#define	APPLE_ANS_ID_CNS_CTRL		0x01
#define	APPLE_ANS_ID_CNS_ACTIVE_NS	0x02

#define	APPLE_ANS_NVMMU_NUM_TCBS	0x28100
#define	APPLE_ANS_NVMMU_ASQ_TCB_BASE	0x28108
#define	APPLE_ANS_NVMMU_IOSQ_TCB_BASE	0x28110
#define	APPLE_ANS_NVMMU_TCB_INVAL	0x28118
#define	APPLE_ANS_NVMMU_TCB_STAT	0x28120

/*
 * T8132 uses an alternate IO queue size/count register set at
 * 0x1200/0x1208/0x1210; T8103 uses APPLE_ANS_MAX_PEND_CMDS_CTRL above.
 * Only the T8103 layout is supported by this driver.
 */

/*
 * Queue and command-tag geometry.
 *
 * Admin and IO queues share one 64-tag space and one interrupt; the admin
 * queue is kept at depth 2 and a single IO queue is used.  Each queue has
 * its own 64-slot NVMMU TCB array (64 * 0x80 = 0x2000 bytes); the NVMMU
 * register count is zero-based (63 for depth 64).  Note: U-Boot allocates
 * a 0x4000-byte array per queue and programs count 127, whereas the Linux
 * driver and m1n1 address 64 tags at 0x80 pitch; this driver follows the
 * 64-slot/0x2000 layout and records the difference.
 */
#define	APPLE_ANS_NVME_AQ_DEPTH		2
#define	APPLE_ANS_NVME_MAX_QUEUE_DEPTH	64
#define	APPLE_ANS_NVME_MAX_TAG		0x40
#define	APPLE_ANS_TCB_PITCH		0x80
#define	APPLE_ANS_TCB_ARRAY_SIZE	\
	(APPLE_ANS_NVME_MAX_QUEUE_DEPTH * APPLE_ANS_TCB_PITCH)
#define	APPLE_ANS_TCB_DMA_FROM_DEVICE	(1U << 0)
#define	APPLE_ANS_TCB_DMA_TO_DEVICE	(1U << 1)
#define	APPLE_ANS_BOOT_TIMEOUT_MS	1000
#define	APPLE_ANS_BOOT_POLL_DELAY_US	1000
#define	APPLE_ANS_CMD_TIMEOUT_MS	5000
#define	APPLE_ANS_CMD_POLL_DELAY_US	100

/*
 * NVMMU Translation Control Block (TCB), indexed by NVMe command tag.
 * Every command, including commands without a DMA transfer, needs a TCB
 * before its tag is submitted.  Fields are little-endian on arm64.
 *
 * Note: U-Boot's shorter descriptor names the permission bits in the
 * opposite order (WRITE=bit0, READ=bit1); this definition follows the
 * hardware/T8103 behaviour used by the Linux driver (bit0 = from-device,
 * bit1 = to-device) for later queue work.  The attach/boot hardware path
 * does not program TCBs yet; the pure helpers in apple_ans_desc.h prepare
 * them for the queue implementation and userland unit test.
 */
struct apple_ans_tcb {
	uint8_t		opcode;
	uint8_t		dma_flags;
	uint8_t		command_id;
	uint8_t		reserved0;
	uint16_t	length;
	uint8_t		reserved1[18];
	uint64_t	prp1;
	uint64_t	prp2;
	uint8_t		reserved2[16];
	uint8_t		aes_iv[8];
	uint8_t		aes_reserved[64];
};
_Static_assert(sizeof(struct apple_ans_tcb) == APPLE_ANS_TCB_PITCH,
    "apple_ans_tcb must match NVMMU pitch");
_Static_assert(APPLE_ANS_NVME_MAX_QUEUE_DEPTH * sizeof(struct apple_ans_tcb) ==
    APPLE_ANS_TCB_ARRAY_SIZE,
    "per-queue TCB array must have 64 entries at 0x80 pitch (0x2000)");
_Static_assert(APPLE_ANS_NVME_AQ_DEPTH <= APPLE_ANS_NVME_MAX_TAG,
    "admin queue depth must fit the shared tag space");
_Static_assert(APPLE_ANS_COPROC_CPU_CONTROL + sizeof(uint32_t) <=
    APPLE_ANS_COPROC_WINDOW_MIN, "coproc register outside ans window");
_Static_assert(APPLE_ANS_BOOT_STATUS + sizeof(uint32_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "boot status register outside nvme window");
_Static_assert(APPLE_ANS_NVMMU_TCB_STAT + sizeof(uint32_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "NVMMU register outside nvme window");
_Static_assert(APPLE_ANS_LINEAR_IOSQ_DB + sizeof(uint32_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "linear doorbell outside nvme window");
_Static_assert(APPLE_ANS_REG_CAP + sizeof(uint64_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "CAP outside nvme window");
_Static_assert(APPLE_ANS_REG_CC + sizeof(uint32_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "CC outside nvme window");
_Static_assert(APPLE_ANS_REG_CSTS + sizeof(uint32_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "CSTS outside nvme window");
_Static_assert(APPLE_ANS_REG_AQA + sizeof(uint32_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "AQA outside nvme window");
_Static_assert(APPLE_ANS_REG_ASQ + sizeof(uint64_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "ASQ outside nvme window");
_Static_assert(APPLE_ANS_REG_ACQ + sizeof(uint64_t) <=
    APPLE_ANS_NVME_WINDOW_MIN, "ACQ outside nvme window");

#endif /* _APPLE_ANS_H_ */
