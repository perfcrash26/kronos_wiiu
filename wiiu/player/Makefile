# Kronos Wii U player, see player.c and README.md. Built by wiiu/build-player.sh (Docker, image kronos-wiiu) after
# wiiu/build-core.sh wiiu GX2=1; outputs in wiiu/build/player.
#   make wiiu CORE_A=<Wii U core .a> [BUILD_ID=<tag>]   -> $(OUT)/kronos_player.{elf,rpx,wuhb}
#   make release CORE_A=<core .a built with KR_RELEASE=1>    the same with KR_RELEASE=1
# Two builds: diag (the default, "Exp3 diag": logging, the measurement built in but off) and release (KR_RELEASE=1,
# "Exp3": no logging at all, no measurement; its core is built with KR_RELEASE=1 as well, wiiu/kronos.mk).
# The launcher's title note reads "<RELEASE> <commit>".
# The tile and short name are "Kronos <RELEASE>" (Kronos Exp3, Kronos Exp3 diag: both fit on one card, as Azahar's); a test kit (BUILD_ID given) shows only BUILD_ID, its file name (krilp). The licence
# texts (wiiu/make-notices.sh: COPYING.txt, THIRD-PARTY-NOTICES.txt) go into the .wuhb's content folder, from $(OUT)/content.
ROOT     := ../..
LRC      := $(ROOT)/yabause/src/libretro/libretro-common
OUT      ?= $(ROOT)/wiiu/build/player
BUILD_ID ?=
TILE      = $(if $(strip $(BUILD_ID)),$(strip $(BUILD_ID)),Kronos $(RELEASE))
SHORT     = $(TILE)
NAME     ?= kronos_player
INCLUDES := -I$(LRC)/include -I. -I../common -I../include -I../sh2_ppc -I../sched -I../video
COMMIT   ?= unknown
KR_RELEASE ?= 0
ifeq ($(KR_RELEASE),1)
RELEASE  ?= Exp3
LOG_SRC  :=
else
RELEASE  ?= Exp3 diag
LOG_SRC  := ../common/log_wiiu.c
endif
KR_MEASURE := $(if $(filter 1,$(KR_RELEASE)),0,1)
DEFS     := -DPLAYER_BUILD=\"$(BUILD_ID)\" -DPLAYER_COMMIT=\"$(COMMIT)\" -DPLAYER_RELEASE='"$(RELEASE)"' \
            -DKR_RELEASE=$(KR_RELEASE) -DKR_MEASURE=$(KR_MEASURE)

WUT_ROOT ?= /opt/devkitpro/wut
PPC_CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
PPC_CXX  := $(DEVKITPPC)/bin/powerpc-eabi-g++
PPC_ARCH := -mcpu=750 -meabi -mhard-float
PPC_CFLAGS := -O2 -g -Wall $(PPC_ARCH) -D__WIIU__ -D__WUT__ -D__wiiu__ -DWIIU -DMSB_FIRST \
              -ffunction-sections -fdata-sections -isystem $(WUT_ROOT)/include
SRC := player.c player_menu.c splash.c load_screen.c cart_db.c ui/ui.c ../common/audio_ax.c ../common/fsraw_wiiu.c $(LOG_SRC) \
       ../common/pads_wiiu.c ../common/codegen_wiiu.c

# the core is built with the GX2 renderer (GX2=1) on gxcore: GXCORE_A = its library (wiiu/build-core.sh). The diag
# build's gxcore has the run-time shader compiler (CafeGLSL links in); the release build's has not: offline .gsh only.
CAFEGLSL ?= /opt/cafeglsl
GXCORE_A ?=
GX_LIBS  := $(GXCORE_A) $(if $(filter 1,$(KR_RELEASE)),,$(CAFEGLSL)/lib/libcafeglsl.a)

.PHONY: wiiu release

release:
	$(MAKE) wiiu KR_RELEASE=1

wiiu:
	rm -rf $(OUT)/obj && mkdir -p $(OUT)/obj
	for f in $(SRC); do \
	    $(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $$f -o $(OUT)/obj/$$(basename $${f%.c}).o || exit 1; done
	$(PPC_CXX) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(OUT)/$(NAME).map \
	    -Wl,--gc-sections -Wl,--wrap=__wut_fsa_read,--wrap=__wut_fsa_seek \
	    $(OUT)/obj/*.o -Wl,--start-group $(CORE_A) $(GX_LIBS) -lstdc++ -Wl,--end-group -lwut -lm \
	    -o $(OUT)/$(NAME).elf
	elf2rpl $(OUT)/$(NAME).elf $(OUT)/$(NAME).rpx
	mkdir -p $(OUT)/art && python3 ../art/make_art.py $(OUT)/art "$(BUILD_ID)" "$(RELEASE)"
	rm -rf $(OUT)/content && sh ../make-notices.sh $(OUT)/content
	wuhbtool $(OUT)/$(NAME).rpx $(OUT)/$(NAME).wuhb --name="$(TILE)" --short-name="$(SHORT)" \
	    --author="Kronos Wii U port" --icon=$(OUT)/art/icon.png --tv-image=$(OUT)/art/tv.png \
	    --drc-image=$(OUT)/art/drc.png --content=$(OUT)/content
