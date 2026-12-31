/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple RTKit IPC core for FreeBSD.
 *
 * Ported from the Asahi Linux drivers:
 *   drivers/soc/apple/rtkit.c
 *   drivers/soc/apple/rtkit-crashlog.c
 *   drivers/soc/apple/rtkit-internal.h
 *   include/linux/soc/apple/rtkit.h
 *   Copyright (C) The Asahi Linux Contributors
 *   SPDX-License-Identifier: GPL-2.0-only OR MIT
 *
 * The upstream files are dual-licensed; this port reuses them under the MIT
 * option.  The upstream MIT permission notice follows:
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * RTKit is the IPC protocol used by Apple coprocessors (ANS2/NVMe, DCP,
 * ACIO, SMC, SEP).  The coprocessor exposes endpoints over the 64+32-bit
 * mailbox; the management endpoint (0) negotiates protocol version,
 * endpoint map and power states, while system endpoints carry logs/crash
 * dumps and application endpoints (>= 0x20) are driven by consumers.
 *
 * FreeBSD port differences from the Linux driver:
 *  - Ordered RX workqueue -> single-thread taskqueue (process context).
 *  - completions -> mutex/condvar completions with a 1000 ms timeout.
 *  - dma_alloc_coherent() fallback -> required `shmem_setup` callback;
 *    there is no FreeBSD generic default because device-visible memory
 *    must be allocated/mapped through a consumer (SART/DART/bus_dma).
 *  - `iomem` is represented by a bus_space mapping rather than a pointer.
 *  - `devm_*` manages -> explicit apple_rtkit_free().
 *  - Errors use positive FreeBSD errno values.
 *  - PMGR power domains/resets are not handled here; the consumer must
 *    bring its power domain up before apple_rtkit_init()/wake().
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/condvar.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/queue.h>
#include <sys/taskqueue.h>
#include <sys/time.h>
#include <sys/types.h>

#include <machine/atomic.h>
#include <machine/bus.h>

#include "apple_rtkit.h"
#include "../apple_mailbox/apple_mailbox.h"

MALLOC_DEFINE(M_APPLE_RTKIT, "apple_rtkit", "Apple RTKit allocations");

#define	APPLE_RTKIT_MAX_ENDPOINTS	0x100
#define	APPLE_RTKIT_APP_ENDPOINT_START	0x20
#define	APPLE_RTKIT_COMPLETION_TIMEOUT_MS	1000

#define	APPLE_RTKIT_BIT(n)		(1ULL << (n))
#define	APPLE_RTKIT_GENMASK_ULL(h, l)	\
	(((~0ULL) << (l)) & (~0ULL >> (63 - (h))))
#define	APPLE_RTKIT_FIELD_GET(mask, val)	\
	((((uint64_t)(val)) & (uint64_t)(mask)) >> \
	    __builtin_ctzll((uint64_t)(mask)))
#define	APPLE_RTKIT_FIELD_PREP(mask, val)	\
	((((uint64_t)(val)) << __builtin_ctzll((uint64_t)(mask))) & \
	    (uint64_t)(mask))

