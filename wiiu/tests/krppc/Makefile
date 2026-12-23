# krppcu, the krppc unit tests (README.md). x86: generated code in the PowerPC simulator; run in Docker
# through wiiu/tools/krppc-unit.sh, or here inside image kronos-wiiu:
#   make -C wiiu/tests/krppc          -> $(OUT)/krppc_unit   (builds the x86 core archive first if needed)
# The core archive is Kronos's libretro core (NULLVID, the measurement on, the sources' own objects), CORE_A=<.a> to
# link another one. The core makefile has no header dependencies: the recompiler's objects older than one of its headers
# are dropped here (core), after another header change in the core: make core-clean.
ROOT  := ../../..
Y     := $(ROOT)/yabause/src
W     := $(ROOT)/wiiu
OUT   ?= $(W)/build/krppc
BUILD_ID ?= dev
# MEASURE=0: the release configuration (KR_MEASURE=0, no register checker) in a tree of its own (the objects sit next to
# the sources; krppc-unit.sh release)
MEASURE ?= 1
CORE_MK := platform=unix NULLVID=1 HAVE_CDROM=1 KR_MEASURE=$(MEASURE) STATIC_LINKING=1 KRPPC_REGCHECK=$(MEASURE) TARGET=kronos_libretro_krppcu.a
CORE_A ?= $(Y)/libretro/kronos_libretro_krppcu.a

INC := -I. -Igtest_shim -I$(W)/sh2_ppc -I$(W)/include -I$(W)/measure -I$(W)/sched -I$(Y) -I$(Y)/ctrl/include \
       -I$(Y)/sys/sh2/include -I$(Y)/sys/memory/include -I$(Y)/sys/bios/include -I$(Y)/sys/scu/include \
       -I$(Y)/sys/smpc/include -I$(Y)/sys/scsp/include -I$(Y)/sys/vdp1/include -I$(Y)/sys/vdp2/include \
       -I$(Y)/core/osd/include -I$(Y)/utils/include -I$(Y)/core/m68k -I$(Y)/ctrl/threads \
       -I$(Y)/core/sh2/sh2_kronos/include -I$(Y)/core/peripheral/common -I$(Y)/libretro/libretro-common/include
DEFS := -DKRONOS_NULLVID -DKRONOS_SH2BLK -DKRONOS_SH2PPC -DKRONOS_SCHED -DKR_MEASURE=$(MEASURE) -D__LIBRETRO__ \
        -DHAVE_STDINT_H=1 -DHAVE_C99_VARIADIC_MACROS=1 -DUSE_CACHE=1 -DKRPPCU_BUILD=\"$(BUILD_ID)\"
