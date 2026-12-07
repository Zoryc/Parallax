# Stand-alone phone benchmark for the AI-depth models (see tools/ml/README.md).
#   ndk-build NDK_PROJECT_PATH=tools/ml/bench NDK_APPLICATION_MK=tools/ml/bench/jni/Application.mk
# (run from a path without spaces, e.g. a subst drive, as tools\build.ps1 does)
LOCAL_PATH := $(call my-dir)
ROOT := $(LOCAL_PATH)/../../../..

include $(CLEAR_VARS)
LOCAL_MODULE     := aibench
LOCAL_C_INCLUDES := $(ROOT)/common $(ROOT)/third_party/litert/include
LOCAL_SRC_FILES  := ../bench.cc ../../../../common/ml/litert_runtime.cc
LOCAL_LDLIBS     := -llog -ldl
include $(BUILD_EXECUTABLE)
