/*
 * vls/device.hpp — the device layer: how VLS reaches a speaker, on anything.
 *
 * The interface is ours; each operating system's audio API is a BACKEND behind
 * it. The ownership ladder (okf/concepts/device-layer.md):
 *
 *   wasapi     first-party, Windows (shared mode, event-driven, MMCSS "Pro Audio")
 *   null       first-party, everywhere: a clocked thread that pulls the engine at
 *              real time and discards — a server, a CI box, a machine with no
 *              sound card still runs the engine (and its meters) honestly
 *   miniaudio  compatibility, everywhere else (ALSA/PulseAudio/JACK, CoreAudio,
 *              AAudio/OpenSL, WebAudio, DirectSound/WinMM): vendored, public
 *              domain. Each platform it covers is a rung we replace with a
 *              first-party backend; Latin OS will bring its own.
 *
 * Backends are asked for, in order, by `open_stream` when `backend` is empty:
 * first-party before compatibility, the null device last, so asking for "a
 * device" never fails while the engine can run at all.
 *
 * Effects: opening a stream reaches hardware. Every caller that is driven by
 * an agent declares it as an effect (Void Maiz's headless contract).
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vls {

struct DeviceInfo {
    std::string backend;     // "wasapi", "miniaudio", "null"
    std::string id;          // stable within the backend; "" = the default device
    std::string name;        // what a person reads
    bool is_default = false;
};

/* Pull callback: fill `frames` interleaved float frames of the REQUEST's
 * channel count (the engine's). Called on the device's own thread. The stream
 * folds to the device's own channel count when they differ. */
using PullFn = std::function<void(float* interleaved, int frames)>;

struct StreamRequest {
    std::string backend;     // "" = best available
    std::string device;      // "" = the backend's default
    int sample_rate = 0;     // 0 = the device's own rate (preferred: no resampling)
    int buffer_frames = 0;   // 0 = the backend's low-latency default
    int channels = 2;        // what `pull` produces (the engine's channel count)
};

class Stream {
public:
    virtual ~Stream() = default;
    virtual bool start(std::string& error) = 0;
    virtual void stop() = 0;
    virtual int sample_rate() const = 0;
    virtual int channels() const = 0;       // the device's own
    virtual int buffer_frames() const = 0;
    virtual std::string backend() const = 0;
    virtual std::string device_name() const = 0;
    /* Non-empty once the stream has died on its own (a headset unplugged, the
     * device taken exclusively): the sentence a person should read. */
    virtual std::string fault() const { return {}; }
};

class Backend {
public:
    virtual ~Backend() = default;
    virtual std::string name() const = 0;
    virtual bool first_party() const = 0;
    virtual bool available() const = 0;     // compiled in AND usable on this machine
    virtual std::vector<DeviceInfo> devices() = 0;
    /* `rate_hint` is the request's rate (0 = device's own). The stream reports
     * the rate it actually runs at; the engine follows it. */
    virtual std::unique_ptr<Stream> open(const StreamRequest& req, PullFn pull,
                                         std::string& error) = 0;
};

/* Every backend compiled into this build, preference order. */
const std::vector<Backend*>& backends();
Backend* find_backend(const std::string& name);

/* Every device of every available backend. */
std::vector<DeviceInfo> list_devices();

/* Open the first backend that succeeds (or the named one). `rate_probe`, if
 * given, is called with the stream's actual rate BEFORE it starts, so the engine
 * can be set to it (Engine::set_sample_rate) while nothing is pulling yet. */
std::unique_ptr<Stream> open_stream(const StreamRequest& req, PullFn pull,
                                    std::string& error,
                                    const std::function<void(int)>& rate_probe = {});

/* Fold `in_ch` interleaved channels into `out_ch`: equal = copied; to mono =
 * the average; otherwise channel k goes to k and the rest are silent. Shared by
 * every backend. */
void fold_channels(const float* in, int in_ch, float* out, int out_ch, int frames);

} // namespace vls
