/*
 * device_wasapi.cpp — the first-party Windows backend: WASAPI, shared mode,
 * event-driven, the render thread registered with MMCSS as "Pro Audio".
 *
 * Every COM call happens on the stream's OWN thread (it initializes COM as
 * multithreaded for itself), so the host's apartment — a GUI thread, a game's
 * main thread — never matters. `open` starts that thread, which sets the
 * device up and reports back; `start` lets it run.
 *
 * We always ask for 32-bit float at the device's channel count. When a
 * different rate is requested, WASAPI's own converter is asked for
 * (AUTOCONVERTPCM); the preferred path is the device's mix rate, which the
 * engine then follows (no resampling anywhere).
 */
#ifdef _WIN32

#include "vls/device.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propidl.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace vls {
namespace {

// GUIDs spelled out: no dependence on a toolchain's uuid library or __uuidof.
const CLSID kCLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID kIID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const IID kIID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
const IID kIID_IAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const PROPERTYKEY kFriendlyName = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

std::string utf8(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
std::string hr_text(const char* what, HRESULT hr) {
    char b[96];
    std::snprintf(b, sizeof b, "%s failed (HRESULT 0x%08lX)", what, (unsigned long)hr);
    return b;
}

struct ComScope {
    bool ok;
    ComScope() { ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComScope() { if (ok) CoUninitialize(); }
};

std::string friendly(IMMDevice* d) {
    IPropertyStore* ps = nullptr;
    std::string name;
    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) name = utf8(v.pwszVal);
        PropVariantClear(&v);
        release(ps);
    }
    return name;
}

class WasapiStream final : public Stream {
public:
    WasapiStream(PullFn pull) : pull_(std::move(pull)) {}
    ~WasapiStream() override { shutdown(); }

    /* Runs the device thread up to "ready" (or failure). */
    bool open(const StreamRequest& req, std::string& err) {
        req_ = req;
        th_ = std::thread([this] { thread_main(); });
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [this] { return state_ != State::Opening; });
        if (state_ == State::Failed) {
            err = error_;
            lk.unlock();
            if (th_.joinable()) th_.join();
            return false;
        }
        return true;
    }

    bool start(std::string&) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ == State::Ready) { state_ = State::Running; cv_.notify_all(); }
        return state_ == State::Running;
    }
    void stop() override { shutdown(); }
    int sample_rate() const override { return rate_; }
    int channels() const override { return channels_; }
    int buffer_frames() const override { return (int)buffer_; }
    std::string backend() const override { return "wasapi"; }
    std::string device_name() const override { return name_; }
    std::string fault() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return fault_;
    }

