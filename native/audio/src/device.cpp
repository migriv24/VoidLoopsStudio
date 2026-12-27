/*
 * device.cpp — the backend registry, the channel fold, and the null device.
 * See vls/device.hpp for the ownership ladder.
 */
#include "vls/device.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace vls {

#ifdef _WIN32
Backend* wasapi_backend();
#endif
#ifdef VLS_COMPAT_MINIAUDIO
Backend* miniaudio_backend();
#endif

void fold_channels(const float* in, int in_ch, float* out, int out_ch, int frames) {
    if (in_ch == out_ch) {
        for (int i = 0; i < in_ch * frames; ++i) out[i] = in[i];
        return;
    }
    for (int f = 0; f < frames; ++f) {
        const float* x = in + (size_t)f * in_ch;
        float* o = out + (size_t)f * out_ch;
        if (out_ch == 1) {
            float s = 0;
            for (int c = 0; c < in_ch; ++c) s += x[c];
            o[0] = s / (float)in_ch;
            continue;
        }
        for (int c = 0; c < out_ch; ++c) o[c] = c < in_ch ? x[c] : 0.0f;
    }
}

namespace {

/* The null device: the engine runs at real time and nothing is heard. A
 * server, a CI box or a machine with no sound card still plays honestly —
 * the meters move, the transport advances, events land on the beat. */
class NullStream final : public Stream {
public:
    NullStream(PullFn pull, int rate, int frames, int ch) : pull_(std::move(pull)), rate_(rate), frames_(frames), ch_(ch) {}
    ~NullStream() override { stop(); }
    bool start(std::string&) override {
        if (run_.exchange(true)) return true;
        th_ = std::thread([this] {
            std::vector<float> buf((size_t)frames_ * ch_);
            auto next = std::chrono::steady_clock::now();
            const auto period = std::chrono::nanoseconds((int64_t)1'000'000'000 * frames_ / rate_);
            while (run_.load()) {
                pull_(buf.data(), frames_);
                next += period;
                std::this_thread::sleep_until(next);
            }
        });
        return true;
    }
    void stop() override {
        if (!run_.exchange(false)) return;
        if (th_.joinable()) th_.join();
    }
    int sample_rate() const override { return rate_; }
    int channels() const override { return ch_; }
    int buffer_frames() const override { return frames_; }
    std::string backend() const override { return "null"; }
    std::string device_name() const override { return "no device (silent, real time)"; }

private:
    PullFn pull_;
    int rate_, frames_, ch_;
    std::atomic<bool> run_{false};
    std::thread th_;
};

class NullBackend final : public Backend {
public:
    std::string name() const override { return "null"; }
    bool first_party() const override { return true; }
    bool available() const override { return true; }
    std::vector<DeviceInfo> devices() override { return {{"null", "", "no device (silent, real time)", true}}; }
    std::unique_ptr<Stream> open(const StreamRequest& req, PullFn pull, std::string&) override {
        return std::make_unique<NullStream>(std::move(pull), req.sample_rate > 0 ? req.sample_rate : 48000,
                                            req.buffer_frames > 0 ? req.buffer_frames : 512,
                                            std::max(1, req.channels));
    }
};

} // namespace

const std::vector<Backend*>& backends() {
    static const std::vector<Backend*> all = [] {
        std::vector<Backend*> v;
#ifdef _WIN32
        v.push_back(wasapi_backend());
#endif
#ifdef VLS_COMPAT_MINIAUDIO
        v.push_back(miniaudio_backend());
#endif
        static NullBackend null_backend;
        v.push_back(&null_backend);
        return v;
    }();
    return all;
}

Backend* find_backend(const std::string& name) {
    for (Backend* b : backends())
        if (b->name() == name) return b;
    return nullptr;
}

std::vector<DeviceInfo> list_devices() {
    std::vector<DeviceInfo> out;
    for (Backend* b : backends()) {
        if (!b->available()) continue;
        for (DeviceInfo& d : b->devices()) out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<Stream> open_stream(const StreamRequest& req, PullFn pull, std::string& error,
                                    const std::function<void(int)>& rate_probe) {
    std::vector<Backend*> order;
    if (!req.backend.empty()) {
        Backend* b = find_backend(req.backend);
        if (!b) {
            error = "no backend named '" + req.backend + "' in this build";
            return nullptr;
        }
        order.push_back(b);
    } else {
        for (Backend* b : backends())
            if (b->available()) order.push_back(b);
    }
    std::string why;
    for (Backend* b : order) {
        std::string err;
        auto s = b->open(req, pull, err);
        if (s) {
            if (rate_probe) rate_probe(s->sample_rate());
            if (s->start(err)) return s;
        }
        why += (why.empty() ? "" : "; ") + b->name() + ": " + (err.empty() ? "failed" : err);
        // a named backend is a person's choice: report it, never fall through silently
        if (!req.backend.empty()) break;
    }
    error = why.empty() ? "no backend is available" : why;
    return nullptr;
}

} // namespace vls