#define	RTKIT_ERR(rtk, fmt, ...) \
	device_printf((rtk)->dev, "RTKit: " fmt, ##__VA_ARGS__)
#define	RTKIT_WARN(rtk, fmt, ...) \
	device_printf((rtk)->dev, "RTKit: " fmt, ##__VA_ARGS__)
#define	RTKIT_INFO(rtk, fmt, ...) \
	device_printf((rtk)->dev, "RTKit: " fmt, ##__VA_ARGS__)
#define	RTKIT_DBG(rtk, fmt, ...)	do { } while (0)

enum {
	APPLE_RTKIT_PWR_STATE_OFF = 0x00,
	APPLE_RTKIT_PWR_STATE_SLEEP = 0x01,
	APPLE_RTKIT_PWR_STATE_IDLE = 0x201,
	APPLE_RTKIT_PWR_STATE_QUIESCED = 0x10,
	APPLE_RTKIT_PWR_STATE_ON = 0x20,
	APPLE_RTKIT_PWR_STATE_INIT = 0x220,
};

enum {
	APPLE_RTKIT_EP_MGMT = 0,
	APPLE_RTKIT_EP_CRASHLOG = 1,
	APPLE_RTKIT_EP_SYSLOG = 2,
	APPLE_RTKIT_EP_DEBUG = 3,
	APPLE_RTKIT_EP_IOREPORT = 4,
	APPLE_RTKIT_EP_OSLOG = 8,
};

#define	APPLE_RTKIT_MGMT_TYPE	APPLE_RTKIT_GENMASK_ULL(59, 52)

enum {
	APPLE_RTKIT_MGMT_HELLO = 1,
	APPLE_RTKIT_MGMT_HELLO_REPLY = 2,
	APPLE_RTKIT_MGMT_STARTEP = 5,
	APPLE_RTKIT_MGMT_SET_IOP_PWR_STATE = 6,
	APPLE_RTKIT_MGMT_SET_IOP_PWR_STATE_ACK = 7,
	APPLE_RTKIT_MGMT_EPMAP = 8,
	APPLE_RTKIT_MGMT_EPMAP_REPLY = 8,
	APPLE_RTKIT_MGMT_SET_AP_PWR_STATE = 0xb,
	APPLE_RTKIT_MGMT_SET_AP_PWR_STATE_ACK = 0xb,
};

#define	APPLE_RTKIT_MGMT_HELLO_MINVER	APPLE_RTKIT_GENMASK_ULL(15, 0)
#define	APPLE_RTKIT_MGMT_HELLO_MAXVER	APPLE_RTKIT_GENMASK_ULL(31, 16)
#define	APPLE_RTKIT_MGMT_EPMAP_LAST	APPLE_RTKIT_BIT(51)
#define	APPLE_RTKIT_MGMT_EPMAP_BASE	APPLE_RTKIT_GENMASK_ULL(34, 32)
#define	APPLE_RTKIT_MGMT_EPMAP_BITMAP	APPLE_RTKIT_GENMASK_ULL(31, 0)
#define	APPLE_RTKIT_MGMT_EPMAP_REPLY_MORE	APPLE_RTKIT_BIT(0)
#define	APPLE_RTKIT_MGMT_STARTEP_EP	APPLE_RTKIT_GENMASK_ULL(39, 32)
#define	APPLE_RTKIT_MGMT_STARTEP_FLAG	APPLE_RTKIT_BIT(1)
#define	APPLE_RTKIT_MGMT_PWR_STATE	APPLE_RTKIT_GENMASK_ULL(15, 0)

#define	APPLE_RTKIT_CRASHLOG_CRASH	1
#define	APPLE_RTKIT_BUFFER_REQUEST	1
#define	APPLE_RTKIT_BUFFER_REQUEST_SIZE	APPLE_RTKIT_GENMASK_ULL(51, 44)
#define	APPLE_RTKIT_BUFFER_REQUEST_IOVA	APPLE_RTKIT_GENMASK_ULL(43, 0)
#define	APPLE_RTKIT_SYSLOG_TYPE		APPLE_RTKIT_GENMASK_ULL(59, 52)
#define	APPLE_RTKIT_SYSLOG_LOG		5
#define	APPLE_RTKIT_SYSLOG_INIT		8
#define	APPLE_RTKIT_SYSLOG_N_ENTRIES	APPLE_RTKIT_GENMASK_ULL(7, 0)
#define	APPLE_RTKIT_SYSLOG_MSG_SIZE	APPLE_RTKIT_GENMASK_ULL(31, 24)
#define	APPLE_RTKIT_OSLOG_TYPE		APPLE_RTKIT_GENMASK_ULL(63, 56)
#define	APPLE_RTKIT_OSLOG_BUFFER_REQUEST	1
#define	APPLE_RTKIT_OSLOG_SIZE		APPLE_RTKIT_GENMASK_ULL(55, 36)
#define	APPLE_RTKIT_OSLOG_IOVA		APPLE_RTKIT_GENMASK_ULL(35, 0)

#define	APPLE_RTKIT_MIN_SUPPORTED_VERSION	11
#define	APPLE_RTKIT_MAX_SUPPORTED_VERSION	12

#define	APPLE_RTKIT_CRASHLOG_HEADER	0x434c4845 /* 'CLHE' */
#define	APPLE_RTKIT_CRASHLOG_STR	0x43737472 /* 'Cstr' */
#define	APPLE_RTKIT_CRASHLOG_VERSION	0x43766572 /* 'Cver' */
#define	APPLE_RTKIT_CRASHLOG_MBOX	0x436d6278 /* 'Cmbx' */
#define	APPLE_RTKIT_CRASHLOG_TIME	0x4374696d /* 'Ctim' */
#define	APPLE_RTKIT_CRASHLOG_REGS	0x43726738 /* 'Crg8' */

struct apple_rtkit_completion {
	struct mtx	lock;
	struct cv	cv;
	bool		done;
};

struct apple_rtkit_rx_msg {
	STAILQ_ENTRY(apple_rtkit_rx_msg) link;
	uint8_t			ep;
	uint64_t		msg;
};

struct apple_rtkit {
	device_t			dev;
	void				*cookie;
	const struct apple_rtkit_ops	*ops;
	struct apple_mbox		*mbox;

	struct apple_rtkit_completion	epmap_completion;
	struct apple_rtkit_completion	iop_pwr_ack_completion;
	struct apple_rtkit_completion	ap_pwr_ack_completion;

	int		boot_result;
	int		version;

	unsigned int	iop_power_state;
	unsigned int	ap_power_state;
	bool		crashed;

	uint8_t		endpoints[APPLE_RTKIT_MAX_ENDPOINTS / 8];

	struct apple_rtkit_shmem	ioreport_buffer;
	struct apple_rtkit_shmem	crashlog_buffer;
	struct apple_rtkit_shmem	oslog_buffer;
	struct apple_rtkit_shmem	syslog_buffer;
	char				*syslog_msg_buffer;
	size_t				syslog_n_entries;
	size_t				syslog_msg_size;

	struct taskqueue	*wq;
	struct task		rx_task;
	struct mtx		rx_lock;
	STAILQ_HEAD(, apple_rtkit_rx_msg) rx_queue;
};

struct apple_rtkit_crashlog_header {
	uint32_t	fourcc;
	uint32_t	version;
	uint32_t	size;
	uint32_t	flags;
	uint8_t		_unk[16];
};

struct apple_rtkit_crashlog_mbox_entry {
	uint64_t	msg0;
	uint64_t	msg1;
	uint32_t	timestamp;
	uint8_t		_unk[4];
};

struct apple_rtkit_crashlog_regs {
	uint32_t	unk_0;
	uint32_t	unk_4;
	uint64_t	regs[31];
	uint64_t	sp;
	uint64_t	pc;
	uint64_t	psr;
	uint64_t	cpacr;
	uint64_t	fpsr;
	uint64_t	fpcr;
	uint64_t	unk[64];
	uint64_t	far;
	uint64_t	unk_X;
	uint64_t	esr;
	uint64_t	unk_Z;
} __packed;

static bool
rtkit_test_bit(const uint8_t *bitmap, unsigned int bit)
{
	return ((bitmap[bit / 8] >> (bit % 8)) & 1U) != 0;
}

static void
rtkit_set_bit(uint8_t *bitmap, unsigned int bit)
{
	bitmap[bit / 8] |= (uint8_t)(1U << (bit % 8));
}

static void
rtkit_completion_init(struct apple_rtkit_completion *c, const char *name)
{
	mtx_init(&c->lock, name, NULL, MTX_DEF);
	cv_init(&c->cv, name);
	c->done = false;
}

static void
rtkit_completion_destroy(struct apple_rtkit_completion *c)
{
	cv_destroy(&c->cv);
	mtx_destroy(&c->lock);
}

static void
rtkit_completion_reset(struct apple_rtkit_completion *c)
{
	mtx_lock(&c->lock);
	c->done = false;
	mtx_unlock(&c->lock);
}

static void
rtkit_completion_complete_all(struct apple_rtkit_completion *c)
{
	mtx_lock(&c->lock);
	c->done = true;
	cv_broadcast(&c->cv);
	mtx_unlock(&c->lock);
}

static int
rtkit_completion_wait(struct apple_rtkit_completion *c, int timeout_ms)
{
	sbintime_t deadline;
	int error;

	error = 0;
	deadline = getsbinuptime() + SBT_1MS * timeout_ms;
	mtx_lock(&c->lock);
	while (!c->done) {
		error = cv_timedwait_sbt(&c->cv, &c->lock, deadline, 0,
		    C_HARDCLOCK);
		if (error == EWOULDBLOCK) {
			error = ETIMEDOUT;
			break;
		}
		if (error != 0)
			break;
	}
	mtx_unlock(&c->lock);
	return (error);
}

/* ---- crashlog dump (from rtkit-crashlog.c) ---------------------------- */

static void
apple_rtkit_crashlog_dump_str(struct apple_rtkit *rtk, uint8_t *bfr,
    size_t size)
{
	uint32_t idx;
	uint8_t *ptr, *end, *newline;

	if (size < 4)
		return;
	memcpy(&idx, bfr, 4);
	ptr = bfr + 4;
	end = bfr + size;
	while (ptr < end) {
		newline = memchr(ptr, '\n', end - ptr);
		if (newline != NULL) {
			RTKIT_WARN(rtk, "Message (id=%x): %.*s\n", idx,
			    (int)(newline - ptr), ptr);
			ptr = newline + 1;
		} else {
			RTKIT_WARN(rtk, "Message (id=%x): %.*s\n", idx,
			    (int)(end - ptr), ptr);
			break;
		}
	}
}

static void
apple_rtkit_crashlog_dump_version(struct apple_rtkit *rtk, uint8_t *bfr,
    size_t size)
{
	if (size <= 16)
		return;
	RTKIT_WARN(rtk, "Version: %.*s", (int)(size - 16), bfr + 16);
}

static void
apple_rtkit_crashlog_dump_time(struct apple_rtkit *rtk, uint8_t *bfr,
    size_t size)
{
	uint64_t crash_time;

	if (size < sizeof(crash_time))
		return;
	memcpy(&crash_time, bfr, sizeof(crash_time));
	RTKIT_WARN(rtk, "Crash time: %llu", (unsigned long long)crash_time);
}

static void
apple_rtkit_crashlog_dump_mailbox(struct apple_rtkit *rtk, uint8_t *bfr,
    size_t size)
{
	uint32_t type, index, i;
	size_t n_messages;
	struct apple_rtkit_crashlog_mbox_entry entry;

	if (size < 28)
		return;
	memcpy(&type, bfr + 16, 4);
	memcpy(&index, bfr + 24, 4);
	n_messages = (size - 28) / sizeof(entry);

	RTKIT_WARN(rtk, "Mailbox history (type = %u, index = %u)",
	    type, index);
	for (i = 0; i < n_messages; ++i) {
		memcpy(&entry, bfr + 28 + i * sizeof(entry), sizeof(entry));
		RTKIT_WARN(rtk, " #%03u@%08x: %016llx %016llx", i,
		    entry.timestamp, (unsigned long long)entry.msg0,
		    (unsigned long long)entry.msg1);
	}
}

static void
apple_rtkit_crashlog_dump_regs(struct apple_rtkit *rtk, uint8_t *bfr,
    size_t size)
{
	struct apple_rtkit_crashlog_regs *regs;
	const char *el;
	int i;

	if (size < sizeof(*regs)) {
		RTKIT_WARN(rtk, "Regs section too small: 0x%zx", size);
		return;
	}

	regs = (struct apple_rtkit_crashlog_regs *)bfr;
	switch (regs->psr & 0xf) {
	case 0x0:
		el = "EL0t";
		break;
	case 0x4:
		el = "EL1t";
		break;
	case 0x5:
		el = "EL1h";
		break;
	case 0x8:
		el = "EL2t";
		break;
	case 0x9:
		el = "EL2h";
		break;
	default:
		el = "unknown";
		break;
	}

	RTKIT_WARN(rtk, "Exception dump:");
	RTKIT_WARN(rtk, " == Exception taken from %s ==", el);
	RTKIT_WARN(rtk, " PSR = 0x%llx", (unsigned long long)regs->psr);
	RTKIT_WARN(rtk, " PC  = 0x%llx", (unsigned long long)regs->pc);
	RTKIT_WARN(rtk, " ESR = 0x%llx", (unsigned long long)regs->esr);
	RTKIT_WARN(rtk, " FAR = 0x%llx", (unsigned long long)regs->far);
	RTKIT_WARN(rtk, " SP  = 0x%llx", (unsigned long long)regs->sp);

	for (i = 0; i < 31; i += 4) {
		if (i < 28)
			RTKIT_WARN(rtk,
			    " x%02d-x%02d = %016llx %016llx %016llx %016llx",
			    i, i + 3,
			    (unsigned long long)regs->regs[i],
			    (unsigned long long)regs->regs[i + 1],
			    (unsigned long long)regs->regs[i + 2],
			    (unsigned long long)regs->regs[i + 3]);
		else
			RTKIT_WARN(rtk,
			    " x%02d-x%02d = %016llx %016llx %016llx",
			    i, i + 3,
			    (unsigned long long)regs->regs[i],
			    (unsigned long long)regs->regs[i + 1],
			    (unsigned long long)regs->regs[i + 2]);
	}
}

static void
apple_rtkit_crashlog_dump(struct apple_rtkit *rtk, uint8_t *bfr, size_t size)
{
	size_t offset;
	uint32_t section_fourcc, section_size;
	struct apple_rtkit_crashlog_header header;

	if (size < sizeof(header))
		return;
	memcpy(&header, bfr, sizeof(header));
	if (header.fourcc != APPLE_RTKIT_CRASHLOG_HEADER) {
		RTKIT_WARN(rtk, "Expected crashlog header but got %x",
		    header.fourcc);
		return;
	}
	if (header.size > size) {
		RTKIT_WARN(rtk, "Crashlog size (%x) is too large",
		    header.size);
		return;
	}
	size = header.size;
	offset = sizeof(header);

	while (offset + 16 <= size) {
		memcpy(&section_fourcc, bfr + offset, 4);
		memcpy(&section_size, bfr + offset + 12, 4);
		if (offset + 16 + section_size > size) {
			RTKIT_WARN(rtk,
			    "Crashlog section %x size %x exceeds buffer",
			    section_fourcc, section_size);
			return;
		}
		switch (section_fourcc) {
		case APPLE_RTKIT_CRASHLOG_HEADER:
			RTKIT_DBG(rtk, "End of crashlog reached");
			return;
		case APPLE_RTKIT_CRASHLOG_STR:
			apple_rtkit_crashlog_dump_str(rtk, bfr + offset + 16,
			    section_size);
			break;
		case APPLE_RTKIT_CRASHLOG_VERSION:
			apple_rtkit_crashlog_dump_version(rtk,
			    bfr + offset + 16, section_size);
			break;
		case APPLE_RTKIT_CRASHLOG_MBOX:
			apple_rtkit_crashlog_dump_mailbox(rtk,
			    bfr + offset + 16, section_size);
			break;
		case APPLE_RTKIT_CRASHLOG_TIME:
			apple_rtkit_crashlog_dump_time(rtk,
			    bfr + offset + 16, section_size);
			break;
		case APPLE_RTKIT_CRASHLOG_REGS:
			apple_rtkit_crashlog_dump_regs(rtk,
			    bfr + offset + 16, section_size);
			break;
		default:
			RTKIT_WARN(rtk, "Unknown crashlog section: %x",
			    section_fourcc);
			break;
		}
		offset += section_size;
	}

	if (offset < size)
		RTKIT_WARN(rtk,
		    "End of crashlog reached but no footer present");
}

/* ---- shared memory helpers -------------------------------------------- */

static void
apple_rtkit_memcpy(struct apple_rtkit *rtk, void *dst,
    struct apple_rtkit_shmem *bfr, size_t offset, size_t len)
{
	(void)rtk;
	if (offset > bfr->size || len > bfr->size - offset)
		return;
	if (bfr->iomem_valid) {
		bus_space_read_region_1(bfr->iomem_tag, bfr->iomem_handle,
		    offset, dst, len);
	} else if (bfr->buffer != NULL) {
		memcpy(dst, (uint8_t *)bfr->buffer + offset, len);
	}
}

static int
apple_rtkit_common_rx_get_buffer(struct apple_rtkit *rtk,
    struct apple_rtkit_shmem *buffer, uint8_t ep, uint64_t msg)
{
	uint64_t reply;
	int err;

	if (ep == APPLE_RTKIT_EP_OSLOG) {
		buffer->size = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_OSLOG_SIZE,
		    msg);
		buffer->iova = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_OSLOG_IOVA,
		    msg) << 12;
	} else {
		buffer->size = APPLE_RTKIT_FIELD_GET(
		    APPLE_RTKIT_BUFFER_REQUEST_SIZE, msg) << 12;
		buffer->iova = APPLE_RTKIT_FIELD_GET(
		    APPLE_RTKIT_BUFFER_REQUEST_IOVA, msg);
	}

	buffer->buffer = NULL;
	buffer->iomem_tag = NULL;
	buffer->iomem_handle = 0;
	buffer->iomem_valid = false;
	buffer->is_mapped = false;
	buffer->private = NULL;

	RTKIT_DBG(rtk, "buffer request for 0x%zx bytes at 0x%llx\n",
	    buffer->size, (unsigned long long)buffer->iova);

	if (rtk->ops->shmem_setup == NULL) {
		err = ENOTSUP;
		goto error;
	}
	err = rtk->ops->shmem_setup(rtk->cookie, buffer);
	if (err != 0)
		goto error;

	if (!buffer->is_mapped) {
		if (ep == APPLE_RTKIT_EP_OSLOG) {
			reply = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_OSLOG_TYPE,
			    APPLE_RTKIT_OSLOG_BUFFER_REQUEST);
			reply |= APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_OSLOG_SIZE,
			    buffer->size);
			reply |= APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_OSLOG_IOVA,
			    buffer->iova >> 12);
		} else {
			reply = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_SYSLOG_TYPE,
			    APPLE_RTKIT_BUFFER_REQUEST);
			reply |= APPLE_RTKIT_FIELD_PREP(
			    APPLE_RTKIT_BUFFER_REQUEST_SIZE,
			    buffer->size >> 12);
			reply |= APPLE_RTKIT_FIELD_PREP(
			    APPLE_RTKIT_BUFFER_REQUEST_IOVA, buffer->iova);
		}
		(void)apple_rtkit_send_message(rtk, ep, reply, false);
	}

	return (0);

