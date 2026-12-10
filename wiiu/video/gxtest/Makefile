# gxtest (gxtest.c) on the two gx back-ends. Built by build.sh (Docker); outputs in $(OUT).
#   make gl    -> $(OUT)/gxtest_gl                (x86, desktop GL through EGL; image kronos-wiiu)
#   make wiiu  -> $(OUT)/gxtest.elf / .rpx / .wuhb (wut + CafeGLSL; image kronos-wiiu, CafeGLSL in /opt/cafeglsl)
GX       := ../gx
COMMON   := ../../common
OUT      ?= ../../build/gxtest
CAFEGLSL ?= /opt/cafeglsl
GX_SRC   := $(GX)/gx_common.c
INCLUDES := -I$(GX) -I$(COMMON)

WUT_ROOT ?= /opt/devkitpro/wut
PPC_CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
PPC_CXX  := $(DEVKITPPC)/bin/powerpc-eabi-g++
PPC_ARCH := -mcpu=750 -meabi -mhard-float
PPC_CFLAGS := -O2 -g -Wall $(PPC_ARCH) -D__WIIU__ -D__WUT__ -DWIIU -ffunction-sections -fdata-sections \
              -isystem $(WUT_ROOT)/include -I$(CAFEGLSL)/include
WIIU_SRC := gxtest.c $(GX_SRC) $(GX)/gx_gx2.c $(COMMON)/log_wiiu.c

.PHONY: gl wiiu

gl:
	mkdir -p $(OUT)
	$(CC) -O2 -g -Wall -DGX_BACKEND_GL $(INCLUDES) gxtest.c $(GX_SRC) $(GX)/gx_gl.c -lEGL -lGL -lm -o $(OUT)/gxtest_gl

wiiu:
	rm -rf $(OUT)/obj && mkdir -p $(OUT)/obj
	for f in $(WIIU_SRC); do \
	    $(PPC_CC) $(PPC_CFLAGS) -DGX_BACKEND_GX2 $(INCLUDES) -c $$f -o $(OUT)/obj/$$(basename $${f%.c}).o || exit 1; done
	$(PPC_CXX) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(OUT)/gxtest.map \
	    -Wl,--gc-sections $(OUT)/obj/*.o $(CAFEGLSL)/lib/libcafeglsl.a -lwut -lstdc++ -lm -o $(OUT)/gxtest.elf
	elf2rpl $(OUT)/gxtest.elf $(OUT)/gxtest.rpx
	wuhbtool $(OUT)/gxtest.rpx $(OUT)/gxtest.wuhb --name="Kronos gxtest" --short-name="gxtest" \
	    --author="Kronos Wii U port"
