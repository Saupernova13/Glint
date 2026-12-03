// Glint: H.264 decoder for Android, one file with the same interface as the
// Windows decoder.cpp (decoder.h). Video/avc through MediaCodec: the default
// (usually hardware) decoder, or the platform software decoder by name.
// Annex-B access units in, tightly packed NV12 or RGBA pictures out, so the
// rest of the pipeline (pacing, upload_yuv, screenshots) is unchanged.
//
// No FFmpeg on Android: colour conversion for Output::Rgba is a copy of the
// fixed-point kernel from decoder.cpp (yuv420_to_rgba).

#include "decoder.h"
#include "h264_util.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstring>

namespace glint {

namespace {

// MediaCodec colour layouts seen through the buffer API (no surface).
enum {
    kColorYuv420Planar = 0x11,        // I420: three planes
    kColorYuv420SemiPlanar = 0x10,    // NV12: Y then interleaved UV
    kColorYuv420Flexible = 0x7F420888 // modern codecs; buffer data is NV12
};

// Same fixed-point conversion as decoder.cpp's yuv420_to_rgba: BT.601 or
// BT.709, limited or full range, bilinear chroma, left-sited.
void yuv420_to_rgba_sw(const uint8_t* y, int ys, const uint8_t* u, int us, const uint8_t* v, int vs, bool nv12,
                       int w, int h, bool bt709, bool full, uint8_t* out)
{
    const double luma_gain = full ? 1.0 : 255.0 / 219.0;
    const double chroma_gain = full ? 1.0 : 255.0 / 224.0;
    const double rv = bt709 ? 1.5748 : 1.402, gu = bt709 ? 0.187324 : 0.344136;
    const double gv = bt709 ? 0.468124 : 0.714136, bu = bt709 ? 1.8556 : 1.772;
    const int32_t RV = (int32_t)(rv * chroma_gain * 65536.0 + 0.5);
    const int32_t GU = (int32_t)(gu * chroma_gain * 65536.0 + 0.5);
    const int32_t GV = (int32_t)(gv * chroma_gain * 65536.0 + 0.5);
    const int32_t BU = (int32_t)(bu * chroma_gain * 65536.0 + 0.5);
    const int32_t round = 1 << 18;
    const int y_off = full ? 0 : 16;
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;

    const int32_t YG = (int32_t)std::lround(luma_gain * 65536.0 * 8.0);
    const int32_t YB = -YG * y_off;

    std::vector<int32_t> urow((size_t)cw + 1), vrow((size_t)cw + 1);
    std::vector<int32_t> cr((size_t)w + 1), cg((size_t)w + 1), cb((size_t)w + 1);
    for (int row = 0; row < h; row++) {
        int k = row / 2;
        int other = (row & 1) ? std::min(k + 1, ch - 1) : std::max(k - 1, 0);
        const uint8_t* ua = u + (size_t)k * us;
        const uint8_t* ub = u + (size_t)other * us;
        if (nv12) {
            for (int i = 0; i < cw; i++) {
                urow[i] = 3 * ua[2 * i] + ub[2 * i];
                vrow[i] = 3 * ua[2 * i + 1] + ub[2 * i + 1];
            }
        } else {
            const uint8_t* va = v + (size_t)k * vs;
            const uint8_t* vb = v + (size_t)other * vs;
            for (int i = 0; i < cw; i++) {
                urow[i] = 3 * ua[i] + ub[i];
                vrow[i] = 3 * va[i] + vb[i];
            }
        }
        urow[cw] = urow[cw - 1];
        vrow[cw] = vrow[cw - 1];

        for (int i = 0; i < cw; i++) {
            int32_t du0 = urow[i] * 2 - 1024, dv0 = vrow[i] * 2 - 1024;
            int32_t du1 = urow[i] + urow[i + 1] - 1024, dv1 = vrow[i] + vrow[i + 1] - 1024;
            cr[2 * i] = RV * dv0 + round;
            cg[2 * i] = round - GU * du0 - GV * dv0;
            cb[2 * i] = BU * du0 + round;
            cr[2 * i + 1] = RV * dv1 + round;
            cg[2 * i + 1] = round - GU * du1 - GV * dv1;
            cb[2 * i + 1] = BU * du1 + round;
        }

        const uint8_t* yl = y + (size_t)row * ys;
        uint8_t* o = out + (size_t)row * w * 4;
        for (int x = 0; x < w; x++) {
            int32_t l = YG * (int32_t)yl[x] + YB;
            int32_t r = (l + cr[x]) >> 19, g = (l + cg[x]) >> 19, b = (l + cb[x]) >> 19;
            o[4 * x] = (uint8_t)std::min(255, std::max(0, r));
            o[4 * x + 1] = (uint8_t)std::min(255, std::max(0, g));
            o[4 * x + 2] = (uint8_t)std::min(255, std::max(0, b));
            o[4 * x + 3] = 255;
        }
    }
}

}  // namespace

// Any software Picture to tightly packed RGBA (decoder.h contract, normally
// implemented in decoder.cpp, which is not built on Android).
bool picture_to_rgba(const Picture& p, std::vector<uint8_t>& rgba)
{
    if (p.format == Picture::Format::Rgba) {
        rgba = p.data;
        return p.width > 0 && p.height > 0;
    }
    if (p.width <= 0 || p.height <= 0) return false;
    const int w = p.width, h = p.height;
    rgba.resize((size_t)w * h * 4);
    const uint8_t* y = p.data.data();
    const uint8_t* u = y + (size_t)w * h;
    if (p.format == Picture::Format::Nv12) {
        yuv420_to_rgba_sw(y, w, u, w, nullptr, 0, true, w, h, p.bt709, p.full_range, rgba.data());
    } else {   // I420, tightly packed: Y then U then V
        const uint8_t* v = u + (size_t)((w + 1) / 2) * ((h + 1) / 2);
        yuv420_to_rgba_sw(y, w, u, (w + 1) / 2, v, (w + 1) / 2, false, w, h, p.bt709, p.full_range, rgba.data());
    }
    return true;
}

struct H264Decoder::Impl {
    AMediaCodec* codec = nullptr;
    AMediaFormat* configure_fmt = nullptr;
    bool hw = true;                 // default (usually hardware) decoder
    bool started = false;
    bool waiting_csd = true;        // until the first SPS/PPS pair
    std::vector<uint8_t> csd0, csd1;
    std::string desc;