error:
	RTKIT_ERR(rtk, "failed buffer request for 0x%zx bytes (%d)\n",
	    buffer->size, err);
	buffer->buffer = NULL;
	buffer->iomem_tag = NULL;
	buffer->iomem_handle = 0;
	buffer->iomem_valid = false;
	buffer->iova = 0;
	buffer->size = 0;
	buffer->is_mapped = false;
	buffer->private = NULL;
	return (err);
}

static void
apple_rtkit_free_buffer(struct apple_rtkit *rtk,
    struct apple_rtkit_shmem *bfr)
{
	if (bfr->size == 0)
		return;

	if (rtk->ops->shmem_destroy != NULL)
		rtk->ops->shmem_destroy(rtk->cookie, bfr);
	else if (bfr->buffer != NULL && !bfr->is_mapped)
		free(bfr->buffer, M_APPLE_RTKIT);

	bfr->buffer = NULL;
	bfr->iomem_tag = NULL;
	bfr->iomem_handle = 0;
	bfr->iomem_valid = false;
	bfr->iova = 0;
	bfr->size = 0;
	bfr->is_mapped = false;
	bfr->private = NULL;
}

/* ---- endpoint handlers ------------------------------------------------ */

static int
apple_rtkit_management_send(struct apple_rtkit *rtk, uint8_t type,
    uint64_t msg)
{
	int ret;

	msg &= ~APPLE_RTKIT_MGMT_TYPE;
	msg |= APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_TYPE, type);
	ret = apple_rtkit_send_message(rtk, APPLE_RTKIT_EP_MGMT, msg, false);
	if (ret != 0)
		RTKIT_ERR(rtk, "Failed to send management message: %d\n",
		    ret);
	return (ret);
}

