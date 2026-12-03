// Glint on Android: filesystem roots and the JNI dialog bridge.

#include "android_platform.h"

#include <jni.h>
#include <sys/system_properties.h>

#include <cstring>

namespace glint {
namespace android {

namespace {
std::string g_files_dir;
}

void set_app_paths(const char* internal_data_dir)
{
    if (internal_data_dir && *internal_data_dir) g_files_dir = internal_data_dir;
}

std::string files_dir()
{
    return g_files_dir.empty() ? std::string(".") : g_files_dir;
}

std::string os_description()
{
    char release[PROP_VALUE_MAX] = {0};
    char sdk[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.build.version.release", release);
    __system_property_get("ro.build.version.sdk", sdk);
    if (!release[0]) return "Android (unknown version)";
    if (!sdk[0]) return std::string("Android ") + release;
    return std::string("Android ") + release + " (API " + sdk + ")";
}

bool edit_text(ANativeActivity* activity, const char* title, const std::string& current, std::string& out)
{
    if (!activity || !activity->vm || !activity->clazz) return false;
    JNIEnv* env = nullptr;
    JavaVM* vm = activity->vm;
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return false;

    bool shown = false;
    jstring jtitle = env->NewStringUTF(title ? title : "");
    jstring jcurrent = env->NewStringUTF(current.c_str());
    if (jtitle && jcurrent) {
        jclass cls = env->GetObjectClass(activity->clazz);
        jmethodID mid = cls ? env->GetMethodID(cls, "promptText",
                                               "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;")
                             : nullptr;
        if (mid) {
            jstring jres = (jstring)env->CallObjectMethod(activity->clazz, mid, jtitle, jcurrent);
            shown = true;
            if (env->ExceptionCheck()) {
                env->ExceptionClear();   // the dialog could not be built; treat as not shown
                shown = false;
            } else if (jres) {
                const char* s = env->GetStringUTFChars(jres, nullptr);
                if (s) {
                    if (*s) out = s;   // empty means cancelled or cleared
                    env->ReleaseStringUTFChars(jres, s);
                }
                env->DeleteLocalRef(jres);
            }
        }
        if (cls) env->DeleteLocalRef(cls);
    }
    if (jtitle) env->DeleteLocalRef(jtitle);
    if (jcurrent) env->DeleteLocalRef(jcurrent);
    vm->DetachCurrentThread();
    return shown;
}

}  // namespace android
}  // namespace glint