    // Output geometry, refreshed on each format change.
    int width = 0, height = 0;
    int raw_height = 0;             // before cropping: the plane height when slice-height is missing
    int stride = 0, slice = 0;
    int crop_l = 0, crop_t = 0, crop_r = 0, crop_b = 0;
    int color = kColorYuv420SemiPlanar;

    Output output = Output::Yuv;
    int last_w = 0, last_h = 0;
    bool hardware_active = false;
    int gpu_failures = 0;
    bool failed_logged = false;

    ~Impl() { close_codec(); }

    void close_codec()
    {
        if (codec) {
            AMediaCodec_stop(codec);
            AMediaCodec_delete(codec);
            codec = nullptr;
        }
        if (configure_fmt) {
            AMediaFormat_delete(configure_fmt);
            configure_fmt = nullptr;
        }
        started = false;
        waiting_csd = true;
        csd0.clear();
        csd1.clear();
        width = height = raw_height = stride = slice = 0;
        crop_l = crop_t = crop_r = crop_b = 0;
        hardware_active = false;
    }

    bool open(std::string& error, bool prefer_hw)
    {
        close_codec();
        hw = prefer_hw;
        if (prefer_hw) {
            codec = AMediaCodec_createDecoderByType("video/avc");
        } else {
            codec = AMediaCodec_createCodecByName("c2.android.avc.decoder");
            if (!codec) codec = AMediaCodec_createCodecByName("OMX.google.h264.decoder");
        }
        if (!codec) {
            if (prefer_hw) {
                error = "No H.264 decoder is available on this device.";
                return false;
            }
            codec = AMediaCodec_createDecoderByType("video/avc");   // no software decoder: take the default
            hw = true;
        }
        desc = hw ? "MediaCodec (default, usually hardware)"
                  : "MediaCodec (platform software decoder)";
        waiting_csd = true;
        return true;
    }

