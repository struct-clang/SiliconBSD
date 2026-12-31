/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple SMC (System Management Controller) core driver for FreeBSD.
 *
 * Ported from the Asahi Linux driver:
 *   drivers/mfd/macsmc.c
 *   include/linux/mfd/macsmc.h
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
 * The Apple SMC on Apple Silicon is reached through an RTKit endpoint (0x20)
 * and a shared-memory window inside the SMC SRAM region.  This module
 * implements the core SMC protocol (key read/write/RW, key enumeration and
 * key info), exposes an ofw_bus child-device framework for the DT child cells
 * (gpio/reboot/hwmon/rtc; only the hwmon cell has a separate driver now) and
 * exports a C API for child and other consumer drivers.
 *
 * FreeBSD port differences from the Linux driver:
 *  - no Linux platform/MFD bus; DT children are instantiated as FreeBSD
 *    ofw_bus child devices and matched by separate cell modules, and the
 *    core also exports a C API for consumers;
 *  - RTKit receive callbacks are delivered in process context on the RTKit
 *    RX taskqueue (recv_message_early is not used), so completion wakeups
 *    use mutex/condvar instead of interrupt-context completion logic;
 *  - no atomic mode (enter_atomic/write_atomic) yet; clean shutdown/reboot
 *    needs it and will be added with the reboot sub-driver;
 *  - no blocking notifier chain; notifications are rate-limited and logged
 *    until a consumer API is added;
 *  - replies are matched against the outstanding command sequence id so a
 *    late reply after a timeout does not complete the next command;
 *  - no devm_* helpers; detach explicitly disables notifications, detaches
 *    the RTKit pointer under the command lock, quiesces RTKit, frees it and
 *    releases resources;
 *  - errors are positive FreeBSD errno values and successful API calls
 *    return 0 (the reply length is validated internally).
 *
 * QEMU virt has no Apple SMC node, so only compilation and module
 * load/unload have been exercised; none of the RTKit/protocol/SRAM paths
 * have run on hardware.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/condvar.h>
#include <sys/endian.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/sysctl.h>
#include <sys/time.h>

#include <machine/atomic.h>
#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "apple_pmgr.h"
#include "apple_rtkit.h"
#include "apple_smc.h"

#define	SMC_ENDPOINT			0x20

/* We do not know the true shared-memory size; this is the upstream value. */
#define	SMC_SHMEM_SIZE			0x1000
#define	SMC_MAX_SIZE			255

#define	SMC_MSG_READ_KEY		0x10
#define	SMC_MSG_WRITE_KEY		0x11
#define	SMC_MSG_GET_KEY_BY_INDEX	0x12
#define	SMC_MSG_GET_KEY_INFO		0x13
#define	SMC_MSG_INITIALIZE		0x17
#define	SMC_MSG_NOTIFICATION		0x18
#define	SMC_MSG_RW_KEY			0x20

#define	SMC_DATA_SHIFT			32
#define	SMC_WSIZE_SHIFT			24
#define	SMC_SIZE_SHIFT			16
#define	SMC_ID_SHIFT			12
#define	SMC_MSG_SHIFT			0
#define	SMC_MASK(field)			(0xffULL << (field))
#define	SMC_FIELD(field, val)		\
	(((uint64_t)(val) << (field)) & SMC_MASK(field))
#define	SMC_FIELD_GET(field, val)	\
	((uint32_t)(((uint64_t)(val) >> (field)) & 0xffU))
#define	SMC_ID_GET(val)			\
	((unsigned int)(((uint64_t)(val) >> SMC_ID_SHIFT) & 0xfU))
#define	SMC_DATA_GET(val)		((uint32_t)((uint64_t)(val) >> 32))

#define	SMC_TIMEOUT_MS			500

struct apple_smc_completion {
	struct mtx	lock;
	struct cv	cv;
	bool		done;
};

struct apple_smc {
	device_t	dev;
	struct resource	*sram_res;
	int		sram_rid;
	bus_space_tag_t	sram_tag;
	bus_space_handle_t sram_handle;
	uint64_t	sram_base;
	uint64_t	sram_size;

	struct apple_rtkit *rtk;
	struct mtx	lock;
	struct apple_smc_completion init_done;
	struct apple_smc_completion cmd_done;

	struct apple_rtkit_shmem shmem;
	bool		shmem_valid;
	bus_space_tag_t	shmem_tag;
	bus_space_handle_t shmem_handle;

