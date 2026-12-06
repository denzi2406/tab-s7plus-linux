# msm_drv_video.so, built natively on the tablet (gcc, libva headers).
# Try it without installing: LIBVA_DRIVERS_PATH=$PWD LIBVA_DRIVER_NAME=msm vainfo
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -Wno-unused-parameter -fPIC -fvisibility=hidden
CFLAGS += $(shell pkg-config --cflags libva)

SRCS = msm_drv_video.c h264.c hevc.c v4l2dec.c

msm_drv_video.so: $(SRCS) bits.h h264.h hevc.h v4l2dec.h
	$(CC) $(CFLAGS) -shared -Wl,-z,defs -o $@ $(SRCS) -lpthread

clean:
	rm -f msm_drv_video.so

.PHONY: clean