    // SPS and PPS out of an access unit, as Annex-B NALs with start codes:
    // what MediaCodec wants in csd-0 / csd-1.
    bool pull_csd(const uint8_t* data, size_t size)
    {
        bool have_sps = false, have_pps = false;
        for_each_nal(data, size, [&](int type, const uint8_t* nal, size_t len) {
            if (type == 7 && !have_sps) {
                csd0.clear();
                csd0.push_back(0); csd0.push_back(0); csd0.push_back(0); csd0.push_back(1);
                csd0.insert(csd0.end(), nal, nal + len);
                have_sps = true;
            } else if (type == 8 && !have_pps) {
                csd1.clear();
                csd1.push_back(0); csd1.push_back(0); csd1.push_back(0); csd1.push_back(1);
                csd1.insert(csd1.end(), nal, nal + len);
                have_pps = true;
            }
        });
        return have_sps && have_pps;
    }

    bool configure_and_start(const uint8_t* data, size_t size, std::string& error)
    {
        if (!pull_csd(data, size)) {
            error = "Waiting for a keyframe with SPS/PPS.";
            return false;
        }
        configure_fmt = AMediaFormat_new();
        AMediaFormat_setString(configure_fmt, "mime", "video/avc");
        AMediaFormat_setBuffer(configure_fmt, "csd-0", csd0.data(), csd0.size());
        AMediaFormat_setBuffer(configure_fmt, "csd-1", csd1.data(), csd1.size());
        // A live stream: ask for pictures as soon as they decode instead of
        // after the codec's reorder window (API 30 key; vendor keys for older
        // Qualcomm and Exynos decoders). Unknown keys are ignored.
        AMediaFormat_setInt32(configure_fmt, "low-latency", 1);
        AMediaFormat_setInt32(configure_fmt, "vendor.qti-ext-dec-low-latency.enable", 1);
        AMediaFormat_setInt32(configure_fmt, "vendor.low-latency.enable", 1);
        AMediaFormat_setInt32(configure_fmt, "priority", 0);   // realtime
        media_status_t st = AMediaCodec_configure(codec, configure_fmt, nullptr, nullptr, 0);
        if (st != AMEDIA_OK) {
            error = "MediaCodec could not configure the decoder (" + std::to_string((int)st) + ").";
            close_codec();
            return false;
        }
        st = AMediaCodec_start(codec);
        if (st != AMEDIA_OK) {
            error = "MediaCodec could not start the decoder (" + std::to_string((int)st) + ").";
            close_codec();
            return false;
        }
        started = true;
        waiting_csd = false;
        hardware_active = hw;
        return true;
    }

    void read_output_format()
    {
        AMediaFormat* fmt = AMediaCodec_getOutputFormat(codec);
        if (!fmt) return;
        int32_t v = 0;
        if (AMediaFormat_getInt32(fmt, "width", &v)) width = v;
        if (AMediaFormat_getInt32(fmt, "height", &v)) height = raw_height = v;
        if (AMediaFormat_getInt32(fmt, "stride", &v) && v > 0) stride = v;
        if (AMediaFormat_getInt32(fmt, "slice-height", &v) && v > 0) slice = v;
        if (AMediaFormat_getInt32(fmt, "crop-left", &v)) crop_l = v;
        if (AMediaFormat_getInt32(fmt, "crop-top", &v)) crop_t = v;
        if (AMediaFormat_getInt32(fmt, "crop-right", &v)) crop_r = v;
        if (AMediaFormat_getInt32(fmt, "crop-bottom", &v)) crop_b = v;
        if (AMediaFormat_getInt32(fmt, "color-format", &v)) color = v;
        AMediaFormat_delete(fmt);
        if (crop_r >= crop_l && crop_r > 0) width = crop_r - crop_l + 1;
        if (crop_b >= crop_t && crop_b > 0) height = crop_b - crop_t + 1;
        if (stride <= 0) stride = width;
        if (slice <= 0) slice = std::max(raw_height, height);   // the chroma plane follows the full coded height
    }