	int		boot_stage;
	uint32_t	key_count;
	uint64_t	cmd_ret;
	bool		cmd_pending;
	unsigned int	cmd_pending_id;
	unsigned int	msg_id;
	bool		notifications_enabled;

	char		sysctl_key[8];
	struct timeval	notify_last;
	int		notify_count;
	struct timeval	stray_last;
	int		stray_count;
};

static int apple_smc_probe(device_t dev);
static int apple_smc_attach(device_t dev);
static int apple_smc_detach(device_t dev);

static const struct ofw_bus_devinfo *
apple_smc_get_devinfo(device_t bus __unused, device_t child)
{
	return (device_get_ivars(child));
}

static void
apple_smc_child_deleted(device_t dev __unused, device_t child)
{
	struct ofw_bus_devinfo *obd;

	obd = device_get_ivars(child);
	if (obd != NULL) {
		ofw_bus_gen_destroy_devinfo(obd);
		free(obd, M_DEVBUF);
	}
}

static void
apple_smc_add_children(device_t dev)
{
	phandle_t node, child;
	struct ofw_bus_devinfo *obd;
	device_t cdev;

	node = ofw_bus_get_node(dev);
	for (child = OF_child(node); child > 0; child = OF_peer(child)) {
		obd = malloc(sizeof(*obd), M_DEVBUF, M_WAITOK | M_ZERO);
		if (ofw_bus_gen_setup_devinfo(obd, child) != 0) {
			free(obd, M_DEVBUF);
			continue;
		}
		cdev = device_add_child(dev, NULL, DEVICE_UNIT_ANY);
		if (cdev == NULL) {
			device_printf(dev, "failed to add SMC child device\n");
			ofw_bus_gen_destroy_devinfo(obd);
			free(obd, M_DEVBUF);
			continue;
		}
		device_set_ivars(cdev, obd);
	}
}

static const struct ofw_compat_data compat_data[] = {
	{ "apple,t8103-smc", 1 },
	{ "apple,smc", 1 },
	{ NULL, 0 },
};

static void
apple_smc_completion_init(struct apple_smc_completion *c, const char *name)
{
	mtx_init(&c->lock, name, NULL, MTX_DEF);
	cv_init(&c->cv, name);
	c->done = false;
}

static void
apple_smc_completion_destroy(struct apple_smc_completion *c)
{
	cv_destroy(&c->cv);
	mtx_destroy(&c->lock);
}

static void
apple_smc_cmd_arm(struct apple_smc *sc, unsigned int id)
{
	mtx_lock(&sc->cmd_done.lock);
	sc->cmd_ret = 0;
	sc->cmd_pending_id = id;
	sc->cmd_pending = true;
	sc->cmd_done.done = false;
	mtx_unlock(&sc->cmd_done.lock);
}

static void
apple_smc_cmd_disarm(struct apple_smc *sc)
{
	mtx_lock(&sc->cmd_done.lock);
	sc->cmd_pending = false;
	mtx_unlock(&sc->cmd_done.lock);
}

static void
apple_smc_cmd_crashed(struct apple_smc *sc)
{
	mtx_lock(&sc->cmd_done.lock);
	sc->cmd_pending = false;
	sc->cmd_done.done = true;
	cv_broadcast(&sc->cmd_done.cv);
	mtx_unlock(&sc->cmd_done.lock);
}

static void
apple_smc_completion_signal(struct apple_smc_completion *c)
{
	mtx_lock(&c->lock);
	c->done = true;
	cv_broadcast(&c->cv);
	mtx_unlock(&c->lock);
}

static int
apple_smc_completion_wait(struct apple_smc_completion *c, int timeout_ms)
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

