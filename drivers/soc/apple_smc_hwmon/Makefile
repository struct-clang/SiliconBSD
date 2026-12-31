# apple_smc_hwmon — Apple SMC hardware-monitor sensor cell
KMOD=	apple_smc_hwmon
SRCS=	apple_smc_hwmon.c
SRCS+=	device_if.h bus_if.h ofw_bus_if.h
CFLAGS+=	-I${.CURDIR}/../apple_smc

.include <bsd.kmod.mk>