private:
    enum class State { Opening, Ready, Running, Failed, Done };

    void shutdown() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            quit_ = true;
            cv_.notify_all();
        }
        if (event_) SetEvent(event_);
        if (th_.joinable()) th_.join();
    }

    void fail(const std::string& e) {
        std::lock_guard<std::mutex> lk(mu_);
        error_ = e;
        state_ = State::Failed;
        cv_.notify_all();
    }

    void thread_main() {
        ComScope com;
        if (!com.ok) { fail("COM would not initialize on the audio thread"); return; }
        IMMDeviceEnumerator* en = nullptr;
        IMMDevice* dev = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* render = nullptr;
        WAVEFORMATEX* mix = nullptr;
        HRESULT hr = CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                      kIID_IMMDeviceEnumerator, (void**)&en);
        auto cleanup = [&] {
            if (mix) CoTaskMemFree(mix);
            release(render);
            release(client);
            release(dev);
            release(en);
            if (event_) { CloseHandle(event_); event_ = nullptr; }
        };
        if (FAILED(hr)) { fail(hr_text("creating the device enumerator", hr)); cleanup(); return; }
        if (req_.device.empty()) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        else hr = en->GetDevice(wide(req_.device).c_str(), &dev);
        if (FAILED(hr)) {
            fail(req_.device.empty() ? hr_text("finding the default output", hr)
                                     : "no output device with id '" + req_.device + "'");
            cleanup();
            return;
        }
        name_ = friendly(dev);
        hr = dev->Activate(kIID_IAudioClient, CLSCTX_ALL, nullptr, (void**)&client);
        if (FAILED(hr)) { fail(hr_text("activating the audio client", hr)); cleanup(); return; }
        hr = client->GetMixFormat(&mix);
        if (FAILED(hr)) { fail(hr_text("reading the mix format", hr)); cleanup(); return; }

        channels_ = mix->nChannels;
        rate_ = req_.sample_rate > 0 ? req_.sample_rate : (int)mix->nSamplesPerSec;
        WAVEFORMATEXTENSIBLE fmt{};
        fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        fmt.Format.nChannels = (WORD)channels_;
        fmt.Format.nSamplesPerSec = (DWORD)rate_;
        fmt.Format.wBitsPerSample = 32;
        fmt.Format.nBlockAlign = (WORD)(channels_ * 4);
        fmt.Format.nAvgBytesPerSec = fmt.Format.nSamplesPerSec * fmt.Format.nBlockAlign;
        fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        fmt.Samples.wValidBitsPerSample = 32;
        fmt.dwChannelMask = mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE
                                ? ((WAVEFORMATEXTENSIBLE*)mix)->dwChannelMask
                                : (channels_ == 1 ? SPEAKER_FRONT_CENTER : SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
        fmt.SubFormat = kSubtypeFloat;
        DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        if ((DWORD)rate_ != mix->nSamplesPerSec)
            flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        const int want = req_.buffer_frames > 0 ? req_.buffer_frames : rate_ / 100;   // ~10 ms
        const REFERENCE_TIME dur = (REFERENCE_TIME)(10'000'000.0 * want / rate_);
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, (WAVEFORMATEX*)&fmt, nullptr);
        if (FAILED(hr)) { fail(hr_text("initializing a 32-bit float stream", hr)); cleanup(); return; }
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event_ || FAILED(client->SetEventHandle(event_))) { fail("the stream event would not attach"); cleanup(); return; }
        UINT32 frames = 0;
        if (FAILED(client->GetBufferSize(&frames))) { fail("reading the buffer size"); cleanup(); return; }
        buffer_ = frames;
        hr = client->GetService(kIID_IAudioRenderClient, (void**)&render);
        if (FAILED(hr)) { fail(hr_text("getting the render client", hr)); cleanup(); return; }

        // silence the whole buffer before the first period, so start is clean
        BYTE* data = nullptr;
        if (SUCCEEDED(render->GetBuffer(frames, &data))) render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT);

        {   // ready: wait for start (or a stop before it)
            std::unique_lock<std::mutex> lk(mu_);
            state_ = State::Ready;
            cv_.notify_all();
            cv_.wait(lk, [this] { return state_ == State::Running || quit_; });
            if (quit_) { state_ = State::Done; lk.unlock(); cleanup(); return; }
        }

        const int in_ch = std::max(1, req_.channels);
        std::vector<float> pulled((size_t)frames * in_ch);
        DWORD task = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        hr = client->Start();
        if (FAILED(hr)) {
            std::lock_guard<std::mutex> lk(mu_);
            fault_ = hr_text("starting the stream", hr);
        }
        while (SUCCEEDED(hr)) {
            WaitForSingleObject(event_, 200);
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (quit_) break;
            }
            UINT32 pad = 0;
            hr = client->GetCurrentPadding(&pad);
            if (FAILED(hr)) break;
            const UINT32 avail = frames - pad;
            if (avail == 0) continue;
            hr = render->GetBuffer(avail, &data);
            if (FAILED(hr)) break;
            pull_(pulled.data(), (int)avail);
            fold_channels(pulled.data(), in_ch, (float*)data, channels_, (int)avail);
            hr = render->ReleaseBuffer(avail, 0);
        }
        if (FAILED(hr)) {
            std::lock_guard<std::mutex> lk(mu_);
            if (fault_.empty())
                fault_ = hr == AUDCLNT_E_DEVICE_INVALIDATED
                             ? "the output device went away (unplugged or disabled)"
                             : hr_text("the stream", hr);
        }
        client->Stop();
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        {
            std::lock_guard<std::mutex> lk(mu_);
            state_ = State::Done;
        }
        cleanup();
    }

    PullFn pull_;
    StreamRequest req_;
    std::thread th_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    State state_ = State::Opening;
    bool quit_ = false;
    std::string error_, fault_, name_;
    HANDLE event_ = nullptr;
    int rate_ = 0, channels_ = 2;
    UINT32 buffer_ = 0;
};

class WasapiBackend final : public Backend {
public:
    std::string name() const override { return "wasapi"; }
    bool first_party() const override { return true; }
    bool available() const override { return true; }

    std::vector<DeviceInfo> devices() override {
        std::vector<DeviceInfo> out;
        // enumerate on a thread of our own, for the same apartment reason as streams
        std::thread([&] {
            ComScope com;
            if (!com.ok) return;
            IMMDeviceEnumerator* en = nullptr;
            if (FAILED(CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                        kIID_IMMDeviceEnumerator, (void**)&en))) return;
            std::string def;
            IMMDevice* d = nullptr;
            if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &d))) {
                LPWSTR id = nullptr;
                if (SUCCEEDED(d->GetId(&id))) { def = utf8(id); CoTaskMemFree(id); }
                release(d);
            }
            IMMDeviceCollection* col = nullptr;
            if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
                UINT n = 0;
                col->GetCount(&n);
                for (UINT i = 0; i < n; ++i) {
                    if (FAILED(col->Item(i, &d))) continue;
                    LPWSTR id = nullptr;
                    if (SUCCEEDED(d->GetId(&id))) {
                        DeviceInfo info;
                        info.backend = "wasapi";
                        info.id = utf8(id);
                        info.name = friendly(d);
                        info.is_default = info.id == def;
                        out.push_back(info);
                        CoTaskMemFree(id);
                    }
                    release(d);
                }
                release(col);
            }
            release(en);
        }).join();
        return out;
    }

    std::unique_ptr<Stream> open(const StreamRequest& req, PullFn pull, std::string& err) override {
        auto s = std::make_unique<WasapiStream>(std::move(pull));
        if (!s->open(req, err)) return nullptr;
        return s;
    }
};

} // namespace

Backend* wasapi_backend() {
    static WasapiBackend b;
    return &b;
}

} // namespace vls

#endif // _WIN32