static void
apple_rtkit_management_rx_hello(struct apple_rtkit *rtk, uint64_t msg)
{
	uint64_t reply;
	int min_ver, max_ver, want_ver;

	min_ver = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_HELLO_MINVER, msg);
	max_ver = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_HELLO_MAXVER, msg);
	want_ver = min(APPLE_RTKIT_MAX_SUPPORTED_VERSION, max_ver);

	RTKIT_DBG(rtk, "Min ver %d, max ver %d\n", min_ver, max_ver);

	if (min_ver > APPLE_RTKIT_MAX_SUPPORTED_VERSION) {
		RTKIT_ERR(rtk, "Firmware min version %d is too new\n",
		    min_ver);
		goto abort_boot;
	}
	if (max_ver < APPLE_RTKIT_MIN_SUPPORTED_VERSION) {
		RTKIT_ERR(rtk, "Firmware max version %d is too old\n",
		    max_ver);
		goto abort_boot;
	}

	RTKIT_INFO(rtk, "Initializing (protocol version %d)\n", want_ver);
	rtk->version = want_ver;

	reply = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_HELLO_MINVER,
	    want_ver);
	reply |= APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_HELLO_MAXVER,
	    want_ver);
	(void)apple_rtkit_management_send(rtk,
	    APPLE_RTKIT_MGMT_HELLO_REPLY, reply);
	return;

abort_boot:
	rtk->boot_result = EINVAL;
	rtkit_completion_complete_all(&rtk->epmap_completion);
}

static void
apple_rtkit_management_rx_epmap(struct apple_rtkit *rtk, uint64_t msg)
{
	uint64_t reply;
	uint32_t bitmap, base;
	int i, ep;

	bitmap = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_EPMAP_BITMAP, msg);
	base = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_EPMAP_BASE, msg);

	RTKIT_DBG(rtk, "received endpoint bitmap 0x%x with base 0x%x\n",
	    bitmap, base);

	for (i = 0; i < 32; i++) {
		if ((bitmap & (1U << i)) == 0)
			continue;
		ep = 32 * base + i;
		if (ep < APPLE_RTKIT_MAX_ENDPOINTS) {
			RTKIT_DBG(rtk, "Discovered endpoint 0x%02x\n", ep);
			rtkit_set_bit(rtk->endpoints, ep);
		}
	}

	reply = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_EPMAP_BASE, base);
	if ((msg & APPLE_RTKIT_MGMT_EPMAP_LAST) != 0)
		reply |= APPLE_RTKIT_MGMT_EPMAP_LAST;
	else
		reply |= APPLE_RTKIT_MGMT_EPMAP_REPLY_MORE;

	(void)apple_rtkit_management_send(rtk,
	    APPLE_RTKIT_MGMT_EPMAP_REPLY, reply);

	if ((msg & APPLE_RTKIT_MGMT_EPMAP_LAST) == 0)
		return;

	for (ep = 0; ep < APPLE_RTKIT_APP_ENDPOINT_START; ep++) {
		if (!rtkit_test_bit(rtk->endpoints, ep))
			continue;
		switch (ep) {
		case APPLE_RTKIT_EP_MGMT:
			break;
		case APPLE_RTKIT_EP_SYSLOG:
		case APPLE_RTKIT_EP_CRASHLOG:
		case APPLE_RTKIT_EP_DEBUG:
		case APPLE_RTKIT_EP_IOREPORT:
		case APPLE_RTKIT_EP_OSLOG:
			RTKIT_DBG(rtk, "Starting system endpoint 0x%02x\n",
			    ep);
			(void)apple_rtkit_start_ep(rtk, ep);
			break;
		default:
			RTKIT_WARN(rtk, "Unknown system endpoint: 0x%02x\n",
			    ep);
			break;
		}
	}

	rtk->boot_result = 0;
	rtkit_completion_complete_all(&rtk->epmap_completion);
}