static int
apple_smc_rtkit_shmem_setup(void *cookie, struct apple_rtkit_shmem *bfr)
{
	struct apple_smc *sc = cookie;
	rman_res_t end, off;

	if (sc == NULL || bfr == NULL)
		return (EINVAL);
	if (bfr->size == 0)
		return (EINVAL);
	if (bfr->iova == 0) {
		device_printf(sc->dev, "RTKit wants a RAM buffer without SRAM "
		    "address\n");
		return (EIO);
	}
	if (bfr->iova < sc->sram_base) {
		device_printf(sc->dev, "RTKit buffer 0x%jx+0x%jx outside "
		    "SRAM [0x%jx, 0x%jx]\n",
		    (uintmax_t)bfr->iova, (uintmax_t)bfr->size,
		    (uintmax_t)sc->sram_base,
		    (uintmax_t)(sc->sram_base + sc->sram_size));
		return (EFAULT);
	}
	off = (rman_res_t)(bfr->iova - sc->sram_base);
	end = off + (rman_res_t)bfr->size;
	if (off > sc->sram_size || end < off || end > sc->sram_size) {
		device_printf(sc->dev, "RTKit buffer 0x%jx+0x%jx outside "
		    "SRAM [0x%jx, 0x%jx]\n",
		    (uintmax_t)bfr->iova, (uintmax_t)bfr->size,
		    (uintmax_t)sc->sram_base,
		    (uintmax_t)(sc->sram_base + sc->sram_size));
		return (EFAULT);
	}

	if (bus_space_subregion(sc->sram_tag, sc->sram_handle,
	    (bus_size_t)off, (bus_size_t)bfr->size,
	    &bfr->iomem_handle) != 0) {
		device_printf(sc->dev, "failed to map RTKit buffer at "
		    "SRAM offset 0x%jx\n", (uintmax_t)off);
		return (ENXIO);
	}
	bfr->iomem_tag = sc->sram_tag;
	bfr->iomem_valid = true;
	bfr->is_mapped = true;
	bfr->buffer = NULL;
	bfr->private = NULL;
	return (0);
}

static void
apple_smc_rtkit_crashed(void *cookie, const void *crashlog __unused,
    size_t crashlog_size __unused)
{
	struct apple_smc *sc = cookie;

	atomic_store_int(&sc->boot_stage, APPLE_SMC_ERROR_CRASHED);
	apple_smc_completion_signal(&sc->init_done);
	apple_smc_cmd_crashed(sc);
	device_printf(sc->dev, "SMC crashed\n");
}

static void
apple_smc_rtkit_recv(void *cookie, uint8_t endpoint, uint64_t message)
{
	struct apple_smc *sc = cookie;
	int error;

	if (endpoint != SMC_ENDPOINT) {
		device_printf(sc->dev,
		    "received message for unknown endpoint 0x%x\n", endpoint);
		return;
	}

	if (atomic_load_int(&sc->boot_stage) == APPLE_SMC_BOOTING) {
		sc->shmem.iova = message;
		sc->shmem.size = SMC_SHMEM_SIZE;
		sc->shmem.buffer = NULL;
		sc->shmem.iomem_tag = NULL;
		sc->shmem.iomem_handle = 0;
		sc->shmem.iomem_valid = false;
		sc->shmem.is_mapped = false;
		sc->shmem.private = NULL;
		error = apple_smc_rtkit_shmem_setup(sc, &sc->shmem);
		if (error != 0) {
			atomic_store_int(&sc->boot_stage,
			    APPLE_SMC_ERROR_NO_SHMEM);
			device_printf(sc->dev,
			    "failed to initialize shared memory: %d\n",
			    error);
		} else {
			sc->shmem_valid = true;
			sc->shmem_tag = sc->shmem.iomem_tag;
			sc->shmem_handle = sc->shmem.iomem_handle;
			atomic_store_int(&sc->boot_stage,
			    APPLE_SMC_INITIALIZED);
		}
		apple_smc_completion_signal(&sc->init_done);
		return;
	}

	if (SMC_FIELD_GET(SMC_MSG_SHIFT, message) == SMC_MSG_NOTIFICATION) {
		if (ppsratecheck(&sc->notify_last, &sc->notify_count, 1))
			device_printf(sc->dev, "notification: data=0x%x\n",
			    SMC_DATA_GET(message));
		return;
	}

	/*
	 * Match replies against the outstanding command sequence id so that a
	 * late reply after a timeout cannot complete the next command.
	 */
	mtx_lock(&sc->cmd_done.lock);
	if (!sc->cmd_pending ||
	    SMC_ID_GET(message) != sc->cmd_pending_id) {
		bool pending = sc->cmd_pending;
		unsigned int want = sc->cmd_pending_id;

		mtx_unlock(&sc->cmd_done.lock);
		if (ppsratecheck(&sc->stray_last, &sc->stray_count, 1))
			device_printf(sc->dev,
			    "ignoring unexpected reply 0x%jx "
			    "(pending=%d id=%u)\n",
			    (uintmax_t)message, pending, want);
		return;
	}
	sc->cmd_ret = message;
	sc->cmd_pending = false;
	sc->cmd_done.done = true;
	cv_broadcast(&sc->cmd_done.cv);
	mtx_unlock(&sc->cmd_done.lock);
}

