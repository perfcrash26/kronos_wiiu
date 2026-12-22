# kronos_bench, see kronos_bench.c. Built by wiiu/build-bench.sh (Docker); outputs in wiiu/build/bench.
#   make linux CORE_A=<x86 core .a>   -> $(OUT)/kronos_bench_host                     (x86 reference)
#   make wiiu  CORE_A=<Wii U core .a> -> $(OUT)/kronos_bench.elf / .rpx / .wuhb       (wut)
# CONTENT=<dir>: bundled in the .wuhb as fs:/vol/content (runs.txt, config.txt, states/)
ROOT     := ../..
LRC      := $(ROOT)/yabause/src/libretro/libretro-common
OUT      ?= $(ROOT)/wiiu/build/bench
BUILD_ID ?= dev
NAME     ?= kronos_bench
INCLUDES := -I$(LRC)/include -I. -I../common -I../include -I../measure -I../sh2_ppc -I../sched
DEFS     := -DBENCH_BUILD=\"$(BUILD_ID)\" -DKR_MEASURE=1   # the bench needs the core built with the measurement
ifneq ($(BENCH_DIR),)
DEFS     += -DBENCH_DIR_DEFAULT=\"fs:/vol/external01/wiiu/$(BENCH_DIR)\"
endif

WUT_ROOT ?= /opt/devkitpro/wut
PPC_CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
PPC_CXX  := $(DEVKITPPC)/bin/powerpc-eabi-g++
PPC_ARCH := -mcpu=750 -meabi -mhard-float
PPC_CFLAGS := -O2 -g -Wall $(PPC_ARCH) -D__WIIU__ -D__WUT__ -D__wiiu__ -DWIIU -DMSB_FIRST \
              -ffunction-sections -fdata-sections -isystem $(WUT_ROOT)/include
BENCH_SRC := kronos_bench.c bench_opts.c bench_frontend.c bench_stats.c bench_replay.c bench_state.c bench_sys.c
WIIU_SRC := $(BENCH_SRC) bench_wiiu.c bench_prof.c ../common/audio_ax.c ../common/fsraw_wiiu.c \
            ../common/log_wiiu.c ../common/pads_wiiu.c ../common/codegen_wiiu.c

# GX2=1: the core has the GX2 renderer (wiiu/kronos.mk) on gxcore: GXCORE_A = its library (wiiu/build-core.sh builds it:
# gxcore_wiiu_m1.a with the run-time shader compiler, so CafeGLSL links too; gxcore_x86.a = the GL twin, EGL + GL)
CAFEGLSL ?= /opt/cafeglsl
GXCORE_A ?=
GX2_LIBS_LINUX := $(if $(filter 1,$(GX2)),$(GXCORE_A) -lEGL -lGL)
GX2_LIBS_WIIU  := $(if $(filter 1,$(GX2)),$(GXCORE_A) $(CAFEGLSL)/lib/libcafeglsl.a -lstdc++)

.PHONY: linux wiiu

linux:
	mkdir -p $(OUT)
	$(CC) -O2 -g -Wall $(DEFS) $(INCLUDES) $(BENCH_SRC) -Wl,--start-group $(CORE_A) -Wl,--end-group \
	    $(GX2_LIBS_LINUX) -lstdc++ -lm -lpthread -latomic -o $(OUT)/kronos_bench_host

wiiu:
	rm -rf $(OUT)/obj && mkdir -p $(OUT)/obj
	for f in $(WIIU_SRC); do \
	    $(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $$f -o $(OUT)/obj/$$(basename $${f%.c}).o || exit 1; done
	$(PPC_CXX) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(OUT)/$(NAME).map \
	    -Wl,--gc-sections -Wl,--wrap=__wut_fsa_read,--wrap=__wut_fsa_seek \
	    $(OUT)/obj/*.o -Wl,--start-group $(CORE_A) $(GX2_LIBS_WIIU) -Wl,--end-group -lwut -lm -o $(OUT)/$(NAME).elf
	elf2rpl $(OUT)/$(NAME).elf $(OUT)/$(NAME).rpx
	mkdir -p $(OUT)/art && python3 ../art/make_art.py $(OUT)/art $(BUILD_ID) "KRONOS BENCH"
	wuhbtool $(OUT)/$(NAME).rpx $(OUT)/$(NAME).wuhb --name="$(NAME) $(BUILD_ID)" --short-name="$(NAME)" \
	    --author="Kronos Wii U port" --icon=$(OUT)/art/icon.png --tv-image=$(OUT)/art/tv.png \
	    --drc-image=$(OUT)/art/drc.png $(if $(CONTENT),--content=$(CONTENT))