static void
apple_rtkit_management_rx_iop_pwr_ack(struct apple_rtkit *rtk, uint64_t msg)
{
	unsigned int new_state;

	new_state = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_PWR_STATE, msg);
	RTKIT_DBG(rtk, "IOP power state transition: 0x%x -> 0x%x\n",
	    rtk->iop_power_state, new_state);
	rtk->iop_power_state = new_state;
	rtkit_completion_complete_all(&rtk->iop_pwr_ack_completion);
}

static void
apple_rtkit_management_rx_ap_pwr_ack(struct apple_rtkit *rtk, uint64_t msg)
{
	unsigned int new_state;

	new_state = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_PWR_STATE, msg);
	RTKIT_DBG(rtk, "AP power state transition: 0x%x -> 0x%x\n",
	    rtk->ap_power_state, new_state);
	rtk->ap_power_state = new_state;
	rtkit_completion_complete_all(&rtk->ap_pwr_ack_completion);
}

static void
apple_rtkit_management_rx(struct apple_rtkit *rtk, uint64_t msg)
{
	uint8_t type;

	type = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_MGMT_TYPE, msg);
	switch (type) {
	case APPLE_RTKIT_MGMT_HELLO:
		apple_rtkit_management_rx_hello(rtk, msg);
		break;
	case APPLE_RTKIT_MGMT_EPMAP:
		apple_rtkit_management_rx_epmap(rtk, msg);
		break;
	case APPLE_RTKIT_MGMT_SET_IOP_PWR_STATE_ACK:
		apple_rtkit_management_rx_iop_pwr_ack(rtk, msg);
		break;
	case APPLE_RTKIT_MGMT_SET_AP_PWR_STATE_ACK:
		apple_rtkit_management_rx_ap_pwr_ack(rtk, msg);
		break;
	default:
		RTKIT_WARN(rtk,
		    "unknown management message: 0x%llx (type: 0x%02x)\n",
		    (unsigned long long)msg, type);
		break;
	}
}

static void
apple_rtkit_crashlog_rx(struct apple_rtkit *rtk, uint64_t msg)
{
	uint8_t type;
	uint8_t *bfr;
	size_t size;

	type = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_SYSLOG_TYPE, msg);
	if (type != APPLE_RTKIT_CRASHLOG_CRASH) {
		RTKIT_WARN(rtk, "Unknown crashlog message: %llx\n",
		    (unsigned long long)msg);
		return;
	}

	if (rtk->crashlog_buffer.size == 0) {
		(void)apple_rtkit_common_rx_get_buffer(rtk,
		    &rtk->crashlog_buffer, APPLE_RTKIT_EP_CRASHLOG, msg);
		return;
	}

	RTKIT_ERR(rtk, "coprocessor has crashed\n");

	size = rtk->crashlog_buffer.size;
	bfr = malloc(size, M_APPLE_RTKIT, M_WAITOK | M_ZERO);
	if (bfr != NULL) {
		apple_rtkit_memcpy(rtk, bfr, &rtk->crashlog_buffer, 0, size);
		apple_rtkit_crashlog_dump(rtk, bfr, size);
	} else {
		RTKIT_ERR(rtk, "Couldn't allocate crashlog shadow buffer\n");
	}

	rtk->crashed = true;
	if (rtk->ops->crashed != NULL)
		rtk->ops->crashed(rtk->cookie, bfr, bfr != NULL ? size : 0);
	free(bfr, M_APPLE_RTKIT);
}

static void
apple_rtkit_ioreport_rx(struct apple_rtkit *rtk, uint64_t msg)
{
	uint8_t type;

	type = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_SYSLOG_TYPE, msg);
	switch (type) {
	case APPLE_RTKIT_BUFFER_REQUEST:
		(void)apple_rtkit_common_rx_get_buffer(rtk,
		    &rtk->ioreport_buffer, APPLE_RTKIT_EP_IOREPORT, msg);
		break;
	case 0x8:
	case 0xc:
		/* Unknown, must be ACKed or the co-processor will hang. */
		(void)apple_rtkit_send_message(rtk, APPLE_RTKIT_EP_IOREPORT,
		    msg, false);
		break;
	default:
		RTKIT_WARN(rtk, "Unknown ioreport message: %llx\n",
		    (unsigned long long)msg);
		break;
	}
}

static void
apple_rtkit_syslog_rx_init(struct apple_rtkit *rtk, uint64_t msg)
{
	size_t msg_size;

	rtk->syslog_n_entries = APPLE_RTKIT_FIELD_GET(
	    APPLE_RTKIT_SYSLOG_N_ENTRIES, msg);
	msg_size = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_SYSLOG_MSG_SIZE, msg);

	free(rtk->syslog_msg_buffer, M_APPLE_RTKIT);
	rtk->syslog_msg_buffer = NULL;
	rtk->syslog_msg_size = 0;
	if (msg_size == 0 || msg_size > 4096) {
		RTKIT_WARN(rtk, "syslog msg size %zu out of range\n",
		    msg_size);
		return;
	}
	rtk->syslog_msg_size = msg_size;
	rtk->syslog_msg_buffer = malloc(msg_size, M_APPLE_RTKIT,
	    M_WAITOK | M_ZERO);

	RTKIT_DBG(rtk, "syslog initialized: entries: %zu, msg_size: %zu\n",
	    rtk->syslog_n_entries, rtk->syslog_msg_size);
}

static bool
should_crop_syslog_char(char c)
{
	return (c == '\n' || c == '\r' || c == ' ' || c == '\0');
}

static void
apple_rtkit_syslog_rx_log(struct apple_rtkit *rtk, uint64_t msg)
{
	uint8_t idx;
	char log_context[24];
	size_t entry_size, offset;
	int msglen;

	idx = msg & 0xff;
	entry_size = 0x20 + rtk->syslog_msg_size;

	if (rtk->syslog_msg_buffer == NULL) {
		RTKIT_WARN(rtk,
		    "received syslog message but no syslog_msg_buffer\n");
		goto done;
	}
	if (rtk->syslog_buffer.size == 0) {
		RTKIT_WARN(rtk,
		    "received syslog message but syslog_buffer.size is zero\n");
		goto done;
	}
	if (!rtk->syslog_buffer.iomem_valid &&
	    rtk->syslog_buffer.buffer == NULL) {
		RTKIT_WARN(rtk,
		    "received syslog message but no syslog buffer\n");
		goto done;
	}
	if (idx >= rtk->syslog_n_entries) {
		RTKIT_WARN(rtk, "syslog index %d out of range\n", idx);
		goto done;
	}
	offset = (size_t)idx * entry_size + 8;
	if (offset > rtk->syslog_buffer.size ||
	    sizeof(log_context) > rtk->syslog_buffer.size - offset ||
	    rtk->syslog_msg_size >
	    rtk->syslog_buffer.size - offset - sizeof(log_context)) {
		RTKIT_WARN(rtk, "syslog entry %u exceeds buffer\n", idx);
		goto done;
	}

	apple_rtkit_memcpy(rtk, log_context, &rtk->syslog_buffer,
	    offset, sizeof(log_context));
	apple_rtkit_memcpy(rtk, rtk->syslog_msg_buffer, &rtk->syslog_buffer,
	    offset + sizeof(log_context), rtk->syslog_msg_size);

	log_context[sizeof(log_context) - 1] = 0;

	msglen = strnlen(rtk->syslog_msg_buffer, rtk->syslog_msg_size);
	while (msglen > 0 &&
	    should_crop_syslog_char(rtk->syslog_msg_buffer[msglen - 1]))
		msglen--;
	rtk->syslog_msg_buffer[msglen] = 0;

	RTKIT_INFO(rtk, "syslog message: %s: %s\n", log_context,
	    rtk->syslog_msg_buffer);

done:
	(void)apple_rtkit_send_message(rtk, APPLE_RTKIT_EP_SYSLOG, msg, false);
}