static const struct apple_rtkit_ops apple_smc_rtkit_ops = {
	.crashed = apple_smc_rtkit_crashed,
	.recv_message = apple_smc_rtkit_recv,
	.recv_message_early = NULL,
	.shmem_setup = apple_smc_rtkit_shmem_setup,
	.shmem_destroy = NULL,
};

static int
apple_smc_cmd_locked(struct apple_smc *sc, uint8_t cmd, uint64_t arg,
    uint8_t size, uint8_t wsize, uint32_t *ret_data, uint8_t *ret_size)
{
	uint64_t msg, reply;
	unsigned int id;
	int error;

	mtx_assert(&sc->lock, MA_OWNED);

	if (sc->rtk == NULL)
		return (ENXIO);
	if (atomic_load_int(&sc->boot_stage) != APPLE_SMC_INITIALIZED)
		return (EIO);

	sc->msg_id = (sc->msg_id + 1) & 0xf;
	id = sc->msg_id;
	msg = SMC_FIELD(SMC_MSG_SHIFT, cmd) |
	    SMC_FIELD(SMC_SIZE_SHIFT, size) |
	    SMC_FIELD(SMC_WSIZE_SHIFT, wsize) |
	    ((uint64_t)(id & 0xf) << SMC_ID_SHIFT) |
	    ((uint64_t)(arg & 0xffffffffULL) << SMC_DATA_SHIFT);

	apple_smc_cmd_arm(sc, id);
	error = apple_rtkit_send_message(sc->rtk, SMC_ENDPOINT, msg, false);
	if (error != 0) {
		apple_smc_cmd_disarm(sc);
		device_printf(sc->dev, "failed to send command: %d\n", error);
		return (error);
	}

	error = apple_smc_completion_wait(&sc->cmd_done, SMC_TIMEOUT_MS);
	if (error != 0) {
		apple_smc_cmd_disarm(sc);
		device_printf(sc->dev, "command timed out (0x%jx)\n",
		    (uintmax_t)msg);
		return (error);
	}
	if (atomic_load_int(&sc->boot_stage) != APPLE_SMC_INITIALIZED) {
		apple_smc_cmd_disarm(sc);
		device_printf(sc->dev,
		    "SMC not initialized while waiting for command (stage %d)\n",
		    atomic_load_int(&sc->boot_stage));
		return (EIO);
	}

	mtx_lock(&sc->cmd_done.lock);
	reply = sc->cmd_ret;
	mtx_unlock(&sc->cmd_done.lock);
	if (SMC_ID_GET(reply) != id) {
		device_printf(sc->dev,
		    "command sequence mismatch (expected %u, got %u)\n",
		    id, SMC_ID_GET(reply));
		return (EIO);
	}
	if (SMC_FIELD_GET(SMC_MSG_SHIFT, reply) != 0) {
		device_printf(sc->dev, "command 0x%x failed with result 0x%x\n",
		    cmd, SMC_FIELD_GET(SMC_MSG_SHIFT, reply));
		return (EIO);
	}
	if (ret_data != NULL)
		*ret_data = SMC_DATA_GET(reply);
	if (ret_size != NULL)
		*ret_size = (uint8_t)SMC_FIELD_GET(SMC_SIZE_SHIFT, reply);
	return (0);
}

static int
apple_smc_rw_locked(struct apple_smc *sc, uint32_t key, const void *wbuf,
    size_t wsize, void *rbuf, size_t rsize)
{
	uint8_t cmd, ret_size;
	uint32_t rdata;
	size_t smc_size, smc_wsize;
	int error;

	mtx_assert(&sc->lock, MA_OWNED);

	if (wsize > SMC_MAX_SIZE || rsize > SMC_MAX_SIZE)
		return (EINVAL);
	if (wsize == 0 && rsize == 0)
		return (EINVAL);
	if (wsize > 0 && wbuf == NULL)
		return (EINVAL);
	if (rsize > 0 && rbuf == NULL)
		return (EINVAL);

	if (wsize > 0 && rsize > 0) {
		cmd = SMC_MSG_RW_KEY;
		smc_size = rsize;
		smc_wsize = wsize;
	} else if (wsize > 0) {
		cmd = SMC_MSG_WRITE_KEY;
		smc_size = wsize;
		smc_wsize = 0;
	} else {
		cmd = SMC_MSG_READ_KEY;
		smc_size = rsize;
		smc_wsize = 0;
	}

	if (wsize > 0) {
		if (!sc->shmem_valid)
			return (EIO);
		bus_space_write_region_1(sc->shmem_tag, sc->shmem_handle, 0,
		    wbuf, wsize);
	}
	if (rsize > 4 && !sc->shmem_valid)
		return (EIO);

	rdata = 0;
	ret_size = 0;
	error = apple_smc_cmd_locked(sc, cmd, key, (uint8_t)smc_size,
	    (uint8_t)smc_wsize, &rdata, &ret_size);
	if (error != 0)
		return (error);
	if (rsize > 0 && ret_size != rsize) {
		device_printf(sc->dev,
		    "reply size mismatch (expected %zu, got %u)\n",
		    rsize, ret_size);
		return (EIO);
	}

	if (rsize > 0) {
		if (rsize <= 4) {
			memcpy(rbuf, &rdata, rsize);
		} else {
			bus_space_read_region_1(sc->shmem_tag,
			    sc->shmem_handle, 0, rbuf, rsize);
		}
	}
	return (0);
}

