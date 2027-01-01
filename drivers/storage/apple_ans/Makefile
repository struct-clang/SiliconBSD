# apple_ans — Apple ANS2 NVMe platform controller (initial foundation)
KMOD=	apple_ans
SRCS=	apple_ans.c apple_ans.h
SRCS+=	device_if.h bus_if.h ofw_bus_if.h
CFLAGS+=	-I${.CURDIR}/../../soc/apple_pmgr
CFLAGS+=	-I${.CURDIR}/../../soc/apple_sart
CFLAGS+=	-I${.CURDIR}/../../soc/apple_mailbox
CFLAGS+=	-I${.CURDIR}/../../soc/apple_rtkit

.include <bsd.kmod.mk>