static void
apple_rtkit_syslog_rx(struct apple_rtkit *rtk, uint64_t msg)
{
	uint8_t type;

	type = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_SYSLOG_TYPE, msg);
	switch (type) {
	case APPLE_RTKIT_BUFFER_REQUEST:
		(void)apple_rtkit_common_rx_get_buffer(rtk,
		    &rtk->syslog_buffer, APPLE_RTKIT_EP_SYSLOG, msg);
		break;
	case APPLE_RTKIT_SYSLOG_INIT:
		apple_rtkit_syslog_rx_init(rtk, msg);
		break;
	case APPLE_RTKIT_SYSLOG_LOG:
		apple_rtkit_syslog_rx_log(rtk, msg);
		break;
	default:
		RTKIT_WARN(rtk, "Unknown syslog message: %llx\n",
		    (unsigned long long)msg);
		break;
	}
}

static void
apple_rtkit_oslog_rx(struct apple_rtkit *rtk, uint64_t msg)
{
	uint8_t type;

	type = APPLE_RTKIT_FIELD_GET(APPLE_RTKIT_OSLOG_TYPE, msg);
	switch (type) {
	case APPLE_RTKIT_OSLOG_BUFFER_REQUEST:
		(void)apple_rtkit_common_rx_get_buffer(rtk,
		    &rtk->oslog_buffer, APPLE_RTKIT_EP_OSLOG, msg);
		break;
	default:
		RTKIT_WARN(rtk, "Unknown oslog message: %llx\n",
		    (unsigned long long)msg);
		break;
	}
}

static void
apple_rtkit_rx_work(void *context, int pending)
{
	struct apple_rtkit *rtk = context;
	struct apple_rtkit_rx_msg *work;
	STAILQ_HEAD(, apple_rtkit_rx_msg) local;
	uint8_t ep;
	uint64_t msg;

	(void)pending;
	STAILQ_INIT(&local);
	mtx_lock(&rtk->rx_lock);
	STAILQ_CONCAT(&local, &rtk->rx_queue);
	STAILQ_INIT(&rtk->rx_queue);
	mtx_unlock(&rtk->rx_lock);

	while ((work = STAILQ_FIRST(&local)) != NULL) {
		STAILQ_REMOVE_HEAD(&local, link);
		ep = work->ep;
		msg = work->msg;
		free(work, M_APPLE_RTKIT);

		switch (ep) {
		case APPLE_RTKIT_EP_MGMT:
			apple_rtkit_management_rx(rtk, msg);
			break;
		case APPLE_RTKIT_EP_CRASHLOG:
			apple_rtkit_crashlog_rx(rtk, msg);
			break;
		case APPLE_RTKIT_EP_SYSLOG:
			apple_rtkit_syslog_rx(rtk, msg);
			break;
		case APPLE_RTKIT_EP_IOREPORT:
			apple_rtkit_ioreport_rx(rtk, msg);
			break;
		case APPLE_RTKIT_EP_OSLOG:
			apple_rtkit_oslog_rx(rtk, msg);
			break;
		case APPLE_RTKIT_APP_ENDPOINT_START ... 0xff:
			if (rtk->ops->recv_message != NULL)
				rtk->ops->recv_message(rtk->cookie, ep, msg);
			else
				RTKIT_WARN(rtk,
				    "Received unexpected message to EP%02d: %llx\n",
				    ep, (unsigned long long)msg);
			break;
		default:
			RTKIT_WARN(rtk, "message to unknown endpoint %02x: %llx\n",
			    ep, (unsigned long long)msg);
			break;
		}
	}
}

static void
apple_rtkit_rx_flush(struct apple_rtkit *rtk)
{
	struct apple_rtkit_rx_msg *work;

	for (;;) {
		mtx_lock(&rtk->rx_lock);
		work = STAILQ_FIRST(&rtk->rx_queue);
		if (work != NULL)
			STAILQ_REMOVE_HEAD(&rtk->rx_queue, link);
		mtx_unlock(&rtk->rx_lock);
		if (work == NULL)
			break;
		free(work, M_APPLE_RTKIT);
	}
}

static void
apple_rtkit_rx(struct apple_mbox *mbox, struct apple_mbox_msg msg,
    void *cookie)
{
	struct apple_rtkit *rtk = cookie;
	struct apple_rtkit_rx_msg *work;
	uint8_t ep;

	(void)mbox;
	ep = (uint8_t)msg.msg1;

	/*
	 * Ensure all reads from buffers sent with the message happen after
	 * the message was read from the MMIO FIFO.
	 */
	atomic_thread_fence_acq();

	if (!rtkit_test_bit(rtk->endpoints, ep))
		RTKIT_WARN(rtk,
		    "Message to undiscovered endpoint 0x%02x\n", ep);

	if (ep >= APPLE_RTKIT_APP_ENDPOINT_START &&
	    rtk->ops->recv_message_early != NULL &&
	    rtk->ops->recv_message_early(rtk->cookie, ep, msg.msg0))
		return;

	work = malloc(sizeof(*work), M_APPLE_RTKIT, M_NOWAIT);
	if (work == NULL)
		return;
	work->ep = ep;
	work->msg = msg.msg0;
	mtx_lock(&rtk->rx_lock);
	STAILQ_INSERT_TAIL(&rtk->rx_queue, work, link);
	mtx_unlock(&rtk->rx_lock);
	/*
	 * The queue is drained by the embedded task.  The taskqueue keeps its
	 * own reference to rx_task, so queued messages are always freed by
	 * apple_rtkit_rx_work() or apple_rtkit_rx_flush(), never from within
	 * the task callback itself (taskqueue_run() touches the task after
	 * ta_func returns).
	 */
	(void)taskqueue_enqueue(rtk->wq, &rtk->rx_task);
}

/* ---- public API ------------------------------------------------------- */

bool
apple_rtkit_is_running(struct apple_rtkit *rtk)
{
	if (rtk == NULL || rtk->crashed)
		return (false);
	if ((rtk->iop_power_state & 0xff) != APPLE_RTKIT_PWR_STATE_ON)
		return (false);
	if ((rtk->ap_power_state & 0xff) != APPLE_RTKIT_PWR_STATE_ON)
		return (false);
	return (true);
}

