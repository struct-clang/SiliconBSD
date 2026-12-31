# apple_dart — Apple DART DMA address filter / IOMMU foundation
KMOD=	apple_dart
SRCS=	apple_dart.c apple_dart.h
SRCS+=	device_if.h bus_if.h ofw_bus_if.h
CFLAGS+=	-I${.CURDIR}/../apple_pmgr

.include <bsd.kmod.mk>
