// Glint on Android: filesystem roots and the JNI dialog bridge.

#include "android_platform.h"

#include <jni.h>
#include <sys/system_properties.h>

#include <cstring>
#include <mutex>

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

namespace {
std::mutex g_text_m;
bool g_text_open = false;       // a dialog is showing
bool g_text_ready = false;      // an answer is waiting for take_text_result
std::string g_text;
ALooper* g_looper = nullptr;   // under g_text_m
}  // namespace

void set_looper(ALooper* looper)
{
    // A new activity (or none): a dialog left open by the last one will never
    // answer this one, so it no longer blocks the next request.
    std::lock_guard<std::mutex> lock(g_text_m);
    g_looper = looper;
    g_text_open = false;
    g_text_ready = false;
    g_text.clear();
}

bool request_text(ANativeActivity* activity, const char* title, const std::string& current)
{
    if (!activity || !activity->vm || !activity->clazz) return false;
    {
        std::lock_guard<std::mutex> lock(g_text_m);
        if (g_text_open) return false;   // one at a time (a double tap)
        g_text_open = true;
        g_text_ready = false;
    }
    JavaVM* vm = activity->vm;
    JNIEnv* env = nullptr;
    bool attached_here = false;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) env = nullptr;
        else attached_here = true;
    }
    bool shown = false;
    if (env) {
        jstring jtitle = env->NewStringUTF(title ? title : "");
        jstring jcurrent = env->NewStringUTF(current.c_str());
        jclass cls = env->GetObjectClass(activity->clazz);
        jmethodID mid = cls ? env->GetMethodID(cls, "promptText", "(Ljava/lang/String;Ljava/lang/String;)V") : nullptr;
        if (mid && jtitle && jcurrent) {
            env->CallVoidMethod(activity->clazz, mid, jtitle, jcurrent);
            shown = !env->ExceptionCheck();
        }
        if (env->ExceptionCheck()) {
            env->ExceptionDescribe();   // to logcat
            env->ExceptionClear();
        }
        if (cls) env->DeleteLocalRef(cls);
        if (jtitle) env->DeleteLocalRef(jtitle);
        if (jcurrent) env->DeleteLocalRef(jcurrent);
        if (attached_here) vm->DetachCurrentThread();
    }
    if (!shown) {
        std::lock_guard<std::mutex> lock(g_text_m);
        g_text_open = false;
    }
    return shown;
}

bool take_text_result(std::string& out)
{
    std::lock_guard<std::mutex> lock(g_text_m);
    if (!g_text_ready) return false;
    g_text_ready = false;
    out = g_text;
    return true;
}

}  // namespace android
}  // namespace glint

// GlintActivity.nativeTextResult, on the UI thread: null means cancelled.
extern "C" JNIEXPORT void JNICALL
Java_za_co_raavivi_glint_GlintActivity_nativeTextResult(JNIEnv* env, jclass, jstring text)
{
    using namespace glint::android;
    {
        std::lock_guard<std::mutex> lock(g_text_m);
        g_text_open = false;
        g_text.clear();
        if (text) {
            const char* s = env->GetStringUTFChars(text, nullptr);
            if (s) {
                g_text = s;
                env->ReleaseStringUTFChars(text, s);
            }
            g_text_ready = true;
        }
        if (g_looper) ALooper_wake(g_looper);   // under the lock: set_looper(nullptr) may run on exit
    }
}