bool
apple_rtkit_is_crashed(struct apple_rtkit *rtk)
{
	return (rtk != NULL && rtk->crashed);
}

int
apple_rtkit_send_message(struct apple_rtkit *rtk, uint8_t ep,
    uint64_t message, bool atomic)
{
	struct apple_mbox_msg msg;

	if (rtk == NULL)
		return (EINVAL);
	msg.msg0 = message;
	msg.msg1 = ep;

	if (rtk->crashed) {
		RTKIT_WARN(rtk, "Device is crashed, cannot send message\n");
		return (EINVAL);
	}
	if (ep >= APPLE_RTKIT_APP_ENDPOINT_START &&
	    !apple_rtkit_is_running(rtk)) {
		RTKIT_WARN(rtk,
		    "Endpoint 0x%02x is not running, cannot send message\n",
		    ep);
		return (EINVAL);
	}

	/* Ensure buffer writes are visible before the mailbox MMIO write. */
	atomic_thread_fence_seq_cst();
	return (apple_mbox_send(rtk->mbox, msg, atomic));
}

int
apple_rtkit_poll(struct apple_rtkit *rtk)
{
	if (rtk == NULL || rtk->mbox == NULL)
		return (EINVAL);
	return (apple_mbox_poll(rtk->mbox));
}

bool
apple_rtkit_has_endpoint(struct apple_rtkit *rtk, uint8_t ep)
{
	if (rtk == NULL)
		return (false);
	return (rtkit_test_bit(rtk->endpoints, ep));
}

int
apple_rtkit_start_ep(struct apple_rtkit *rtk, uint8_t endpoint)
{
	uint64_t msg;

	if (rtk == NULL || !rtkit_test_bit(rtk->endpoints, endpoint))
		return (EINVAL);
	if (endpoint >= APPLE_RTKIT_APP_ENDPOINT_START &&
	    !apple_rtkit_is_running(rtk))
		return (EINVAL);

	msg = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_STARTEP_EP,
	    endpoint);
	msg |= APPLE_RTKIT_MGMT_STARTEP_FLAG;
	return (apple_rtkit_management_send(rtk, APPLE_RTKIT_MGMT_STARTEP,
	    msg));
}

struct apple_rtkit *
apple_rtkit_init(device_t dev, void *cookie, const char *mbox_name,
    int mbox_idx, const struct apple_rtkit_ops *ops)
{
	struct apple_rtkit *rtk;

	if (dev == NULL || ops == NULL)
		return (NULL);

	rtk = malloc(sizeof(*rtk), M_APPLE_RTKIT, M_WAITOK | M_ZERO);
	rtk->dev = dev;
	rtk->cookie = cookie;
	rtk->ops = ops;
	rtk->boot_result = 0;
	rtk->iop_power_state = APPLE_RTKIT_PWR_STATE_OFF;
	rtk->ap_power_state = APPLE_RTKIT_PWR_STATE_OFF;
	rtk->crashed = false;

	rtkit_completion_init(&rtk->epmap_completion, "rtkit_epmap");
	rtkit_completion_init(&rtk->iop_pwr_ack_completion, "rtkit_iop");
	rtkit_completion_init(&rtk->ap_pwr_ack_completion, "rtkit_ap");

	rtkit_set_bit(rtk->endpoints, APPLE_RTKIT_EP_MGMT);

	mtx_init(&rtk->rx_lock, "rtkit_rx", NULL, MTX_DEF);
	STAILQ_INIT(&rtk->rx_queue);
	TASK_INIT(&rtk->rx_task, 0, apple_rtkit_rx_work, rtk);

	if (mbox_name != NULL)
		rtk->mbox = apple_mbox_get_byname(dev, mbox_name);
	else
		rtk->mbox = apple_mbox_get(dev, mbox_idx);
	if (rtk->mbox == NULL) {
		device_printf(dev, "RTKit: mailbox %s not found\n",
		    mbox_name != NULL ? mbox_name : "index");
		goto fail;
	}

	rtk->wq = taskqueue_create("rtkit", M_WAITOK,
	    taskqueue_thread_enqueue, &rtk->wq);
	if (rtk->wq == NULL) {
		goto fail;
	}
	if (taskqueue_start_threads(&rtk->wq, 1, PWAIT, "rtkit %s",
	    device_get_nameunit(dev)) != 0) {
		taskqueue_free(rtk->wq);
		rtk->wq = NULL;
		goto fail;
	}

	apple_mbox_set_rx(rtk->mbox, apple_rtkit_rx, rtk);
	if (apple_mbox_start(rtk->mbox) != 0) {
		apple_mbox_set_rx(rtk->mbox, NULL, NULL);
		taskqueue_free(rtk->wq);
		rtk->wq = NULL;
		goto fail;
	}
	return (rtk);

fail:
	rtkit_completion_destroy(&rtk->ap_pwr_ack_completion);
	rtkit_completion_destroy(&rtk->iop_pwr_ack_completion);
	rtkit_completion_destroy(&rtk->epmap_completion);
	mtx_destroy(&rtk->rx_lock);
	free(rtk, M_APPLE_RTKIT);
	return (NULL);
}

int
apple_rtkit_reinit(struct apple_rtkit *rtk)
{
	if (rtk == NULL || rtk->mbox == NULL)
		return (EINVAL);

	apple_mbox_stop(rtk->mbox);
	taskqueue_drain_all(rtk->wq);
	apple_rtkit_rx_flush(rtk);

	apple_rtkit_free_buffer(rtk, &rtk->ioreport_buffer);
	apple_rtkit_free_buffer(rtk, &rtk->crashlog_buffer);
	apple_rtkit_free_buffer(rtk, &rtk->oslog_buffer);
	apple_rtkit_free_buffer(rtk, &rtk->syslog_buffer);

	free(rtk->syslog_msg_buffer, M_APPLE_RTKIT);
	rtk->syslog_msg_buffer = NULL;
	rtk->syslog_n_entries = 0;
	rtk->syslog_msg_size = 0;

	memset(rtk->endpoints, 0, sizeof(rtk->endpoints));
	rtkit_set_bit(rtk->endpoints, APPLE_RTKIT_EP_MGMT);

	rtkit_completion_reset(&rtk->epmap_completion);
	rtkit_completion_reset(&rtk->iop_pwr_ack_completion);
	rtkit_completion_reset(&rtk->ap_pwr_ack_completion);

	rtk->crashed = false;
	rtk->boot_result = 0;
	rtk->iop_power_state = APPLE_RTKIT_PWR_STATE_OFF;
	rtk->ap_power_state = APPLE_RTKIT_PWR_STATE_OFF;

	return (apple_mbox_start(rtk->mbox));
}

