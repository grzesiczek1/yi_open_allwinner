# talkd: speaker (socket, FIFO, HTTP); config.c and json.c from src/avd, alsa from the src/libmpp staging
CROSS_COMPILE ?= arm-openwrt-linux-muslgnueabi-
CC := $(CROSS_COMPILE)gcc
STRIP := $(CROSS_COMPILE)strip
STAGING ?= ../../avd_libmpp/_install
AVDSRC := ../../avd_main/avd

CFLAGS := -Os -pipe -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -Wall -I$(STAGING)/usr/include -I$(AVDSRC)
# libasound del firmware (/lib); libaw_aacdec.so caricata con dlopen
LDFLAGS := -L$(STAGING)/usr/lib -lasound -ldl -lpthread -lrt -lm

OBJS := talkd.o out.o decode.o config.o json.o

all: talkd

talkd: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@
	$(STRIP) $@

config.o: $(AVDSRC)/config.c
	$(CC) $(CFLAGS) -c -o $@ $<
json.o: $(AVDSRC)/json.c
	$(CC) $(CFLAGS) -c -o $@ $<
%.o: %.c talkd.h decode.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f talkd $(OBJS)
