APP_ABI := arm64-v8a
APP_PLATFORM := android-26
APP_STL := c++_static
APP_CPPFLAGS := -std=c++17 -O2 -fexceptions -frtti
APP_CONLYFLAGS := -O2
# The manifest is debuggable (for run-as); the code is still built optimised.
APP_OPTIM := release
