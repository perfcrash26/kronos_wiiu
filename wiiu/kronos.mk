# Wii U port of Kronos: included from yabause/src/libretro/Makefile.common when NULLVID=1 or platform=wiiu.
#
# NULLVID=1 builds the core without OpenGL and without a renderer (the emulation only, video calls go to
# wiiu/video/vid_null.c). The Wii U build is always NULLVID; an x86 NULLVID build is the reference its memory and
# audio hashes are compared with. GX2=1 (with NULLVID, or on the Wii U) puts the GX2 renderer in place of
# vid_null.c: wiiu/build-core.sh <target> GX2=1, then wiiu/build-bench.sh <target> GX2=1.
#
# STRICT_FP=1 (both builds): IEEE arithmetic without fast-math or fused multiply-add, so x86 and the Wii U compute
# the same results bit for bit (as in the Yabause Wii U port).

WIIU_DIR := $(CORE_DIR)/../../../wiiu

# no OpenGL: drop the renderer, the GL loader and the GL context code
# (filter-out patterns take one %, so match substrings)
kronos_drop = $(foreach f,$(2),$(if $(strip $(foreach d,$(1),$(findstring $(d),$(f)))),,$(f)))
NULLVID_DROP := /core/video/opengl/ /glsm/glsm.c /glsym/rglgen.c /glsym/glsym_gl.c /glsym/glsym_es3.c /glsym_private.c
SOURCES_C := $(call kronos_drop,$(NULLVID_DROP),$(SOURCES_C))
SOURCES_CXX := $(call kronos_drop,$(NULLVID_DROP),$(SOURCES_CXX))
FLAGS += -DKRONOS_NULLVID
INCLUDE_DIRS := $(WIIU_DIR)/include $(INCLUDE_DIRS)
SOURCES_C += $(SOURCE_DIR)/core/video/opengl/common/src/vidshared.c
# the measurement (wiiu/measure): the emulation-thread time ledger (krledger.h, krl_on), the event counters
# (krprobe.h, krp_on), the guest profiler (krprof.h, krprof_on), the graphics census (krcensus.h, krc_on), all off
# unless the frontend turns them on.
# KR_MEASURE=1 (the default: kronos_bench, the x86 tools, the "diag" player) builds them in; KR_MEASURE=0 leaves them
# out: their hooks compile to nothing, krl_on / krp_on / krprof_on are the constant 0, generated code has no profile
# stores. KR_RELEASE=1 (the release player, wiiu/player/Makefile) sets KR_MEASURE=0.
ifeq ($(KR_RELEASE),1)
	KR_MEASURE := 0
endif
KR_MEASURE ?= 1
FLAGS += -DKR_MEASURE=$(KR_MEASURE)
INCLUDE_DIRS += $(WIIU_DIR)/measure
ifeq ($(KR_MEASURE),1)
	SOURCES_C += $(WIIU_DIR)/measure/krledger.c $(WIIU_DIR)/measure/krprobe.c $(WIIU_DIR)/measure/krprof.c \
		     $(WIIU_DIR)/measure/krcensus.c $(WIIU_DIR)/measure/krreplay.c $(WIIU_DIR)/measure/krflow.c \
		     $(WIIU_DIR)/measure/krlock.c $(WIIU_DIR)/measure/krplay.c $(WIIU_DIR)/measure/krwhy.c \
		     $(WIIU_DIR)/measure/krprog.c
endif
# the port's additions to the core (wiiu/include/krhooks.h): SCU DMA fast path, sound-map entries, state extras
SOURCES_C += $(WIIU_DIR)/core/scu_dma.c $(WIIU_DIR)/core/scsp_map.c $(WIIU_DIR)/core/scsp_pos.c $(WIIU_DIR)/core/state_extra.c
ifeq ($(GX2),1)
	# GX2=1: the GX2 renderer: vid_gx2.c replaces vid_null.c with the same
	# emulation-side behaviour plus the recorded stream (vdp_rec.c) and the render thread (gxr_replay.c)
	FLAGS += -DKRONOS_GX2
	INCLUDE_DIRS += $(WIIU_DIR)/video
	SOURCES_C += $(WIIU_DIR)/video/vid_gx2.c $(WIIU_DIR)/video/vdp_rec.c $(WIIU_DIR)/video/gxr_replay.c \
		     $(WIIU_DIR)/video/gxr_vdp2.c $(WIIU_DIR)/video/gxr_vdp1.c $(WIIU_DIR)/video/gxr_gpu.c \
		     $(WIIU_DIR)/video/gxr_present.c $(WIIU_DIR)/video/gxr_shaders.c
	# the GPU layer is gxcore (wiiu/gxcore: gxlab branch lib at wiiu/gxcore.pin): its headers here; its library is
	# built by its own CMake (wiiu/build-core.sh: GX2 on the Wii U, the desktop GL twin on x86) and linked by the
	# frontends. GXCORE_DIR = its copy (/src/wiiu/gxcore in build-core.sh) or a checkout (mounted at /gxcore).
	GXCORE_DIR ?= /gxcore
	INCLUDE_DIRS += $(GXCORE_DIR)/lib/include
	ifeq ($(platform),wiiu)
		# the shipped programs: offline .gsh (wiiu/video/shaders/build-gsh.sh)
		FLAGS += -DGXC_BACKEND_GX2=1 -DGXC_WIIU=1
		SOURCES_C += $(WIIU_DIR)/video/gxr_gsh.c
	else
		# the .so links gxcore's GL twin (GXCORE_LIB, wiiu/build/gxcore_x86.a from build-core.sh)
		FLAGS += -DGXC_BACKEND_GL=1
		LDFLAGS += $(GXCORE_LIB) -lEGL -lGL
	endif
