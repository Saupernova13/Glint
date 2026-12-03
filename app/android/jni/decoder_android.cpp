// Glint: H.264 decoder for Android, one file with the same interface as the
// Windows decoder.cpp (decoder.h). Video/avc through MediaCodec: the default
// (usually hardware) decoder, or the platform software decoder by name.
// Annex-B access units in, tightly packed NV12 or RGBA pictures out, so the
// rest of the pipeline (pacing, upload_yuv, screenshots) is unchanged.
//
// Output buffers are read in byte-buffer mode. Where the planes sit in them
// differs by decoder (I420 or NV12, NV21, padded strides, plane offsets), so
// the layout comes from the "image-data" description MediaCodec publishes
// with the output format (what MediaCodec.getOutputImage uses), and only
// without one from the colour format, stride and slice height.
//
// No FFmpeg on Android: colour conversion for Output::Rgba is a copy of the
// fixed-point kernel from decoder.cpp (yuv420_to_rgba).

#include "decoder.h"
#include "h264_util.h"
#include "log.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace glint {

namespace {

// MediaCodecInfo.CodecCapabilities colour formats seen in byte-buffer mode.
enum : int32_t {
    kColorYuv420Planar = 19,                      // I420
    kColorYuv420PackedPlanar = 20,                // I420
    kColorYuv420SemiPlanar = 21,                  // NV12
    kColorYuv420PackedSemiPlanar = 39,            // NV12
    kColorTiYuv420PackedSemiPlanar = 0x7F000100,  // NV12
    kColorQcomYuv420SemiPlanar = 0x7FA30C00,      // NV12
    kColorQcomYuv420SemiPlanar32m = 0x7FA30C04,   // NV12, stride aligned to 128, rows to 32
    kColorYuv420Flexible = 0x7F420888,            // any 4:2:0 layout: "image-data" says which
};

// The "image-data" entry of a decoder's output format: MediaImage2 from
// frameworks/native/headers/media_plugin/media/hardware/VideoAPI.h (packed).
#pragma pack(push, 1)
struct MediaImage2Data {
    uint32_t type;   // 1: YUV
    uint32_t num_planes;
    uint32_t width;
    uint32_t height;
    uint32_t bit_depth;
    uint32_t bit_depth_allocated;
    struct Plane {
        uint32_t offset;   // first sample, in bytes from the start of the buffer
        int32_t col_inc;   // bytes from one sample to the next in a row
        int32_t row_inc;   // bytes from one row to the next
        uint32_t horiz_subsampling;
        uint32_t vert_subsampling;
    } plane[4];
};
#pragma pack(pop)
static_assert(sizeof(MediaImage2Data) == 104, "MediaImage2 is 104 bytes");

// Where the planes of an output buffer are, before cropping.
struct PlaneLayout {
    size_t y = 0, u = 0, v = 0;   // first sample of each plane
    int y_row = 0;                // bytes between luma rows
    int c_row = 0;                // bytes between chroma rows
    int c_col = 1;                // bytes between chroma samples: 1 planar, 2 interleaved
    const char* source = "none";
};

bool is_planar_format(int32_t color)
{
    return color == kColorYuv420Planar || color == kColorYuv420PackedPlanar;
}

bool is_semiplanar_format(int32_t color)
{
    return color == kColorYuv420SemiPlanar || color == kColorYuv420PackedSemiPlanar ||
           color == kColorTiYuv420PackedSemiPlanar || color == kColorQcomYuv420SemiPlanar ||
           color == kColorQcomYuv420SemiPlanar32m;
}

// A usable 8-bit 4:2:0 description, or false.
// Bit reader over a NAL unit's payload (emulation-prevention bytes dropped).
struct SpsBits {
    std::vector<uint8_t> d;
    size_t pos = 0;
    bool bad = false;
    SpsBits(const uint8_t* p, size_t n)
    {
        for (size_t i = 0; i < n; i++) {
            if (i >= 2 && p[i] == 3 && p[i - 1] == 0 && p[i - 2] == 0) continue;
            d.push_back(p[i]);
        }
    }
    uint32_t u(int bits)
    {
        uint32_t v = 0;
        for (int i = 0; i < bits; i++) {
            if (pos >= d.size() * 8) {
                bad = true;
                return 0;
            }
            v = v << 1 | ((d[pos / 8] >> (7 - pos % 8)) & 1);
            pos++;
        }
        return v;
    }
    uint32_t ue()
    {
        int zeros = 0;
        while (!bad && u(1) == 0 && zeros < 32) zeros++;
        return zeros ? ((1u << zeros) - 1 + u(zeros)) : 0;
    }
    int32_t se()
    {
        uint32_t k = ue();
        return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
    }
};

// The displayed picture size from an SPS NAL unit (header byte included):
// coded macroblocks minus the frame cropping (H.264 7.3.2.1.1, 7.4.2.1.1).
bool sps_picture_size(const uint8_t* nal, size_t len, int& width, int& height)
{
    if (len < 4 || (nal[0] & 0x1f) != 7) return false;
    SpsBits s(nal + 1, len - 1);
    uint32_t profile = s.u(8);
    s.u(16);   // constraint flags, level
    s.ue();    // seq_parameter_set_id
    uint32_t chroma_format = 1;
    bool separate_planes = false;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 ||
        profile == 135) {
        chroma_format = s.ue();
        if (chroma_format == 3) separate_planes = s.u(1) != 0;
        s.ue();   // bit_depth_luma_minus8
        s.ue();   // bit_depth_chroma_minus8
        s.u(1);   // qpprime_y_zero_transform_bypass_flag
        if (s.u(1)) {   // seq_scaling_matrix_present_flag: skip the lists
            int lists = chroma_format != 3 ? 8 : 12;
            for (int i = 0; i < lists && !s.bad; i++) {
                if (!s.u(1)) continue;
                int size = i < 6 ? 16 : 64, last = 8, next = 8;
                for (int j = 0; j < size && !s.bad; j++) {
                    if (next != 0) next = (last + s.se() + 256) % 256;
                    last = next == 0 ? last : next;
                }
            }
        }
    }
    s.ue();   // log2_max_frame_num_minus4
    uint32_t poc_type = s.ue();
    if (poc_type == 0) {
        s.ue();
    } else if (poc_type == 1) {
        s.u(1);
        s.se();
        s.se();
        uint32_t cycle = s.ue();
        for (uint32_t i = 0; i < cycle && i < 256 && !s.bad; i++) s.se();
    }
    s.ue();   // max_num_ref_frames
    s.u(1);   // gaps_in_frame_num_value_allowed_flag
    uint32_t mbs_w = s.ue() + 1;
    uint32_t map_units_h = s.ue() + 1;
    bool frame_mbs_only = s.u(1) != 0;
    if (!frame_mbs_only) s.u(1);   // mb_adaptive_frame_field_flag
    s.u(1);                        // direct_8x8_inference_flag
    uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    if (s.u(1)) {
        crop_l = s.ue();
        crop_r = s.ue();
        crop_t = s.ue();
        crop_b = s.ue();
    }
    if (s.bad || mbs_w > 1024 || map_units_h > 1024) return false;
    uint32_t chroma_type = separate_planes ? 0 : chroma_format;
    uint32_t unit_x = chroma_type == 1 || chroma_type == 2 ? 2 : 1;
    uint32_t unit_y = (chroma_type == 1 ? 2 : 1) * (frame_mbs_only ? 1 : 2);
    int64_t w = (int64_t)mbs_w * 16 - (int64_t)unit_x * (crop_l + crop_r);
    int64_t h = (int64_t)map_units_h * 16 * (frame_mbs_only ? 1 : 2) - (int64_t)unit_y * (crop_t + crop_b);
    if (w <= 0 || h <= 0) return false;
    width = (int)w;
    height = (int)h;
    return true;
}