CFLAGS ?= -O2 -g
# x86: the scratch-register checker (krppc_reg.h) is in the core and reported by the runner
ifeq ($(MEASURE),1)
CFLAGS += -DKRPPC_REGCHECK=1
endif
WARN := -Wall -Wno-unused-function
# the upstream per-opcode tests (U2); test.cpp there is not a test file
UPSTREAM := $(filter-out %/test.cpp,$(wildcard $(Y)/port/linux/test/*_test.cpp))
SRC_C   := krppcu_run.c krppcu_env.c krppcu_words.c krppcu_loop.c krppcu_x86.c $(sort $(wildcard case_*.c))
SRC_C   += krppcu_gen.c krppcu_play.c krppcu_progs.c krppcu_logs.c krppcu_game.c krppcu_turns.c
# x86: the probes the game replay listens to (krppcu_game.c)
WRAPS   := -Wl,--wrap=krp_mem -Wl,--wrap=krp_dispatch -Wl,--wrap=krp_enter -Wl,--wrap=krp_block -Wl,--wrap=krp_int_raise -Wl,--wrap=krp_int_take
# D1 (case_dsp.c): the SCU DSP's DMA goes to the case's own bus while a trial runs (both runners)
DSPWRAPS := -Wl,--wrap=DMAMappedMemoryReadLong -Wl,--wrap=DMAMappedMemoryWriteLong -Wl,--wrap=DMAMappedMemoryWriteWord
WRAPS   += $(DSPWRAPS)
SRC_CXX := $(sort $(wildcard case_*.cpp))
OBJ := $(patsubst %.c,$(OUT)/obj/%.o,$(SRC_C)) $(patsubst %.cpp,$(OUT)/obj/%.o,$(SRC_CXX)) \
       $(patsubst $(Y)/port/linux/test/%.cpp,$(OUT)/obj/upstream/%.o,$(UPSTREAM))
# the SH-2 disassembler (the repro listings of krppcu_gen.c; the core archive leaves it out)
OBJ += $(OUT)/obj/sh2d.o
.DEFAULT_GOAL := all
# the logs of the own programs (wiiu/tools/krppc-play-record.sh), linked in by krppcu_logs.c: one line per file for it
PLAY := $(sort $(wildcard play/*.krpl))
INC += -I$(OUT)
$(OUT)/obj/krppcu_logs.o $(OUT)/wiiu/obj/krppcu_logs.o: $(OUT)/play_logs.inc $(PLAY)
$(OUT)/play_logs.inc: FORCE
	@mkdir -p $(dir $@)
	@for f in $(PLAY); do echo "LOG($$(basename $$f .krpl))"; done > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
FORCE:

.PHONY: all core core-clean clean lint
all: lint $(OUT)/krppc_unit $(OUT)/krppc_unit_nolink

# source rules of the recompiler (SR only through krppc_sr.h)
lint:
	@sh $(W)/tools/krppc-lint.sh

core:
	@for h in $(W)/sh2_ppc/*.h; do find $(W)/sh2_ppc -name '*.c.o' ! -newer $$h -delete; done
	cd $(Y)/libretro && { [ -f ../core/m68k/musashi/m68kops.c ] || $(MAKE) CC=gcc platform=unix generate-files; } && \
	    $(MAKE) $(CORE_MK)

core-clean:
	$(MAKE) -C $(Y)/libretro $(CORE_MK) clean; rm -f $(CORE_A)

$(OUT)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(WARN) -MMD -MP $(DEFS) $(INC) -c $< -o $@

$(OUT)/obj/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CFLAGS) $(WARN) -MMD -MP $(DEFS) $(INC) -c $< -o $@

$(OUT)/obj/upstream/%.o: $(Y)/port/linux/test/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CFLAGS) -w $(DEFS) $(INC) -include gtest/gtest.h -c $< -o $@

$(OUT)/obj/sh2d.o: $(Y)/sys/sh2/src/sh2d.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w $(DEFS) $(INC) -c $< -o $@

$(OUT)/krppc_unit: core $(OBJ)
	$(CXX) -o $@ $(OBJ) -Wl,--wrap=YuiMsg $(WRAPS) -Wl,--start-group $(CORE_A) -Wl,--end-group -lm -lpthread -latomic

# the same with krppc_link a no-op (linking off, as -DKRPPC_LINK=0)
$(OUT)/krppc_unit_nolink: core $(OBJ) $(OUT)/obj/krppcu_nolink.o
	$(CXX) -o $@ $(OBJ) $(OUT)/obj/krppcu_nolink.o -Wl,--wrap=YuiMsg $(WRAPS) -Wl,--wrap=krppc_link -Wl,--start-group $(CORE_A) \
	    -Wl,--end-group -lm -lpthread -latomic


# ---- H15: coverage of the recompiler's own sources (wiiu/tools/krppc-coverage.sh) ----
#   make cov   -> $(OUT)/cov/krppc_unit_cov: the runner with these files compiled by gcc --coverage -O0 and linked
# before the core archive (whose copies then stay out). The simulator and the Wii U host file are not measured.
COV_SRC := krppc krppc_branch krppc_poll krppc_meas krppc_mem krppc_ops krppc_kind krppc_host_sim krppc_selftest krblk krblk_pool krblk_revive krblk_notify krloop krhot
COV_OBJ := $(patsubst %,$(OUT)/cov/%.o,$(COV_SRC))
.PHONY: cov
cov: $(OUT)/cov/krppc_unit_cov
$(OUT)/cov/%.o: $(W)/sh2_ppc/%.c
	@mkdir -p $(dir $@)
	$(CC) -O0 -g --coverage -w -MMD $(if $(filter 1,$(MEASURE)),-DKRPPC_REGCHECK=1) $(DEFS) $(INC) -c $< -o $@
$(OUT)/cov/krppc_unit_cov: core $(OBJ) $(COV_OBJ)
	$(CXX) --coverage -o $@ $(OBJ) $(COV_OBJ) -Wl,--wrap=YuiMsg $(WRAPS) -Wl,--start-group $(CORE_A) -Wl,--end-group -lm -lpthread -latomic


# ---- H7: the Wii U runner (krppcu_wiiu.c): the same cases, generated code run natively ----
#   make wiiu CORE_A_WIIU=<core .a, platform=wiiu>   -> $(OUT)/wiiu/krppcu.rpx / .wuhb (krppc-unit.sh wiiu builds both)
# The core is the platform=wiiu archive (big-endian, wut, the measurement on), built in its own tree: its objects sit
# next to the sources, as the x86 core's do.
WUT_ROOT ?= /opt/devkitpro/wut
CORE_A_WIIU ?=
LABEL ?= $(BUILD_ID)
# test kit: tile = its file name (krsru); dev = krppcu
TNAME  = $(if $(filter-out dev,$(strip $(LABEL))),$(strip $(LABEL)),krppcu)
WOUT := $(OUT)/wiiu
PPC_CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
PPC_CXX  := $(DEVKITPPC)/bin/powerpc-eabi-g++
PPC_ARCH := -mcpu=750 -meabi -mhard-float
PPC_DEFS := -D__WIIU__ -D__WUT__ -D__wut__ -D__wiiu__ -DWIIU -DWORDS_BIGENDIAN -DMSB_FIRST -D__ppc__
PPC_FLAGS := -O2 -g $(PPC_ARCH) $(PPC_DEFS) -ffunction-sections -fdata-sections -isystem $(WUT_ROOT)/include
WSRC_C := $(filter-out krppcu_x86.c krppcu_game.c,$(SRC_C)) krppcu_wiiu.c
WOBJ := $(patsubst %.c,$(WOUT)/obj/%.o,$(WSRC_C)) $(patsubst %.cpp,$(WOUT)/obj/%.o,$(SRC_CXX)) \
        $(patsubst $(Y)/port/linux/test/%.cpp,$(WOUT)/obj/upstream/%.o,$(UPSTREAM)) $(WOUT)/obj/sh2d.o \
        $(WOUT)/obj/codegen_wiiu.o

.PHONY: wiiu
wiiu: $(WOUT)/krppcu.wuhb

$(WOUT)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(PPC_CC) $(PPC_FLAGS) $(WARN) -MMD -MP $(DEFS) $(INC) -c $< -o $@

$(WOUT)/obj/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(PPC_CXX) $(PPC_FLAGS) $(WARN) -MMD -MP $(DEFS) $(INC) -c $< -o $@

$(WOUT)/obj/upstream/%.o: $(Y)/port/linux/test/%.cpp
	@mkdir -p $(dir $@)
	$(PPC_CXX) $(PPC_FLAGS) -w $(DEFS) $(INC) -include gtest/gtest.h -c $< -o $@

$(WOUT)/obj/sh2d.o: $(Y)/sys/sh2/src/sh2d.c
	@mkdir -p $(dir $@)
	$(PPC_CC) $(PPC_FLAGS) -w $(DEFS) $(INC) -c $< -o $@

$(WOUT)/obj/codegen_wiiu.o: $(W)/common/codegen_wiiu.c
	@mkdir -p $(dir $@)
	$(PPC_CC) $(PPC_FLAGS) $(WARN) $(INC) -I$(W)/common -c $< -o $@

$(WOUT)/obj/krppcu_wiiu.o: INC += -I$(W)/common

$(WOUT)/krppcu.wuhb: $(WOBJ) $(CORE_A_WIIU)
	@test -n "$(CORE_A_WIIU)" || { echo "CORE_A_WIIU=<the platform=wiiu core archive>"; exit 1; }
	$(PPC_CXX) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(WOUT)/krppcu.map \
	    -Wl,--gc-sections -Wl,--wrap=YuiMsg $(DSPWRAPS) $(WOBJ) -Wl,--start-group $(CORE_A_WIIU) -Wl,--end-group -lstdc++ -lwut -lm \
	    -o $(WOUT)/krppcu.elf
	elf2rpl $(WOUT)/krppcu.elf $(WOUT)/krppcu.rpx
	mkdir -p $(WOUT)/art && python3 $(W)/art/make_art.py $(WOUT)/art "$(LABEL)" "KRPPCU"
	wuhbtool $(WOUT)/krppcu.rpx $@ --name="$(TNAME)" --short-name="$(TNAME)" --author="Kronos Wii U port" \
	    --icon=$(WOUT)/art/icon.png --tv-image=$(WOUT)/art/tv.png --drc-image=$(WOUT)/art/drc.png

clean:
	rm -rf $(OUT)

-include $(OBJ:.o=.d) $(COV_OBJ:.o=.d) $(OUT)/obj/krppcu_nolink.d $(WOBJ:.o=.d)