    // One access unit in (copy to the codec), everything currently decoded
    // out. MediaCodec presents the cropped picture; the chroma plane follows
    // the luma at slice-height rows (some codecs align that to 2K; try the
    // documented offset first, fall back to the aligned one).
    bool copy_frame(const uint8_t* buf, size_t cap, Picture& picture, std::string& error)
    {
        const int w = width, h = height;
        if (w <= 0 || h <= 0 || stride <= 0) {
            error = "The decoder reported no picture size.";
            return false;
        }
        const int ys = stride;
        const uint8_t* y = buf + (size_t)crop_t * ys + crop_l;
        const bool nv12 = color != kColorYuv420Planar;
        // The crop moves the chroma origin too: half the rows; NV12 keeps the
        // byte column (interleaved pairs), I420 halves it.
        size_t chroma_off = (size_t)slice * stride;
        const size_t chroma_crop = (size_t)(crop_t / 2) * (nv12 ? ys : ys / 2) + (size_t)(nv12 ? crop_l & ~1 : crop_l / 2);
        auto fits = [&](size_t off) {
            return off + chroma_crop + (size_t)(h / 2) * ys + w <= cap;
        };
        if (!fits(chroma_off)) {
            size_t aligned = (size_t)((slice + 2047) & ~2047) * stride;
            if (fits(aligned)) chroma_off = aligned;
        }
        if (!fits(chroma_off)) {
            error = "The decoder's buffer is smaller than the picture.";
            return false;
        }
        chroma_off += chroma_crop;

        picture.width = w;
        picture.height = h;
        picture.bt709 = h >= 720;
        picture.full_range = false;
        if (output == Output::Rgba) {
            picture.format = Picture::Format::Rgba;
            picture.data.resize((size_t)w * h * 4);
            if (nv12) {
                yuv420_to_rgba_sw(y, ys, buf + chroma_off, ys, nullptr, 0, true, w, h, picture.bt709,
                                 picture.full_range, picture.data.data());
            } else {
                const uint8_t* u = buf + chroma_off;
                const uint8_t* v = u + (size_t)(h / 2) * (stride / 2);
                yuv420_to_rgba_sw(y, ys, u, stride / 2, v, stride / 2, false, w, h, picture.bt709,
                                  picture.full_range, picture.data.data());
            }
        } else {
            picture.format = Picture::Format::Nv12;
            picture.data.resize((size_t)w * h * 3 / 2);
            uint8_t* dst = picture.data.data();
            for (int row = 0; row < h; row++)
                std::memcpy(dst + (size_t)row * w, y + (size_t)row * ys, w);
            uint8_t* dstc = dst + (size_t)w * h;
            if (nv12) {
                for (int row = 0; row < h / 2; row++)
                    std::memcpy(dstc + (size_t)row * w, buf + chroma_off + (size_t)row * ys, w);
            } else {
                const uint8_t* u = buf + chroma_off;
                const uint8_t* v = u + (size_t)(h / 2) * (stride / 2);
                for (int row = 0; row < h / 2; row++) {
                    uint8_t* dr = dstc + (size_t)row * w;
                    const uint8_t* ur = u + (size_t)row * (stride / 2);
                    const uint8_t* vr = v + (size_t)row * (stride / 2);
                    for (int x = 0; x < w / 2; x++) {
                        dr[2 * x] = ur[x];
                        dr[2 * x + 1] = vr[x];
                    }
                }
            }
        }
        last_w = w;
        last_h = h;
        return true;
    }

