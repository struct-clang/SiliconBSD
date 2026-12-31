# apple_smc — Apple SMC (System Management Controller) core
KMOD=	apple_smc
SRCS=	apple_smc.c apple_smc.h
SRCS+=	device_if.h bus_if.h ofw_bus_if.h
CFLAGS+=	-I${.CURDIR}/../apple_rtkit -I${.CURDIR}/../apple_mailbox
CFLAGS+=	-I${.CURDIR}/../apple_pmgr

.include <bsd.kmod.mk>
