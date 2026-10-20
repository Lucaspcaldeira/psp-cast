TARGET = pspcast
OBJS = plugin.o usbdrv.o

BUILD_PRX = 1
PRX_EXPORTS = exports.exp

USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1

INCDIR = ../common
CFLAGS = -O2 -G0 -Wall
ASFLAGS = $(CFLAGS)
LDFLAGS = -nostartfiles

LIBS = -lpspsystemctrl_kernel -lpsppower_driver -lpspusbbus_driver -lpspusb_driver -lpspdmac -lpspdisplay_driver -lpspctrl_driver

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
