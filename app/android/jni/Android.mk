LOCAL_PATH := $(call my-dir)

# Static curl built for arm64 by build_android.ps1 (HTTP only, no TLS).
include $(CLEAR_VARS)
LOCAL_MODULE := curl-prebuilt
LOCAL_EXPORT_C_INCLUDES := $(LOCAL_PATH)/../../deps/android/arm64-v8a/include
LOCAL_SRC_FILES := $(LOCAL_PATH)/../../deps/android/arm64-v8a/lib/libcurl.a
include $(PREBUILT_STATIC_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE := glint
LOCAL_C_INCLUDES := \
    $(LOCAL_PATH) \
    $(LOCAL_PATH)/../../include \
    $(LOCAL_PATH)/../../src \
    $(LOCAL_PATH)/../../src/core \
    $(LOCAL_PATH)/../../src/media \
    $(LOCAL_PATH)/../../vendor/imgui \
    $(LOCAL_PATH)/../../vendor/imgui/backends
LOCAL_SRC_FILES := \
    android_platform.cpp \
    decoder_android.cpp \
    media_stub.cpp \
    ../../src/main.cpp \
    ../../src/core/payload_client.cpp \
    ../../src/core/app.cpp \
    ../../src/core/settings.cpp \
    ../../src/core/log.cpp \
    ../../src/media/audio.cpp \
    ../../vendor/imgui/imgui.cpp \
    ../../vendor/imgui/imgui_draw.cpp \
    ../../vendor/imgui/imgui_tables.cpp \
    ../../vendor/imgui/imgui_widgets.cpp \
    ../../vendor/imgui/backends/imgui_impl_vulkan.cpp
LOCAL_STATIC_LIBRARIES := android_native_app_glue curl-prebuilt
LOCAL_LDLIBS := -lvulkan -llog -landroid -laaudio -lmediandk -lz
include $(BUILD_SHARED_LIBRARY)

$(call import-module,android/native_app_glue)
