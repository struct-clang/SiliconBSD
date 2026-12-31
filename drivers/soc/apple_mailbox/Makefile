# apple_mailbox — Apple ASC/M3 coprocessor mailbox
KMOD=	apple_mailbox
SRCS=	apple_mailbox.c apple_mailbox.h
SRCS+=	device_if.h bus_if.h ofw_bus_if.h
CFLAGS+=	-I${.CURDIR}/../apple_pmgr

.include <bsd.kmod.mk>