else
	SOURCES_C += $(WIIU_DIR)/video/vid_null.c
endif

# the SH-2 block cache core (id 10, option kronos_sh2core=10; 11 tests its stop path) next to Kronos's interpreter (8, the default)
SH2PPC_DIR := $(WIIU_DIR)/sh2_ppc
FLAGS += -DKRONOS_SH2BLK
INCLUDE_DIRS += $(SH2PPC_DIR)
SOURCES_C += $(SH2PPC_DIR)/krblk.c $(SH2PPC_DIR)/krblk_pool.c $(SH2PPC_DIR)/krblk_revive.c $(SH2PPC_DIR)/krblk_notify.c
SOURCES_C += $(SH2PPC_DIR)/krloop.c $(SH2PPC_DIR)/krhot.c
# the PowerPC recompiler on the block cache (ids 12 and 13); on x86 its code runs in krppc_sim.c
FLAGS += -DKRONOS_SH2PPC
SOURCES_C += $(SH2PPC_DIR)/krppc.c $(SH2PPC_DIR)/krppc_mem.c $(SH2PPC_DIR)/krppc_ops.c $(SH2PPC_DIR)/krppc_branch.c $(SH2PPC_DIR)/krppc_poll.c
SOURCES_C += $(SH2PPC_DIR)/krppc_host_wiiu.c $(SH2PPC_DIR)/krppc_host_sim.c $(SH2PPC_DIR)/krppc_selftest.c
SOURCES_C += $(SH2PPC_DIR)/krppc_kind.c $(SH2PPC_DIR)/krppc_sim.c $(SH2PPC_DIR)/krppc_meas.c
# KRPPC_REGCHECK=1 (test builds only): the scratch-register checker of the recompiler (krppc_reg.h)
ifeq ($(KRPPC_REGCHECK),1)
	FLAGS += -DKRPPC_REGCHECK=1
	SOURCES_C += $(SH2PPC_DIR)/krppc_regcheck.c
endif
# the span scheduler (wiiu/sched, kr_sched 1 and 2; any SH-2 core): the two SH-2s run in quanta, not in lockstep
FLAGS += -DKRONOS_SCHED
INCLUDE_DIRS += $(WIIU_DIR)/sched
SOURCES_C += $(WIIU_DIR)/sched/krsched.c

# KRPPC_LAYOUT_STRESS=1: a test build with the recompiler's entry-stub table placed across a 16-bit split boundary
ifeq ($(KRPPC_LAYOUT_STRESS),1)
	FLAGS += -DKRPPC_LAYOUT_STRESS
endif

ifeq ($(STRICT_FP),1)
	FLAGS := $(filter-out -ffast-math,$(FLAGS)) -ffp-contract=off
endif

ifeq ($(platform),wiiu)
	# rthreads.c (pthreads, no Wii U branch) is only used by thr-rthreads.c, which is not built either
	SOURCES_C := $(call kronos_drop,/ctrl/threads/thr- /linux/pthread_barrier.c /rthreads/rthreads.c,$(SOURCES_C))
	SOURCES_C += $(WIIU_DIR)/core/thr-wiiu.c $(WIIU_DIR)/core/compat-wiiu.c
	# file_path.c needs string_to_lower; stdstring.c is only in the HAVE_CDROM list
	ifneq ($(HAVE_CDROM),1)
		SOURCES_C += $(LIBRETRO_COMM_DIR)/string/stdstring.c
	endif
endif
