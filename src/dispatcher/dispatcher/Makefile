# dispatcher: message router (settings in system.json); config.c and json.c from src/avd
CROSS_COMPILE ?= arm-openwrt-linux-muslgnueabi-
AVDSRC := ../../avd_main/avd

CFLAGS := -Os -pipe -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I$(AVDSRC)
LDFLAGS := -lpthread -lrt

OBJS := dispatcher.o ipc.o util.o conf.o settings.o worker.o ptz.o config.o json.o

all: dispatcher

dispatcher: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@
	$(STRIP) $@

config.o: $(AVDSRC)/config.c
	$(CC) $(CFLAGS) -c -o $@ $<

json.o: $(AVDSRC)/json.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.c dispatcher.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f dispatcher $(OBJS)