static int
apple_smc_write_flag(struct apple_smc *sc, uint32_t key, bool state)
{
	uint8_t val;

	val = state ? 1 : 0;
	return (apple_smc_write(sc, key, &val, sizeof(val)));
}

int
apple_smc_read(struct apple_smc *smc, uint32_t key, void *buf, size_t size)
{
	int error;

	if (smc == NULL)
		return (EINVAL);
	mtx_lock(&smc->lock);
	error = apple_smc_rw_locked(smc, key, NULL, 0, buf, size);
	mtx_unlock(&smc->lock);
	return (error);
}

int
apple_smc_write(struct apple_smc *smc, uint32_t key, const void *buf,
    size_t size)
{
	int error;

	if (smc == NULL)
		return (EINVAL);
	mtx_lock(&smc->lock);
	error = apple_smc_rw_locked(smc, key, buf, size, NULL, 0);
	mtx_unlock(&smc->lock);
	return (error);
}

int
apple_smc_rw(struct apple_smc *smc, uint32_t key, const void *wbuf,
    size_t wsize, void *rbuf, size_t rsize)
{
	int error;

	if (smc == NULL)
		return (EINVAL);
	mtx_lock(&smc->lock);
	error = apple_smc_rw_locked(smc, key, wbuf, wsize, rbuf, rsize);
	mtx_unlock(&smc->lock);
	return (error);
}

int
apple_smc_get_key_by_index(struct apple_smc *smc, uint32_t index,
    uint32_t *key)
{
	uint32_t rdata;
	int error;

	if (smc == NULL || key == NULL)
		return (EINVAL);
	mtx_lock(&smc->lock);
	error = apple_smc_cmd_locked(smc, SMC_MSG_GET_KEY_BY_INDEX, index, 0,
	    0, &rdata, NULL);
	mtx_unlock(&smc->lock);
	if (error != 0)
		return (error);
	*key = (uint32_t)__builtin_bswap32(rdata);
	return (0);
}

int
apple_smc_get_key_info(struct apple_smc *smc, uint32_t key,
    struct apple_smc_key_info *info)
{
	uint8_t key_info[6];
	int error;

	if (smc == NULL)
		return (EINVAL);
	mtx_lock(&smc->lock);
	error = apple_smc_cmd_locked(smc, SMC_MSG_GET_KEY_INFO, key, 0, 0,
	    NULL, NULL);
	if (error == 0 && info != NULL) {
		if (!smc->shmem_valid) {
			error = EIO;
		} else {
			bus_space_read_region_1(smc->shmem_tag,
			    smc->shmem_handle, 0, key_info, sizeof(key_info));
		}
	}
	mtx_unlock(&smc->lock);
	if (error != 0)
		return (error);
	if (info != NULL) {
		info->size = key_info[0];
		info->type_code = be32dec(&key_info[1]);
		info->flags = key_info[5];
	}
	return (0);
}

bool
apple_smc_key_exists(struct apple_smc *smc, uint32_t key)
{
	return (apple_smc_get_key_info(smc, key, NULL) == 0);
}

struct apple_smc *
apple_smc_get_handle(device_t dev)
{
	if (dev == NULL)
		return (NULL);
	return (device_get_softc(dev));
}

