APP_STL      := c++_shared
APP_CPPFLAGS += -std=c++11 -fexceptions -frtti
# 16 KB page size support (devices with 16 KB memory pages). NDK r28+ already
# links this way by default; kept explicit so the alignment of our own libraries
# does not depend on the NDK default. Check with tools/check_16kb.py.
APP_LDFLAGS  += -Wl,-z,max-page-size=16384
APP_SUPPORT_FLEXIBLE_PAGE_SIZES := true
