# avd: the camera's main program (video, audio, fshare, ISP, day/night, motion, PTZ)
# Built with the MPP SDK of src/avd_libmpp (sources and staging), linked statically.

LIBMPP  ?= ../../avd_libmpp
MW      := $(LIBMPP)/softwinner/eyesee-mpp/middleware/sun8iw19p1
SP      := $(LIBMPP)/softwinner/eyesee-mpp/system/public
STAGING := $(LIBMPP)/_install
MPPLIB  := $(STAGING)/usr/lib/eyesee-mpp

CROSS_COMPILE ?= arm-openwrt-linux-muslgnueabi-
CC  := $(CROSS_COMPILE)gcc
CXX := $(CROSS_COMPILE)g++
STRIP := $(CROSS_COMPILE)strip

CFLAGS := -Os -pipe -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -Wall \
    -DAWCHIP=0x1817 -DMPPCFG_VI=1 -DMPPCFG_VENC=1 -DMPPCFG_AEC=1 -DMPPCFG_ANS=1 \
    -I$(STAGING)/usr/include \
    -I$(SP)/include -I$(SP)/include/utils -I$(SP)/include/kernel-headers \
    -I$(MW)/include -I$(MW)/include/utils -I$(MW)/include/media \
    -I$(MW)/media/include/utils -I$(MW)/media/include/component \
    -I$(MW)/media/LIBRARY/libisp/include -I$(MW)/media/LIBRARY/libisp/include/V4l2Camera \
    -I$(MW)/media/LIBRARY/libisp/isp_tuning -I$(MW)/media/LIBRARY/libcedarc/include

# Same static libraries as sample_virvi2venc (MPP linked statically)
STATIC_LIBS := aw_mpp media_utils cedarx_aencoder aacenc mp3enc adecoder vencoder venc_codec \
    venc_base MemAdapter VE cdc_base ISP isp_dev isp_ini iniparser isp_ae isp_af isp_afs \
    isp_awb isp_base isp_gtm isp_iso isp_math isp_md isp_pltm isp_rolloff cedarxstream ion Aec Ans

# Dynamic libraries of the camera (/home/qigan/lib, /usr/lib, /lib).
SHARED_LIBS := asound dl rt pthread m

LDFLAGS := -L$(MPPLIB) -L$(STAGING)/usr/lib -Wl,-rpath-link=$(STAGING)/usr/lib \
    -Wl,-Bstatic -Wl,--start-group $(addprefix -l,$(STATIC_LIBS)) -Wl,--end-group \
    -Wl,-Bdynamic $(addprefix -l,$(SHARED_LIBS)) -Wl,--wrap=printf

# NPU runtime (npu/README):
# y623-mainline https://github.com/k0tletki/y623-mainline netcore (0BSD)
# NVDLA firmware https://github.com/nvdla/sw (BSD-3)
NPU_OBJS := npu/netcore.o npu/nn.o npu/port.o $(patsubst %.c,%.o,$(wildcard npu/fw/*.c))
NPU_CFLAGS := -std=gnu11 -DDLA_2_CONFIG -include npu/compat.h -Inpu/inc -Inpu/fw/include -Inpu/fw -Wno-unused

OBJS := avd.o fshare.o log.o daynight.o json.o config.o motion.o track.o audio.o sound.o osd.o snapshot.o ai.o \
    $(NPU_OBJS)

all: avd

avd: $(OBJS)
	$(CXX) $(OBJS) $(LDFLAGS) -o $@
	$(STRIP) $@

%.o: %.c fshare.h
	$(CC) $(CFLAGS) -c -o $@ $<

npu/%.o: npu/%.c
	$(CC) $(CFLAGS) $(NPU_CFLAGS) -c -o $@ $<

clean:
	rm -f avd $(OBJS)

.PHONY: all clean