static bool
apple_smc_parse_key(const char *buf, uint32_t *key)
{
	if (strlen(buf) != 4)
		return (false);
	*key = ((uint32_t)(uint8_t)buf[0] << 24) |
	    ((uint32_t)(uint8_t)buf[1] << 16) |
	    ((uint32_t)(uint8_t)buf[2] << 8) |
	    (uint32_t)(uint8_t)buf[3];
	return (true);
}

static int
apple_smc_sysctl_key(SYSCTL_HANDLER_ARGS)
{
	struct apple_smc *sc = arg1;
	char keybuf[8];
	int error, i;

	mtx_lock(&sc->lock);
	strlcpy(keybuf, sc->sysctl_key, sizeof(keybuf));
	mtx_unlock(&sc->lock);

	error = sysctl_handle_string(oidp, keybuf, sizeof(keybuf), req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (strlen(keybuf) != 4)
		return (EINVAL);
	for (i = 0; i < 4; i++) {
		if ((unsigned char)keybuf[i] < 0x20 ||
		    (unsigned char)keybuf[i] > 0x7e)
			return (EINVAL);
	}
	mtx_lock(&sc->lock);
	strlcpy(sc->sysctl_key, keybuf, sizeof(sc->sysctl_key));
	mtx_unlock(&sc->lock);
	return (0);
}

static int
apple_smc_sysctl_key_info(SYSCTL_HANDLER_ARGS)
{
	struct apple_smc *sc = arg1;
	struct apple_smc_key_info info;
	char keybuf[8], out[96];
	uint32_t key;
	int error;

	if (req->newptr != NULL)
		return (EPERM);
	mtx_lock(&sc->lock);
	strlcpy(keybuf, sc->sysctl_key, sizeof(keybuf));
	mtx_unlock(&sc->lock);
	if (!apple_smc_parse_key(keybuf, &key))
		return (EINVAL);
	error = apple_smc_get_key_info(sc, key, &info);
	if (error != 0)
		return (error);
	snprintf(out, sizeof(out), "type=0x%08x size=%u flags=0x%02x",
	    info.type_code, info.size, info.flags);
	return (SYSCTL_OUT(req, out, strlen(out) + 1));
}

static int
apple_smc_sysctl_value(SYSCTL_HANDLER_ARGS)
{
	static const char hex[] = "0123456789abcdef";
	struct apple_smc *sc = arg1;
	struct apple_smc_key_info info;
	uint8_t data[SMC_MAX_SIZE];
	char keybuf[8], out[2 * SMC_MAX_SIZE + 1];
	uint32_t key;
	size_t i;
	int error;

	if (req->newptr != NULL)
		return (EPERM);
	mtx_lock(&sc->lock);
	strlcpy(keybuf, sc->sysctl_key, sizeof(keybuf));
	mtx_unlock(&sc->lock);
	if (!apple_smc_parse_key(keybuf, &key))
		return (EINVAL);
	error = apple_smc_get_key_info(sc, key, &info);
	if (error != 0)
		return (error);
	if (info.size == 0 || info.size > SMC_MAX_SIZE)
		return (EIO);
	error = apple_smc_read(sc, key, data, info.size);
	if (error != 0)
		return (error);
	for (i = 0; i < info.size; i++) {
		out[2 * i] = hex[data[i] >> 4];
		out[2 * i + 1] = hex[data[i] & 0xf];
	}
	out[2 * info.size] = '\0';
	return (SYSCTL_OUT(req, out, strlen(out) + 1));
}

static int
apple_smc_probe(device_t dev)
{
	const struct ofw_compat_data *cd;

	if (!ofw_bus_status_okay(dev))
		return (ENXIO);
	cd = ofw_bus_search_compatible(dev, compat_data);
	if (cd->ocd_data == 0)
		return (ENXIO);
	device_set_desc(dev, "Apple SMC (System Management Controller)");
	return (BUS_PROBE_DEFAULT);
}

static int
apple_smc_attach(device_t dev)
{
	struct apple_smc *sc;
	struct sysctl_ctx_list *ctx;
	struct sysctl_oid_list *children;
	phandle_t node;
	uint8_t count_buf[4];
	int error, rid;

	sc = device_get_softc(dev);
	sc->dev = dev;
	sc->sram_rid = -1;
	sc->cmd_pending = false;
	atomic_store_int(&sc->boot_stage, APPLE_SMC_BOOTING);
	strlcpy(sc->sysctl_key, "NTAP", sizeof(sc->sysctl_key));

	mtx_init(&sc->lock, "apple_smc", NULL, MTX_DEF);
	apple_smc_completion_init(&sc->init_done, "apple_smc_init");
	apple_smc_completion_init(&sc->cmd_done, "apple_smc_cmd");

	node = ofw_bus_get_node(dev);
	rid = 1;
	if (ofw_bus_find_string_index(node, "reg-names", "sram", &rid) != 0) {
		device_printf(dev, "missing sram reg entry\n");
		error = ENXIO;
		goto fail_locks;
	}
	sc->sram_rid = rid;
	sc->sram_res = bus_alloc_resource_any(dev, SYS_RES_MEMORY,
	    &sc->sram_rid, RF_ACTIVE);
	if (sc->sram_res == NULL) {
		device_printf(dev, "could not allocate SRAM memory resource\n");
		error = ENXIO;
		goto fail_locks;
	}
	sc->sram_tag = rman_get_bustag(sc->sram_res);
	sc->sram_handle = rman_get_bushandle(sc->sram_res);
	sc->sram_base = (uint64_t)rman_get_start(sc->sram_res);
	sc->sram_size = (uint64_t)rman_get_size(sc->sram_res);
	if (sc->sram_size < SMC_SHMEM_SIZE) {
		device_printf(dev, "SRAM region too small: %ju bytes\n",
		    (uintmax_t)sc->sram_size);
		error = ENXIO;
		goto fail_res;
	}

	error = apple_pmgr_power_on_consumer(dev);
	if (error != 0) {
		device_printf(dev, "failed to power on PMGR domain(s): %d\n",
		    error);
		goto fail_res;
	}

	sc->rtk = apple_rtkit_init(dev, sc, NULL, 0, &apple_smc_rtkit_ops);
	if (sc->rtk == NULL) {
		device_printf(dev, "failed to initialize RTKit\n");
		error = ENXIO;
		goto fail_res;
	}
	error = apple_rtkit_wake(sc->rtk);
	if (error != 0) {
		device_printf(dev, "failed to wake up SMC: %d\n", error);
		goto fail_rtk;
	}
	error = apple_rtkit_start_ep(sc->rtk, SMC_ENDPOINT);
	if (error != 0) {
		device_printf(dev, "failed to start SMC endpoint: %d\n", error);
		goto fail_rtk;
	}
	error = apple_rtkit_send_message(sc->rtk, SMC_ENDPOINT,
	    SMC_FIELD(SMC_MSG_SHIFT, SMC_MSG_INITIALIZE), false);
	if (error != 0) {
		device_printf(dev, "failed to send init message: %d\n", error);
		goto fail_rtk;
	}
	error = apple_smc_completion_wait(&sc->init_done, SMC_TIMEOUT_MS);
	if (error != 0) {
		device_printf(dev, "timed out initializing SMC\n");
		goto fail_rtk;
	}
	if (atomic_load_int(&sc->boot_stage) != APPLE_SMC_INITIALIZED) {
		device_printf(dev, "SMC failed to boot (stage %d)\n",
		    atomic_load_int(&sc->boot_stage));
		error = EIO;
		goto fail_rtk;
	}

	error = apple_smc_read(sc, SMC_KEY(#KEY), count_buf,
	    sizeof(count_buf));
	if (error != 0) {
		device_printf(dev, "failed to get key count: %d\n", error);
		goto fail_rtk;
	}
	sc->key_count = be32dec(count_buf);

	error = apple_smc_write_flag(sc, SMC_KEY(NTAP), true);
	if (error != 0) {
		device_printf(dev, "failed to enable notifications: %d\n",
		    error);
		goto fail_rtk;
	}
	sc->notifications_enabled = true;

	ctx = device_get_sysctl_ctx(dev);
	children = SYSCTL_CHILDREN(device_get_sysctl_tree(dev));
	SYSCTL_ADD_INT(ctx, children, OID_AUTO, "boot_stage", CTLFLAG_RD,
	    &sc->boot_stage, 0, "SMC boot stage");
	SYSCTL_ADD_UINT(ctx, children, OID_AUTO, "key_count", CTLFLAG_RD,
	    &sc->key_count, 0, "Number of SMC keys");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "sram_base", CTLFLAG_RD,
	    &sc->sram_base, 0, "SMC SRAM physical base");
	SYSCTL_ADD_U64(ctx, children, OID_AUTO, "sram_size", CTLFLAG_RD,
	    &sc->sram_size, 0, "SMC SRAM size");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "key",
	    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    apple_smc_sysctl_key, "A",
	    "FourCC SMC key used by value/key_info");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "key_info",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_smc_sysctl_key_info, "A", "SMC key type/size/flags");
	SYSCTL_ADD_PROC(ctx, children, OID_AUTO, "value",
	    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_MPSAFE, sc, 0,
	    apple_smc_sysctl_value, "A", "SMC key value as hex bytes");

	apple_smc_add_children(dev);
	bus_attach_children(dev);

	device_printf(dev,
	    "SMC ready: %u keys, SRAM 0x%jx+0x%jx\n", sc->key_count,
	    (uintmax_t)sc->sram_base, (uintmax_t)sc->sram_size);
	return (0);

