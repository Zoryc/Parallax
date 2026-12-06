LOCAL_PATH := $(call my-dir)

# libpng 1.6.59, unmodified upstream sources (see README.android).
include $(CLEAR_VARS)

LOCAL_MODULE := libpng
LOCAL_SRC_FILES := png.c \
                   pngerror.c \
                   pngget.c \
                   pngmem.c \
                   pngpread.c \
                   pngread.c \
                   pngrio.c \
                   pngrtran.c \
                   pngrutil.c \
                   pngset.c \
                   pngtrans.c \
                   pngwio.c \
                   pngwrite.c \
                   pngwtran.c \
                   pngwutil.c

# NEON row filters and palette expansion (upstream default on ARM64; pngpriv.h turns
# them on when the compiler defines __ARM_NEON, so the sources must be built).
ifeq ($(TARGET_ARCH_ABI),arm64-v8a)
LOCAL_SRC_FILES += arm/arm_init.c \
                   arm/filter_neon_intrinsics.c \
                   arm/palette_neon_intrinsics.c
else
LOCAL_CFLAGS += -DPNG_ARM_NEON_OPT=0
endif

LOCAL_C_INCLUDES += $(LOCAL_PATH)
LOCAL_EXPORT_C_INCLUDES += $(LOCAL_PATH)
LOCAL_EXPORT_LDLIBS := -lz

include $(BUILD_STATIC_LIBRARY)
