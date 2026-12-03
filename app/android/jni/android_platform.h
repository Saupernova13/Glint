#pragma once
// Glint on Android: paths and the one JNI bridge we need (the address dialog).
#include <android/native_activity.h>
#include <string>

namespace glint {
namespace android {

// Called once from android_main, before anything else touches the filesystem.
void set_app_paths(const char* internal_data_dir);

// <internal>/files - settings, log, media live under this.
std::string files_dir();

// "Android 14 (API 34)" style string for the log and the about box.
std::string os_description();

// Shows the platform text dialog (GlintActivity.promptText) and blocks until
// the user closes it. False when it could not be shown at all; when shown but
// cancelled, `out` is left unchanged and true is returned.
bool edit_text(ANativeActivity* activity, const char* title, const std::string& current, std::string& out);

}  // namespace android
}  // namespace glint