    // Contract (decoder.h, as on Windows): true when `picture` holds a new
    // picture; false with an empty error when the codec has nothing yet.
    bool decode(const uint8_t* data, size_t size, uint32_t pts, Picture& picture, std::string& error)
    {
        if (!codec) {
            // A failed configure closed it; counting this lets the App fall
            // back to the software decoder instead of stalling.
            error = "The decoder is not open.";
            if (hw) gpu_failures++;
            return false;
        }
        if (waiting_csd) {
            if (!pull_csd(data, size)) return false;   // not a keyframe yet: nothing to show, not an error
            if (!configure_and_start(data, size, error)) {
                if (hw) gpu_failures++;
                return false;
            }
        }

        // Hand the access unit to the codec. Dropping one would smear every
        // picture up to the next keyframe, so wait for a slot (draining
        // output meanwhile, which is what frees one) for up to ~100 ms.
        bool produced = false;
        bool queued = false;
        for (int attempt = 0; attempt < 50 && !queued; attempt++) {
            ssize_t ib = AMediaCodec_dequeueInputBuffer(codec, 2000);
            if (ib >= 0) {
                size_t cap = 0;
                uint8_t* buf = AMediaCodec_getInputBuffer(codec, (size_t)ib, &cap);
                if (!buf || size > cap) {
                    AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, 0, 0, 0);   // give the slot back empty
                    error = !buf ? "Could not get the decoder's input buffer."
                                 : "An access unit is larger than the decoder's input buffer.";
                    if (hw) gpu_failures++;
                    return false;
                }
                std::memcpy(buf, data, size);
                int64_t us = ((int64_t)pts * 1000000LL) / 90000LL;   // 90 kHz -> microseconds
                media_status_t st = AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, size, us, 0);
                if (st != AMEDIA_OK) {
                    error = "Could not queue the frame for decoding (" + std::to_string((int)st) + ").";
                    if (hw) gpu_failures++;
                    return false;
                }
                queued = true;
            } else if (ib == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                if (!drain_outputs(picture, produced, error)) return false;
            } else {
                error = "The decoder rejected its input queue (" + std::to_string((int)ib) + ").";
                if (hw) gpu_failures++;
                return false;
            }
        }
        if (!queued) {
            error = "The decoder stopped taking input.";
            if (hw) gpu_failures++;
            return false;
        }
        if (!drain_outputs(picture, produced, error)) return false;
        return produced;
    }

    // Everything decoded so far out of the codec; the newest lands in
    // `picture` (older ones are stale for a live view). False on a codec error.
    bool drain_outputs(Picture& picture, bool& produced, std::string& error)
    {
        for (;;) {
            AMediaCodecBufferInfo info{};
            ssize_t ob = AMediaCodec_dequeueOutputBuffer(codec, &info, 0);
            if (ob == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                read_output_format();
                continue;
            }
            if (ob == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (ob == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return true;
            if (ob < 0) {
                error = "The decoder reported a failure (" + std::to_string((int)ob) + ").";
                if (hw) gpu_failures++;
                return false;
            }
            size_t cap = 0;
            uint8_t* buf = AMediaCodec_getOutputBuffer(codec, (size_t)ob, &cap);
            if (buf && info.size <= 0) {   // a flag-only buffer: nothing to show
                AMediaCodec_releaseOutputBuffer(codec, (size_t)ob, false);
                continue;
            }
            bool ok = false;
            if (buf) ok = copy_frame(buf + info.offset, (size_t)info.size, picture, error);   // offset/size: the valid range
            else error = "Could not read the decoder's output buffer.";
            AMediaCodec_releaseOutputBuffer(codec, (size_t)ob, false);
            if (!ok) {
                if (hw) gpu_failures++;
                return false;
            }
            gpu_failures = 0;
            produced = true;
        }
    }
};

H264Decoder::H264Decoder() : impl_(new Impl) {}
H264Decoder::~H264Decoder() {}

bool H264Decoder::open(std::string& error, bool prefer_gpu)
{
    return impl_->open(error, prefer_gpu);
}

void H264Decoder::close()
{
    impl_->close_codec();
}

void H264Decoder::set_output(Output output)
{
    impl_->output = output;
}

bool H264Decoder::decode(const uint8_t* data, size_t size, uint32_t pts, Picture& picture,
                         std::string& error, const FrameTap&)
{
    return impl_->decode(data, size, pts, picture, error);
}

const std::string& H264Decoder::description() const
{
    return impl_->desc;
}

int H264Decoder::last_width() const { return impl_->last_w; }
int H264Decoder::last_height() const { return impl_->last_h; }
bool H264Decoder::hardware_active() const { return impl_->hardware_active; }
int H264Decoder::gpu_failures() const { return impl_->gpu_failures; }

}  // namespace glint
