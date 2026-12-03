#pragma once
// Glint on Android: paths and the one JNI bridge we need (the address dialog).
#include <android/looper.h>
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

// The main loop's looper, woken when the dialog answers; nullptr when the
// activity ends. Also forgets a dialog left open by the previous activity.
void set_looper(ALooper* looper);

// Opens the platform text dialog (GlintActivity.promptText) and returns at
// once; false when it could not be opened or one is already open. The answer
// comes later through take_text_result.
bool request_text(ANativeActivity* activity, const char* title, const std::string& current);

// The dialog's answer, once: true with the text after the user confirmed,
// false while it is open, after Cancel, or when there was no dialog.
bool take_text_result(std::string& out);

}  // namespace android
}  // namespace glint