static int
apple_rtkit_set_ap_power_state(struct apple_rtkit *rtk, unsigned int state)
{
	uint64_t msg;
	int ret;

	rtkit_completion_reset(&rtk->ap_pwr_ack_completion);

	msg = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_PWR_STATE, state);
	ret = apple_rtkit_management_send(rtk,
	    APPLE_RTKIT_MGMT_SET_AP_PWR_STATE, msg);
	if (ret != 0)
		return (ret);

	ret = rtkit_completion_wait(&rtk->ap_pwr_ack_completion,
	    APPLE_RTKIT_COMPLETION_TIMEOUT_MS);
	if (ret != 0)
		return (ret);
	if (rtk->ap_power_state != state)
		return (EINVAL);
	return (0);
}

static int
apple_rtkit_set_iop_power_state(struct apple_rtkit *rtk, unsigned int state)
{
	uint64_t msg;
	int ret;

	rtkit_completion_reset(&rtk->iop_pwr_ack_completion);

	msg = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_PWR_STATE, state);
	ret = apple_rtkit_management_send(rtk,
	    APPLE_RTKIT_MGMT_SET_IOP_PWR_STATE, msg);
	if (ret != 0)
		return (ret);

	ret = rtkit_completion_wait(&rtk->iop_pwr_ack_completion,
	    APPLE_RTKIT_COMPLETION_TIMEOUT_MS);
	if (ret != 0)
		return (ret);
	if (rtk->iop_power_state != state)
		return (EINVAL);
	return (0);
}

int
apple_rtkit_boot(struct apple_rtkit *rtk)
{
	int ret;

	if (rtk == NULL)
		return (EINVAL);
	if (apple_rtkit_is_running(rtk))
		return (0);
	if (rtk->crashed)
		return (EINVAL);

	RTKIT_DBG(rtk, "waiting for boot to finish\n");
	ret = rtkit_completion_wait(&rtk->epmap_completion,
	    APPLE_RTKIT_COMPLETION_TIMEOUT_MS);
	if (ret != 0)
		return (ret);
	if (rtk->boot_result != 0)
		return (rtk->boot_result);

	RTKIT_DBG(rtk, "waiting for IOP power state ACK\n");
	ret = rtkit_completion_wait(&rtk->iop_pwr_ack_completion,
	    APPLE_RTKIT_COMPLETION_TIMEOUT_MS);
	if (ret != 0)
		return (ret);

	return (apple_rtkit_set_ap_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_ON));
}

int
apple_rtkit_shutdown(struct apple_rtkit *rtk)
{
	int ret;

	if (rtk == NULL)
		return (EINVAL);
	ret = apple_rtkit_set_ap_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_QUIESCED);
	if (ret != 0)
		return (ret);
	ret = apple_rtkit_set_iop_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_SLEEP);
	if (ret != 0)
		return (ret);
	return (apple_rtkit_reinit(rtk));
}

int
apple_rtkit_poweroff(struct apple_rtkit *rtk)
{
	int ret;

	if (rtk == NULL)
		return (EINVAL);
	ret = apple_rtkit_set_ap_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_OFF);
	if (ret != 0)
		return (ret);
	ret = apple_rtkit_set_iop_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_OFF);
	if (ret != 0)
		return (ret);
	return (apple_rtkit_reinit(rtk));
}

int
apple_rtkit_idle(struct apple_rtkit *rtk)
{
	int ret;

	if (rtk == NULL)
		return (EINVAL);
	ret = apple_rtkit_set_ap_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_IDLE);
	if (ret != 0)
		return (ret);
	ret = apple_rtkit_set_iop_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_IDLE);
	if (ret != 0)
		return (ret);
	rtk->iop_power_state = APPLE_RTKIT_PWR_STATE_IDLE;
	rtk->ap_power_state = APPLE_RTKIT_PWR_STATE_IDLE;
	return (0);
}

int
apple_rtkit_quiesce(struct apple_rtkit *rtk)
{
	int ret;

	if (rtk == NULL)
		return (EINVAL);
	ret = apple_rtkit_set_ap_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_QUIESCED);
	if (ret != 0)
		return (ret);
	ret = apple_rtkit_set_iop_power_state(rtk,
	    APPLE_RTKIT_PWR_STATE_QUIESCED);
	if (ret != 0)
		return (ret);
	ret = apple_rtkit_reinit(rtk);
	if (ret != 0)
		return (ret);
	rtk->iop_power_state = APPLE_RTKIT_PWR_STATE_QUIESCED;
	rtk->ap_power_state = APPLE_RTKIT_PWR_STATE_QUIESCED;
	return (0);
}

int
apple_rtkit_wake(struct apple_rtkit *rtk)
{
	uint64_t msg;
	int ret;

	if (rtk == NULL)
		return (EINVAL);
	if (apple_rtkit_is_running(rtk))
		return (EINVAL);

	rtkit_completion_reset(&rtk->iop_pwr_ack_completion);

	/*
	 * Open-coded SET_IOP_PWR_STATE since apple_rtkit_boot() waits for the
	 * ACK completion anyway.
	 */
	msg = APPLE_RTKIT_FIELD_PREP(APPLE_RTKIT_MGMT_PWR_STATE,
	    APPLE_RTKIT_PWR_STATE_INIT);
	ret = apple_rtkit_management_send(rtk,
	    APPLE_RTKIT_MGMT_SET_IOP_PWR_STATE, msg);
	if (ret != 0)
		return (ret);

	return (apple_rtkit_boot(rtk));
}

void
apple_rtkit_free(struct apple_rtkit *rtk)
{
	if (rtk == NULL)
		return;

	if (rtk->mbox != NULL) {
		apple_mbox_stop(rtk->mbox);
		apple_mbox_set_rx(rtk->mbox, NULL, NULL);
	}
	if (rtk->wq != NULL) {
		taskqueue_drain_all(rtk->wq);
		apple_rtkit_rx_flush(rtk);
		taskqueue_free(rtk->wq);
	}

	apple_rtkit_free_buffer(rtk, &rtk->ioreport_buffer);
	apple_rtkit_free_buffer(rtk, &rtk->crashlog_buffer);
	apple_rtkit_free_buffer(rtk, &rtk->oslog_buffer);
	apple_rtkit_free_buffer(rtk, &rtk->syslog_buffer);
	free(rtk->syslog_msg_buffer, M_APPLE_RTKIT);

	rtkit_completion_destroy(&rtk->ap_pwr_ack_completion);
	rtkit_completion_destroy(&rtk->iop_pwr_ack_completion);
	rtkit_completion_destroy(&rtk->epmap_completion);
	mtx_destroy(&rtk->rx_lock);
	free(rtk, M_APPLE_RTKIT);
}

static int
apple_rtkit_modevent(module_t mod, int type, void *data)
{
	(void)mod;
	(void)type;
	(void)data;
	return (0);
}

static moduledata_t apple_rtkit_mod = {
	"apple_rtkit",
	apple_rtkit_modevent,
	NULL,
};

DECLARE_MODULE(apple_rtkit, apple_rtkit_mod, SI_SUB_DRIVERS,
    SI_ORDER_MIDDLE);
MODULE_VERSION(apple_rtkit, 1);
MODULE_DEPEND(apple_rtkit, apple_mailbox, 1, 1, 1);