bool layout_from_image_data(const MediaImage2Data& img, PlaneLayout& out)
{
    if (img.type != 1 || img.num_planes != 3) return false;
    if (img.bit_depth_allocated != 0 && img.bit_depth_allocated != 8) return false;
    const MediaImage2Data::Plane y = img.plane[0];
    const MediaImage2Data::Plane u = img.plane[1];
    const MediaImage2Data::Plane v = img.plane[2];
    if (y.col_inc != 1 || y.row_inc <= 0) return false;
    if (u.col_inc != v.col_inc || (u.col_inc != 1 && u.col_inc != 2)) return false;
    if (u.row_inc <= 0 || u.row_inc != v.row_inc) return false;
    if (u.horiz_subsampling != 2 || u.vert_subsampling != 2 || v.horiz_subsampling != 2 || v.vert_subsampling != 2)
        return false;
    out.y = y.offset;
    out.u = u.offset;
    out.v = v.offset;
    out.y_row = y.row_inc;
    out.c_row = u.row_inc;
    out.c_col = u.col_inc;
    out.source = "image-data";
    return true;
}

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
        yuv420_to_rgba_sw(y, w, u, 2 * ((w + 1) / 2), nullptr, 0, true, w, h, p.bt709, p.full_range, rgba.data());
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

    // Output geometry and layout, refreshed on each format change.
    bool have_format = false;
    int width = 0, height = 0;      // the picture, after cropping
    int crop_l = 0, crop_t = 0;
    int32_t color = 0;
    int32_t color_range = 0;        // MediaFormat COLOR_RANGE_*: 1 full, 2 limited, 0 unknown
    int32_t color_standard = 0;     // MediaFormat COLOR_STANDARD_*: 1 BT.709, 2/4 BT.601, 6 BT.2020
    PlaneLayout layout;
    std::vector<uint8_t> nv12;      // tight NV12 before the CPU conversion (Output::Rgba)

    Output output = Output::Yuv;
    int last_w = 0, last_h = 0;
    bool hardware_active = false;
    int gpu_failures = 0;
    bool layout_error_logged = false;
    // Silent outcomes made visible in the log, once each per codec.
    bool csd_wait_logged = false;      // keyframes arrive without SPS/PPS
    int queued_without_picture = 0;    // access units in since the last picture out
    bool stall_logged = false;
    bool first_picture_logged = false;

    // How long to wait for the picture of the access unit just queued. Most
    // decoders have it within a few milliseconds in low-latency mode; without
    // the wait it would come out with the next access unit, a frame late.
    static constexpr int64_t kOutputWaitUs = 5000;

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
        have_format = false;
        width = height = crop_l = crop_t = 0;
        color = color_range = color_standard = 0;
        layout = PlaneLayout{};
        hardware_active = false;
        layout_error_logged = false;
        csd_wait_logged = false;
        queued_without_picture = 0;
        stall_logged = false;
        first_picture_logged = false;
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
            if (!codec) {
                error = "No H.264 decoder is available on this device.";
                return false;
            }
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
        // Width and height are required for a video decoder (MediaFormat's
        // contract; the OMX path, ACodec, refuses to configure without them,
        // and Codec2 sizes its buffers from them). The SPS has them.
        int w = 0, h = 0;
        bool from_sps = csd0.size() > 4 && sps_picture_size(csd0.data() + 4, csd0.size() - 4, w, h);
        if (!from_sps) {
            w = 1920;
            h = 1080;
        }
        // Room for a keyframe: an access unit larger than the input buffer is
        // lost, and every picture after it smears until the next keyframe.
        int32_t max_input = std::max(2 * 1024 * 1024, w * h * 3 / 2);
        configure_fmt = AMediaFormat_new();
        AMediaFormat_setString(configure_fmt, "mime", "video/avc");
        AMediaFormat_setInt32(configure_fmt, "width", w);
        AMediaFormat_setInt32(configure_fmt, "height", h);
        AMediaFormat_setInt32(configure_fmt, "max-input-size", max_input);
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
        logf("video: %s configured for %dx%d (%s), max input %d bytes", desc.c_str(), w, h,
             from_sps ? "from the SPS" : "SPS unreadable, assumed", (int)max_input);
        return true;
    }

    // The picture size, crop, colour description and plane layout of the
    // decoder's output. Logged, since it is the part that varies by device.
    void read_output_format()
    {
        AMediaFormat* fmt = AMediaCodec_getOutputFormat(codec);
        if (!fmt) return;
        int32_t fw = 0, fh = 0, stride = 0, slice = 0;
        AMediaFormat_getInt32(fmt, "width", &fw);
        AMediaFormat_getInt32(fmt, "height", &fh);
        AMediaFormat_getInt32(fmt, "stride", &stride);
        AMediaFormat_getInt32(fmt, "slice-height", &slice);
        int32_t cl = 0, ct = 0, cr = -1, cb = -1;
        bool crop = AMediaFormat_getInt32(fmt, "crop-left", &cl) && AMediaFormat_getInt32(fmt, "crop-top", &ct) &&
                    AMediaFormat_getInt32(fmt, "crop-right", &cr) && AMediaFormat_getInt32(fmt, "crop-bottom", &cb) &&
                    cl >= 0 && ct >= 0 && cr >= cl && cb >= ct;
        color = 0;
        color_range = 0;
        color_standard = 0;
        AMediaFormat_getInt32(fmt, "color-format", &color);
        AMediaFormat_getInt32(fmt, "color-range", &color_range);
        AMediaFormat_getInt32(fmt, "color-standard", &color_standard);
        MediaImage2Data img{};
        void* image_data = nullptr;
        size_t image_size = 0;
        bool have_image = AMediaFormat_getBuffer(fmt, "image-data", &image_data, &image_size) && image_data &&
                          image_size >= sizeof(img);
        if (have_image) std::memcpy(&img, image_data, sizeof(img));
        const char* text = AMediaFormat_toString(fmt);
        logf("video: decoder output format: %s", text ? text : "(none)");
        AMediaFormat_delete(fmt);

        if (fw <= 0 && have_image) fw = (int32_t)img.width;
        if (fh <= 0 && have_image) fh = (int32_t)img.height;
        if (crop) {
            crop_l = cl;
            crop_t = ct;
            width = cr - cl + 1;
            height = cb - ct + 1;
        } else {
            crop_l = crop_t = 0;
            width = fw;
            height = fh;
        }

        layout = PlaneLayout{};
        if (!(have_image && layout_from_image_data(img, layout))) {
            // No usable description: stride and slice height, by colour format.
            if (color == kColorQcomYuv420SemiPlanar32m) {
                if (stride <= 0) stride = (fw + 127) & ~127;
                if (slice <= 0) slice = (fh + 31) & ~31;
            }
            if (stride <= 0) stride = fw;
            if (slice <= 0) slice = fh;
            layout.y = 0;
            layout.y_row = stride;
            layout.u = (size_t)stride * (size_t)slice;
            if (is_planar_format(color)) {
                layout.c_row = (stride + 1) / 2;
                layout.c_col = 1;
                layout.v = layout.u + (size_t)layout.c_row * (size_t)((slice + 1) / 2);
                layout.source = "colour format (planar)";
            } else {
                layout.c_row = stride;
                layout.c_col = 2;
                layout.v = layout.u + 1;
                layout.source = is_semiplanar_format(color) ? "colour format (semi-planar)"
                                                            : "assumed semi-planar";
            }
        }
        have_format = true;
        layout_error_logged = false;
        logf("video: decoder picture %dx%d at (%d,%d), colour format 0x%x, range %d, standard %d; "
             "layout from %s: Y +%zu row %d, U +%zu V +%zu row %d step %d",
             width, height, crop_l, crop_t, (unsigned)color, (int)color_range, (int)color_standard, layout.source,
             layout.y, layout.y_row, layout.u, layout.v, layout.c_row, layout.c_col);
    }

    // One decoded buffer to a tightly packed picture: NV12 (Y, then U/V pairs,
    // rows of 2 * ceil(w / 2) bytes) or RGBA.
    bool copy_frame(const uint8_t* buf, size_t cap, Picture& picture, std::string& error)
    {
        const int w = width, h = height;
        if (w <= 0 || h <= 0 || layout.y_row <= 0 || layout.c_row <= 0) {
            error = "The decoder reported no picture size.";
            return false;
        }
        const int cw = (w + 1) / 2, ch = (h + 1) / 2;
        const size_t y0 = layout.y + (size_t)crop_t * (size_t)layout.y_row + (size_t)crop_l;
        const size_t c_crop = (size_t)(crop_t / 2) * (size_t)layout.c_row + (size_t)(crop_l / 2) * (size_t)layout.c_col;
        const size_t u0 = layout.u + c_crop, v0 = layout.v + c_crop;
        // One past the last byte read from each plane.
        const size_t y_end = y0 + (size_t)(h - 1) * (size_t)layout.y_row + (size_t)w;
        const size_t c_span = (size_t)(ch - 1) * (size_t)layout.c_row + (size_t)(cw - 1) * (size_t)layout.c_col + 1;
        if (y_end > cap || u0 + c_span > cap || v0 + c_span > cap) {
            if (!layout_error_logged) {
                layout_error_logged = true;
                logf("video: decoder buffer of %zu bytes is smaller than its layout (Y to %zu, U to %zu, V to %zu)",
                     cap, y_end, u0 + c_span, v0 + c_span);
            }
            error = "The decoder's buffer is smaller than the picture.";
            return false;
        }

        std::vector<uint8_t>& out = output == Output::Rgba ? nv12 : picture.data;
        out.resize((size_t)w * h + (size_t)cw * ch * 2);
        uint8_t* dst = out.data();
        for (int row = 0; row < h; row++)
            std::memcpy(dst + (size_t)row * w, buf + y0 + (size_t)row * layout.y_row, (size_t)w);
        uint8_t* dst_c = dst + (size_t)w * h;
        const bool nv12_source = layout.c_col == 2 && layout.v == layout.u + 1;
        for (int row = 0; row < ch; row++) {
            uint8_t* d = dst_c + (size_t)row * cw * 2;
            const uint8_t* ur = buf + u0 + (size_t)row * layout.c_row;
            if (nv12_source) {
                std::memcpy(d, ur, (size_t)cw * 2);
                continue;
            }
            const uint8_t* vr = buf + v0 + (size_t)row * layout.c_row;
            for (int x = 0; x < cw; x++) {
                d[2 * x] = ur[(size_t)x * layout.c_col];
                d[2 * x + 1] = vr[(size_t)x * layout.c_col];
            }
        }

        picture.width = w;
        picture.height = h;
        // The stream's own colour description when the decoder passes it on;
        // otherwise what HD H.264 uses: BT.709, limited range.
        picture.bt709 = color_standard == 1 || color_standard == 6 || (color_standard == 0 && h >= 720);
        picture.full_range = color_range == 1;
        if (output == Output::Rgba) {
            picture.format = Picture::Format::Rgba;
            picture.data.resize((size_t)w * h * 4);
            yuv420_to_rgba_sw(dst, w, dst_c, cw * 2, nullptr, 0, true, w, h, picture.bt709, picture.full_range,
                              picture.data.data());
        } else {
            picture.format = Picture::Format::Nv12;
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
            if (!pull_csd(data, size)) {   // not a keyframe yet: nothing to show, not an error
                if (!csd_wait_logged && has_idr(data, size)) {
                    csd_wait_logged = true;
                    logf("video: a keyframe came without SPS/PPS; the decoder waits for one with them");
                }
                return false;
            }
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
                    error = !buf ? std::string("Could not get the decoder's input buffer.")
                                 : "An access unit of " + std::to_string(size) + " bytes is larger than the decoder's " +
                                       std::to_string(cap) + "-byte input buffer.";
                    if (hw) gpu_failures++;
                    return false;
                }
                std::memcpy(buf, data, size);
                int64_t us = ((int64_t)pts * 1000000LL) / 90000LL;   // 90 kHz -> microseconds
                media_status_t st = AMediaCodec_queueInputBuffer(codec, (size_t)ib, 0, size, (uint64_t)us, 0);
                if (st != AMEDIA_OK) {
                    error = "Could not queue the frame for decoding (" + std::to_string((int)st) + ").";
                    if (hw) gpu_failures++;
                    return false;
                }
                queued = true;
            } else if (ib == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                if (!drain_outputs(picture, produced, error, 0)) return false;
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
        if (!drain_outputs(picture, produced, error, produced ? 0 : kOutputWaitUs)) return false;
        if (produced) {
            queued_without_picture = 0;
            if (!first_picture_logged) {
                first_picture_logged = true;
                logf("video: first picture from the decoder, %dx%d", picture.width, picture.height);
            }
        } else if (++queued_without_picture == 120 && !stall_logged) {
            stall_logged = true;
            logf("video: the decoder has taken 120 access units without giving a picture back");
        }
        return produced;
    }

    // Everything decoded so far out of the codec; the newest lands in
    // `picture` (older ones are stale for a live view). The first dequeue may
    // wait `first_wait_us` for a picture. False on a codec error.
    bool drain_outputs(Picture& picture, bool& produced, std::string& error, int64_t first_wait_us)
    {
        int64_t wait_us = first_wait_us;
        for (;;) {
            AMediaCodecBufferInfo info{};
            ssize_t ob = AMediaCodec_dequeueOutputBuffer(codec, &info, wait_us);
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
            wait_us = 0;   // a picture is out: take whatever else is ready, without waiting
            size_t cap = 0;
            uint8_t* buf = AMediaCodec_getOutputBuffer(codec, (size_t)ob, &cap);
            if (buf && info.size <= 0) {   // a flag-only buffer: nothing to show
                AMediaCodec_releaseOutputBuffer(codec, (size_t)ob, false);
                continue;
            }
            if (!have_format) read_output_format();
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
