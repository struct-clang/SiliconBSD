# apple_sart — Apple SART DMA address filter
KMOD=	apple_sart
SRCS=	apple_sart.c apple_sart.h
SRCS+=	device_if.h bus_if.h ofw_bus_if.h
CFLAGS+=	-I${.CURDIR}/../apple_pmgr

.include <bsd.kmod.mk>
