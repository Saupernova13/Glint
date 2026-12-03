// Glint on Android: stands in for media.cpp, recorder.cpp and player.cpp,
// which need FFmpeg and are not part of the Android build (the core viewer
// decodes through MediaCodec and needs none of them). The headers keep their
// shape (app.cpp and main.cpp compile unchanged); the bodies are honest
// no-ops that report "not available" instead of pretending to work.

#include "media.h"
#include "player.h"
#include "recorder.h"
#include "glint/payload_client.h"
#include "android_platform.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstring>

namespace glint {

namespace {

std::string android_media_dir()
{
    return android::files_dir() + "/media";
}

bool make_media_dir(const std::string& dir)
{
    std::string cur;
    size_t pos = 0;
    while (pos <= dir.size()) {
        size_t next = dir.find('/', pos);
        std::string part = dir.substr(0, next == std::string::npos ? dir.size() : next);
        if (!part.empty()) mkdir(part.c_str(), 0700);
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    struct stat st;
    return stat(dir.c_str(), &st) == 0 && (st.st_mode & S_IFDIR);
}

}  // namespace

std::string default_media_dir()
{
    std::string dir = android_media_dir();
    make_media_dir(dir);
    return dir;
}

bool load_image_rgba(const std::string&, std::vector<uint8_t>&, int&, int&, std::string& error)
{
    error = "Pictures cannot be opened in this build.";
    return false;
}

bool save_screenshot(const std::string&, const std::vector<uint8_t>&, int, int, std::string&, std::string& error)
{
    error = "Screenshots are not available in this build.";
    return false;
}

std::vector<GalleryItem> list_gallery(const std::string&)
{
    return {};
}

class FolderWatch::Impl {};
FolderWatch::FolderWatch() : impl_(new Impl) {}
FolderWatch::~FolderWatch() {}
void FolderWatch::watch(const std::string&) {}
bool FolderWatch::changed() { return false; }

bool delete_gallery_file(const std::string&, std::string& error)
{
    error = "Not available in this build.";
    return false;
}

bool export_copy(const std::string&, const std::string&, std::string&, std::string& error)
{
    error = "Not available in this build.";
    return false;
}

bool open_with_default_app(const std::string&)
{
    return false;
}

// --- MediaPlayer -------------------------------------------------------------

struct MediaPlayer::Impl {};
MediaPlayer::MediaPlayer() : impl_(new Impl) {}
MediaPlayer::~MediaPlayer() {}

bool MediaPlayer::open(const std::string&, std::string& error)
{
    error = "The viewer is not available in this build.";
    return false;
}

void MediaPlayer::close() {}
void MediaPlayer::play() {}
void MediaPlayer::pause() {}
bool MediaPlayer::playing() const { return false; }
bool MediaPlayer::ended() const { return true; }
void MediaPlayer::seek(double) {}
void MediaPlayer::set_volume(float volume) { volume_ = volume; }
float MediaPlayer::volume() const { return volume_; }
double MediaPlayer::duration() const { return 0.0; }
double MediaPlayer::position() const { return 0.0; }
bool MediaPlayer::has_audio() const { return false; }
int MediaPlayer::width() const { return 0; }
int MediaPlayer::height() const { return 0; }
bool MediaPlayer::take_frame(Picture&) { return false; }

// --- LocalRecorder -----------------------------------------------------------

const char* recorder_state_name(RecorderInfo::State state)
{
    switch (state) {
        case RecorderInfo::State::Idle: return "Idle";
        case RecorderInfo::State::Armed: return "Armed";
        case RecorderInfo::State::Recording: return "Recording";
        case RecorderInfo::State::Finalizing: return "Saving";
        case RecorderInfo::State::Failed: return "Failed";
    }
    return "";
}

struct LocalRecorder::Impl {};
LocalRecorder::LocalRecorder() : impl_(new Impl) {}
LocalRecorder::~LocalRecorder() {}

bool LocalRecorder::start(const std::string&, const StreamConfig&, bool, int, std::string& error)
{
    error = "Recording is not available in this build.";
    return false;
}

void LocalRecorder::stop(const std::string&) {}
void LocalRecorder::wait() {}
void LocalRecorder::push_video(const uint8_t*, size_t, uint32_t, Clock::time_point) {}
void LocalRecorder::push_audio(const float*, size_t, int, Clock::time_point) {}
RecorderInfo LocalRecorder::info() const { return RecorderInfo(); }
RecorderInfo::State LocalRecorder::state() const { return RecorderInfo::State::Idle; }

}  // namespace glint
