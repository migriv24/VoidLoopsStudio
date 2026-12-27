/*
 * device_miniaudio.cpp — the compatibility backend (and FLAC/MP3 decoding).
 *
 * miniaudio (David Reid, public domain or MIT-0, vendor/miniaudio) reaches
 * every platform we have not written a first-party backend for yet: ALSA,
 * PulseAudio and JACK on Linux, CoreAudio on macOS and iOS, AAudio and
 * OpenSL|ES on Android, WebAudio, and DirectSound/WinMM on old Windows. Each
 * platform it covers is a rung on the ownership ladder (okf/concepts/
 * device-layer.md): replacing it with our own backend removes one reason this
 * file exists. It is compiled in with VLS_COMPAT_MINIAUDIO (on by default).
 */
#ifdef VLS_COMPAT_MINIAUDIO

#include "vls/device.hpp"
#include "wav.hpp"

#include "miniaudio.h"

#include <algorithm>
#include <memory>
#include <mutex>

namespace vls {
namespace {

ma_context* context() {
    static std::once_flag once;
    static ma_context ctx;
    static bool ok = false;
    std::call_once(once, [] { ok = ma_context_init(nullptr, 0, nullptr, &ctx) == MA_SUCCESS; });
    return ok ? &ctx : nullptr;
}

class MaStream final : public Stream {
public:
    explicit MaStream(PullFn pull) : pull_(std::move(pull)) {}
    ~MaStream() override {
        if (inited_) ma_device_uninit(&dev_);
    }
    bool init(const StreamRequest& req, std::string& err) {
        ma_context* ctx = context();
        if (!ctx) { err = "miniaudio found no audio system on this machine"; return false; }
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32;
        cfg.playback.channels = (ma_uint32)std::max(1, req.channels);   // miniaudio maps to the device's layout
        ch_ = (int)cfg.playback.channels;
        cfg.sampleRate = (ma_uint32)(req.sample_rate > 0 ? req.sample_rate : 0);
        cfg.periodSizeInFrames = (ma_uint32)(req.buffer_frames > 0 ? req.buffer_frames : 0);
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.dataCallback = [](ma_device* d, void* out, const void*, ma_uint32 frames) {
            auto* self = (MaStream*)d->pUserData;
            self->pull_((float*)out, (int)frames);
        };
        cfg.pUserData = this;
        ma_device_id id{};
        if (!req.device.empty()) {
            ma_device_info* infos = nullptr;
            ma_uint32 n = 0;
            if (ma_context_get_devices(ctx, &infos, &n, nullptr, nullptr) != MA_SUCCESS) {
                err = "miniaudio could not list devices";
                return false;
            }
            bool found = false;
            for (ma_uint32 i = 0; i < n; ++i)
                if (req.device == infos[i].name) { id = infos[i].id; found = true; break; }
            if (!found) { err = "no output device named '" + req.device + "'"; return false; }
            cfg.playback.pDeviceID = &id;
        }
        if (ma_device_init(ctx, &cfg, &dev_) != MA_SUCCESS) { err = "miniaudio could not open the device"; return false; }
        inited_ = true;
        name_ = dev_.playback.name;
        return true;
    }
    bool start(std::string& err) override {
        if (ma_device_start(&dev_) != MA_SUCCESS) { err = "miniaudio could not start the device"; return false; }
        return true;
    }
    void stop() override {
        if (inited_) ma_device_stop(&dev_);
    }
    int sample_rate() const override { return (int)dev_.sampleRate; }
    int channels() const override { return ch_; }
    int buffer_frames() const override { return (int)dev_.playback.internalPeriodSizeInFrames; }
    std::string backend() const override {
        ma_context* c = context();
        return std::string("miniaudio:") + (c ? ma_get_backend_name(c->backend) : "?");
    }
    std::string device_name() const override { return name_; }

private:
    PullFn pull_;
    ma_device dev_{};
    bool inited_ = false;
    int ch_ = 2;
    std::string name_;
};

class MaBackend final : public Backend {
public:
    std::string name() const override { return "miniaudio"; }
    bool first_party() const override { return false; }
    bool available() const override { return context() != nullptr; }
    std::vector<DeviceInfo> devices() override {
        std::vector<DeviceInfo> out;
        ma_context* ctx = context();
        if (!ctx) return out;
        ma_device_info* infos = nullptr;
        ma_uint32 n = 0;
        if (ma_context_get_devices(ctx, &infos, &n, nullptr, nullptr) != MA_SUCCESS) return out;
        for (ma_uint32 i = 0; i < n; ++i)
            out.push_back({"miniaudio", infos[i].name, infos[i].name, infos[i].isDefault != 0});
        return out;
    }
    std::unique_ptr<Stream> open(const StreamRequest& req, PullFn pull, std::string& err) override {
        auto s = std::make_unique<MaStream>(std::move(pull));
        if (!s->init(req, err)) return nullptr;
        return s;
    }
};

} // namespace

Backend* miniaudio_backend() {
    static MaBackend b;
    return &b;
}

bool decode_with_miniaudio(const std::string& path, Sample& out, std::string& err) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 1, 0);
    ma_decoder dec;
    if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) {
        err = "'" + path + "' could not be decoded";
        return false;
    }
    out.rate = (int)dec.outputSampleRate;
    out.data.clear();
    float buf[4096];
    for (;;) {
        ma_uint64 got = 0;
        if (ma_decoder_read_pcm_frames(&dec, buf, 4096, &got) != MA_SUCCESS && got == 0) break;
        out.data.insert(out.data.end(), buf, buf + got);
        if (got < 4096) break;
    }
    ma_decoder_uninit(&dec);
    return true;
}

} // namespace vls

#endif // VLS_COMPAT_MINIAUDIO