fail_rtk:
	if (sc->rtk != NULL) {
		if (apple_rtkit_is_running(sc->rtk))
			(void)apple_rtkit_quiesce(sc->rtk);
		apple_rtkit_free(sc->rtk);
		sc->rtk = NULL;
	}
fail_res:
	if (sc->sram_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->sram_rid,
		    sc->sram_res);
		sc->sram_res = NULL;
	}
fail_locks:
	apple_smc_completion_destroy(&sc->cmd_done);
	apple_smc_completion_destroy(&sc->init_done);
	mtx_destroy(&sc->lock);
	return (error);
}

static int
apple_smc_detach(device_t dev)
{
	struct apple_smc *sc;
	struct apple_rtkit *rtk;
	int error;

	sc = device_get_softc(dev);

	/*
	 * Delete SMC child cells first so no child can issue new SMC commands
	 * while the transport is being shut down.
	 */
	error = device_delete_children(dev);
	if (error != 0) {
		device_printf(dev, "failed to delete child devices: %d\n",
		    error);
		return (error);
	}
	if (sc->notifications_enabled) {
		error = apple_smc_write_flag(sc, SMC_KEY(NTAP), false);
		if (error != 0)
			device_printf(dev,
			    "failed to disable notifications: %d\n", error);
		sc->notifications_enabled = false;
	}
	/*
	 * Detach the RTKit instance under sc->lock so no API call can start
	 * using it after we begin quiescing/freeing it.
	 */
	mtx_lock(&sc->lock);
	rtk = sc->rtk;
	sc->rtk = NULL;
	mtx_unlock(&sc->lock);
	if (rtk != NULL) {
		if (apple_rtkit_is_running(rtk))
			(void)apple_rtkit_quiesce(rtk);
		apple_rtkit_free(rtk);
	}
	if (sc->sram_res != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->sram_rid,
		    sc->sram_res);
		sc->sram_res = NULL;
	}
	apple_smc_completion_destroy(&sc->cmd_done);
	apple_smc_completion_destroy(&sc->init_done);
	mtx_destroy(&sc->lock);
	return (0);
}

