# lockrun FILE COMMAND...: runs COMMAND holding the lock of system.json (config_lock of src/avd)
CROSS_COMPILE ?= arm-openwrt-linux-muslgnueabi-
CC := $(CROSS_COMPILE)gcc
STRIP := $(CROSS_COMPILE)strip
AVDSRC := ../../avd_main/avd

CFLAGS := -Os -Wall -Wextra -Wno-missing-field-initializers -I$(AVDSRC)
LDFLAGS := -lm

OBJS := lockrun.o config.o json.o

all: lockrun

lockrun: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@
	$(STRIP) $@

config.o: $(AVDSRC)/config.c
	$(CC) $(CFLAGS) -c -o $@ $<
json.o: $(AVDSRC)/json.c
	$(CC) $(CFLAGS) -c -o $@ $<
%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f lockrun $(OBJS)

.PHONY: all clean
