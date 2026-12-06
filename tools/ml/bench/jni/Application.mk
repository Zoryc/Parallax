APP_ABI      := arm64-v8a
APP_PLATFORM := android-26
APP_STL      := c++_shared
APP_OPTIM    := release
APP_CPPFLAGS += -std=c++11 -fexceptions -frtti -O2
APP_LDFLAGS  += -Wl,-z,max-page-size=16384
