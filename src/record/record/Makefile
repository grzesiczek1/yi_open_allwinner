# record: recordings on the SD card; config.c and json.c from avd (AVDSRC)
# HOST=1: build for the PC (tests with the fshare writer of avd)

AVDSRC ?= ../../avd_main/avd
CPUFLAGS := -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard
CFLAGS := -Os -pipe $(CPUFLAGS) -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I$(AVDSRC)
LDFLAGS := -lpthread -lrt

OBJS := record.o fsread.o mp4mux.o config.o json.o

all: record

record: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@
	$(STRIP) $@

config.o: $(AVDSRC)/config.c
	$(CC) $(CFLAGS) -c -o $@ $<

json.o: $(AVDSRC)/json.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.c fsread.h mp4mux.h $(AVDSRC)/fshare.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f record $(OBJS)