static device_method_t apple_smc_methods[] = {
	/* Device interface */
	DEVMETHOD(device_probe, apple_smc_probe),
	DEVMETHOD(device_attach, apple_smc_attach),
	DEVMETHOD(device_detach, apple_smc_detach),

	/* Bus interface */
	DEVMETHOD(bus_child_deleted, apple_smc_child_deleted),
	DEVMETHOD(bus_child_pnpinfo, ofw_bus_gen_child_pnpinfo),
	DEVMETHOD(bus_get_device_path, ofw_bus_gen_get_device_path),

	/* ofw_bus interface */
	DEVMETHOD(ofw_bus_get_devinfo, apple_smc_get_devinfo),
	DEVMETHOD(ofw_bus_get_compat, ofw_bus_gen_get_compat),
	DEVMETHOD(ofw_bus_get_model, ofw_bus_gen_get_model),
	DEVMETHOD(ofw_bus_get_name, ofw_bus_gen_get_name),
	DEVMETHOD(ofw_bus_get_node, ofw_bus_gen_get_node),
	DEVMETHOD(ofw_bus_get_type, ofw_bus_gen_get_type),

	DEVMETHOD_END
};

static driver_t apple_smc_driver = {
	"apple_smc",
	apple_smc_methods,
	sizeof(struct apple_smc),
};

DRIVER_MODULE(apple_smc, simplebus, apple_smc_driver, 0, 0);
MODULE_DEPEND(apple_smc, apple_pmgr, 1, 1, 1);
MODULE_DEPEND(apple_smc, apple_mailbox, 1, 1, 1);
MODULE_DEPEND(apple_smc, apple_rtkit, 1, 1, 1);
MODULE_VERSION(apple_smc, 1);
