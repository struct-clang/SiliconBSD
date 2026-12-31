/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Apple SMC hwmon sensor cell for FreeBSD.
 *
 * Ported from the Asahi Linux driver:
 *   drivers/hwmon/macsmc-hwmon.c
 *   Copyright (C) The Asahi Linux Contributors
 *   SPDX-License-Identifier: GPL-2.0-only OR MIT
 *
 * The upstream file is dual-licensed; this port reuses it under the MIT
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
 * FreeBSD port notes:
 *  - FreeBSD has no hwmon midlayer; each DT sensor becomes a sysctl node
 *    under dev.apple_smc_hwmon.<unit>.<sensor> with an optional label and a
 *    read-only attribute in the Linux hwmon units (milli-degrees C,
 *    millivolts, milliamps, microwatts, RPM): a single "value" attribute
 *    for current/power/temperature/voltage sensors, and "input",
 *    "minimum", "maximum", "target" for fan nodes.
 *  - Fan speed target/mode writes (upstream's unsafe fan_control knob) are
 *    intentionally not ported; all exposed attributes are read-only.
 *  - Sensor key inventory, labels and fan optional keys come from the
 *    apple,smc-hwmon DT child exactly as upstream.  Key metadata is queried
 *    from the parent SMC core during attach; sensors whose keys are absent
 *    are skipped (a fan with a missing optional key is skipped as upstream).
 *  - QEMU virt has no SMC node, so only compilation and module load/unload
 *    have been exercised; no sensor read has run on hardware.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/sysctl.h>
#include <sys/types.h>

#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "apple_smc.h"

#define	SMC_HWMON_MAX_LABEL	32

#define	SMC_TYPE_FLT		0x666c7420U	/* "flt " */
#define	SMC_TYPE_IOFT		0x696f6674U	/* "ioft" */

#define	FLT_SIGN_MASK		0x80000000U
#define	FLT_EXP_MASK		0x7f800000U
#define	FLT_MANT_MASK		0x007fffffU
#define	FLT_EXP_SHIFT		23
#define	FLT_EXP_BIAS		127
#define	FLT_MANT_BIAS		23

struct apple_smc_hwmon_sensor {
	struct apple_smc *smc;
	uint32_t key;
	struct apple_smc_key_info info;
	int scale;
	const char *attr_name;
	char label[SMC_HWMON_MAX_LABEL];
	struct apple_smc_hwmon_sensor *next;
};

struct apple_smc_hwmon_softc {
	device_t dev;
	struct apple_smc *smc;
	struct sysctl_ctx_list sysctl_ctx;
	bool sysctl_ctx_initialized;
	struct apple_smc_hwmon_sensor *sensors;
	int nsensors;
};

static uint32_t
hwmon_fourcc(const char *s)
{
	return ((uint32_t)(uint8_t)s[0] << 24 |
	    (uint32_t)(uint8_t)s[1] << 16 |
	    (uint32_t)(uint8_t)s[2] << 8 |
	    (uint32_t)(uint8_t)s[3]);
}

static bool
hwmon_copy_string(phandle_t node, const char *prop, char *dst, size_t dstlen)
{
	void *p;
	ssize_t len;
	size_t copy;

	if (dstlen == 0)
		return (false);
	dst[0] = '\0';
	p = NULL;
	len = OF_getprop_alloc(node, prop, &p);
	if (len <= 0 || p == NULL) {
		if (len > 0)
			OF_prop_free(p);
		return (false);
	}
	copy = MIN((size_t)len, dstlen - 1);
	memcpy(dst, p, copy);
	dst[copy] = '\0';
	OF_prop_free(p);
	return (copy > 0);
}

static bool
hwmon_get_key(phandle_t node, const char *prop, uint32_t *key)
{
	void *p;
	ssize_t len;

	p = NULL;
	len = OF_getprop_alloc(node, prop, &p);
	if (len != 5 || p == NULL || ((const char *)p)[4] != '\0') {
		if (len > 0)
			OF_prop_free(p);
		return (false);
	}
	*key = hwmon_fourcc(p);
	OF_prop_free(p);
	return (true);
}

static void
hwmon_sanitize_name(const char *in, char *out, size_t outlen)
{
	size_t i;
	unsigned char c;

	if (outlen == 0)
		return;
	for (i = 0; in[i] != '\0' && i + 1 < outlen; i++) {
		c = (unsigned char)in[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') || c == '_')
			out[i] = (char)c;
		else
			out[i] = '_';
	}
	out[i] = '\0';
}

static struct apple_smc_hwmon_sensor *
hwmon_new_sensor(struct apple_smc_hwmon_softc *sc, uint32_t key, int scale,
    const char *attr_name, const char *label)
{
	struct apple_smc_hwmon_sensor *s;
	int error;

	s = malloc(sizeof(*s), M_DEVBUF, M_WAITOK | M_ZERO);
	error = apple_smc_get_key_info(sc->smc, key, &s->info);
	if (error != 0) {
		free(s, M_DEVBUF);
		return (NULL);
	}
	s->smc = sc->smc;
	s->key = key;
	s->scale = scale;
	s->attr_name = attr_name;
	strlcpy(s->label, label, sizeof(s->label));
	s->next = sc->sensors;
	sc->sensors = s;
	sc->nsensors++;
	return (s);
}

static int
hwmon_f32_scaled(uint32_t fval, int scale, int64_t *out)
{
	uint64_t val;
	int exp;

	val = (uint64_t)((fval & FLT_MANT_MASK) | (1U << FLT_MANT_BIAS));
	exp = (int)((fval & FLT_EXP_MASK) >> FLT_EXP_SHIFT) -
	    FLT_EXP_BIAS - FLT_MANT_BIAS;

	val *= (uint64_t)scale;

	if (exp > 63)
		val = UINT64_MAX;
	else if (exp < -63)
		val = 0;
	else if (exp < 0)
		val >>= -exp;
	else if (exp != 0 &&
	    (val & ~((1ULL << (64 - exp)) - 1)) != 0)
		val = UINT64_MAX;
	else
		val <<= exp;

	if ((fval & FLT_SIGN_MASK) != 0) {
		if (val >= ((uint64_t)INT64_MAX + 1))
			*out = INT64_MIN;
		else
			*out = -(int64_t)val;
	} else {
		if (val > (uint64_t)INT64_MAX)
			*out = INT64_MAX;
		else
			*out = (int64_t)val;
	}
	return (0);
}

static int
hwmon_ioft_scaled(uint64_t raw, int scale, int64_t *out)
{
	__uint128_t val;
	uint64_t res;

	val = ((__uint128_t)raw * (uint32_t)scale) >> 16;
	if (val > (uint64_t)INT64_MAX)
		res = INT64_MAX;
	else
		res = (uint64_t)val;
	*out = (int64_t)res;
	return (0);
}

static int
hwmon_read_sensor(struct apple_smc_hwmon_sensor *s, int64_t *out)
{
	uint32_t fval;
	uint64_t ioval;
	int error;

	switch (s->info.type_code) {
	case SMC_TYPE_FLT:
		if (s->info.size != sizeof(fval))
			return (EIO);
		fval = 0;
		error = apple_smc_read(s->smc, s->key, &fval, sizeof(fval));
		if (error != 0)
			return (error);
		return (hwmon_f32_scaled(fval, s->scale, out));
	case SMC_TYPE_IOFT:
		if (s->info.size != sizeof(ioval))
			return (EIO);
		ioval = 0;
		error = apple_smc_read(s->smc, s->key, &ioval,
		    sizeof(ioval));
		if (error != 0)
			return (error);
		return (hwmon_ioft_scaled(ioval, s->scale, out));
	default:
		return (EOPNOTSUPP);
	}
}

static int
hwmon_sysctl_value(SYSCTL_HANDLER_ARGS)
{
	struct apple_smc_hwmon_sensor *s = arg1;
	int64_t value;
	uint64_t tmp;
	int error;

	if (req->newptr != NULL)
		return (EPERM);
	error = hwmon_read_sensor(s, &value);
	if (error != 0)
		return (error);
	tmp = (uint64_t)value;
	return (SYSCTL_OUT(req, &tmp, sizeof(tmp)));
}

static struct sysctl_oid *
hwmon_add_group(struct apple_smc_hwmon_softc *sc, const char *node_name,
    const char *descr)
{
	struct sysctl_oid *oid;

	oid = SYSCTL_ADD_NODE(&sc->sysctl_ctx,
	    SYSCTL_CHILDREN(device_get_sysctl_tree(sc->dev)), OID_AUTO,
	    node_name, CTLFLAG_RD | CTLFLAG_MPSAFE, NULL, descr);
	return (oid);
}

static void
hwmon_add_value_sysctl(struct apple_smc_hwmon_softc *sc,
    struct sysctl_oid *group, struct apple_smc_hwmon_sensor *s,
    const char *descr)
{
	SYSCTL_ADD_PROC(&sc->sysctl_ctx, SYSCTL_CHILDREN(group), OID_AUTO,
	    s->attr_name, CTLTYPE_S64 | CTLFLAG_RD | CTLFLAG_MPSAFE,
	    s, 0, hwmon_sysctl_value, "Q", descr);
}

static void
hwmon_free_sensors(struct apple_smc_hwmon_softc *sc)
{
	struct apple_smc_hwmon_sensor *s, *next;

	for (s = sc->sensors; s != NULL; s = next) {
		next = s->next;
		free(s, M_DEVBUF);
	}
	sc->sensors = NULL;
	sc->nsensors = 0;
}

static void
hwmon_cleanup(struct apple_smc_hwmon_softc *sc)
{
	if (sc->sysctl_ctx_initialized) {
		sysctl_ctx_free(&sc->sysctl_ctx);
		sc->sysctl_ctx_initialized = false;
	}
	hwmon_free_sensors(sc);
}

static int
hwmon_add_simple(struct apple_smc_hwmon_softc *sc, phandle_t child,
    const char *node_name, int scale)
{
	struct apple_smc_hwmon_sensor *s;
	struct sysctl_oid *group;
	uint32_t key;
	char label[SMC_HWMON_MAX_LABEL];

	if (!hwmon_get_key(child, "apple,key-id", &key))
		return (0);
	if (!hwmon_copy_string(child, "label", label, sizeof(label)))
		label[0] = '\0';
	s = hwmon_new_sensor(sc, key, scale, "value", label);
	if (s == NULL)
		return (0);
	group = hwmon_add_group(sc, node_name, node_name);
	if (group == NULL)
		return (ENOMEM);
	if (label[0] != '\0')
		SYSCTL_ADD_STRING(&sc->sysctl_ctx, SYSCTL_CHILDREN(group),
		    OID_AUTO, "label", CTLFLAG_RD, s->label, 0,
		    "Sensor label");
	hwmon_add_value_sysctl(sc, group, s, "Scaled sensor value");
	return (0);
}

static int
hwmon_add_fan(struct apple_smc_hwmon_softc *sc, phandle_t child,
    const char *node_name)
{
	static const char *const opt_props[] = {
		"apple,fan-minimum",
		"apple,fan-maximum",
		"apple,fan-target",
		"apple,fan-mode",
	};
	static const char *const opt_attrs[] = {
		"minimum",
		"maximum",
		"target",
		NULL,
	};
	struct apple_smc_hwmon_sensor *sensor[4];
	uint32_t keys[4], now_key;
	struct sysctl_oid *group;
	struct apple_smc_key_info info;
	bool present[4];
	char label[SMC_HWMON_MAX_LABEL], fan_label[SMC_HWMON_MAX_LABEL];
	unsigned int i;

	if (!hwmon_get_key(child, "apple,key-id", &now_key))
		return (0);
	if (apple_smc_get_key_info(sc->smc, now_key, &info) != 0)
		return (0);
	if (!hwmon_copy_string(child, "label", label, sizeof(label)))
		label[0] = '\0';
	strlcpy(fan_label, label, sizeof(fan_label));

	for (i = 0; i < nitems(opt_props); i++) {
		present[i] = hwmon_get_key(child, opt_props[i], &keys[i]);
		if (present[i] &&
		    apple_smc_get_key_info(sc->smc, keys[i], &info) != 0)
			return (0);
	}

	group = hwmon_add_group(sc, node_name, node_name);
	if (group == NULL)
		return (ENOMEM);
	sensor[0] = hwmon_new_sensor(sc, now_key, 1, "input", fan_label);
	if (sensor[0] == NULL)
		return (EIO);
	if (fan_label[0] != '\0')
		SYSCTL_ADD_STRING(&sc->sysctl_ctx, SYSCTL_CHILDREN(group),
		    OID_AUTO, "label", CTLFLAG_RD, sensor[0]->label, 0,
		    "Fan label");
	hwmon_add_value_sysctl(sc, group, sensor[0], "Fan speed (RPM)");

	for (i = 0; i < 3; i++) {
		if (!present[i])
			continue;
		sensor[i + 1] = hwmon_new_sensor(sc, keys[i], 1,
		    opt_attrs[i], fan_label);
		if (sensor[i + 1] == NULL)
			continue;
		hwmon_add_value_sysctl(sc, group, sensor[i + 1],
		    "Fan speed limit/target (RPM)");
	}
	return (0);
}

static int
hwmon_probe(device_t dev)
{
	if (!ofw_bus_status_okay(dev))
		return (ENXIO);
	if (!ofw_bus_is_compatible(dev, "apple,smc-hwmon"))
		return (ENXIO);
	device_set_desc(dev, "Apple SMC hardware monitor sensors");
	return (BUS_PROBE_DEFAULT);
}

static int
hwmon_attach(device_t dev)
{
	struct apple_smc_hwmon_softc *sc;
	phandle_t node, child;
	char node_name[64], sysctl_name[64];
	bool is_fan;
	int scale, error;

	sc = device_get_softc(dev);
	sc->dev = dev;
	sc->smc = apple_smc_get_handle(device_get_parent(dev));
	if (sc->smc == NULL)
		return (ENXIO);
	sysctl_ctx_init(&sc->sysctl_ctx);
	sc->sysctl_ctx_initialized = true;

	node = ofw_bus_get_node(dev);
	for (child = OF_child(node); child > 0; child = OF_peer(child)) {
		if (!hwmon_copy_string(child, "name", node_name,
		    sizeof(node_name)))
			continue;
		is_fan = false;
		if (strncmp(node_name, "current-", 8) == 0) {
			scale = 1000;
		} else if (strncmp(node_name, "fan-", 4) == 0) {
			is_fan = true;
			scale = 1;
		} else if (strncmp(node_name, "power-", 6) == 0) {
			scale = 1000000;
		} else if (strncmp(node_name, "temperature-", 12) == 0) {
			scale = 1000;
		} else if (strncmp(node_name, "voltage-", 8) == 0) {
			scale = 1000;
		} else {
			continue;
		}
		hwmon_sanitize_name(node_name, sysctl_name,
		    sizeof(sysctl_name));
		if (is_fan)
			error = hwmon_add_fan(sc, child, sysctl_name);
		else
			error = hwmon_add_simple(sc, child, sysctl_name, scale);
		if (error != 0) {
			hwmon_cleanup(sc);
			return (error);
		}
	}
	if (sc->nsensors == 0) {
		device_printf(dev, "no supported SMC sensors found\n");
		hwmon_cleanup(sc);
		return (ENODEV);
	}
	device_printf(dev, "registered %d SMC sensor attribute(s)\n",
	    sc->nsensors);
	return (0);
}

static int
hwmon_detach(device_t dev)
{
	struct apple_smc_hwmon_softc *sc;

	sc = device_get_softc(dev);
	hwmon_cleanup(sc);
	return (0);
}

static device_method_t apple_smc_hwmon_methods[] = {
	/* Device interface */
	DEVMETHOD(device_probe, hwmon_probe),
	DEVMETHOD(device_attach, hwmon_attach),
	DEVMETHOD(device_detach, hwmon_detach),
	DEVMETHOD_END
};

static driver_t apple_smc_hwmon_driver = {
	"apple_smc_hwmon",
	apple_smc_hwmon_methods,
	sizeof(struct apple_smc_hwmon_softc),
};

DRIVER_MODULE(apple_smc_hwmon, apple_smc, apple_smc_hwmon_driver, 0, 0);
MODULE_DEPEND(apple_smc_hwmon, apple_smc, 1, 1, 1);
MODULE_VERSION(apple_smc_hwmon, 1);
