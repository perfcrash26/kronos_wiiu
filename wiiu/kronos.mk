# Wii U port of Kronos: included from yabause/src/libretro/Makefile.common when NULLVID=1 or platform=wiiu.
#
# NULLVID=1 builds the core without OpenGL and without a renderer (the emulation only, video calls go to
# wiiu/video/vid_null.c). The Wii U build is always NULLVID; an x86 NULLVID build is the reference its memory and
# audio hashes are compared with.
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
SOURCES_C += $(WIIU_DIR)/video/vid_null.c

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
