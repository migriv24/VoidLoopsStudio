/*
 * processors.cpp — the built-in processor kinds and the registry.
 *
 * Each kind is the streaming form of voidloops/backend.py's arithmetic (the
 * reference): same defaults, same formulas. Stereo in place; a channel pair of
 * state where the effect has memory.
 */
#include "vls/processor.hpp"

#include "dsp.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace vls {
namespace {

class Gain final : public Processor {
public:
    Gain(const Params& p, const char* key) : g_(p.num(key, 1.0)), last_((float)g_), key_(key) {}
    /* A bound gain moves once per block; ramp across the block so it never zippers. */
    void process(float* L, float* R, int n, const float*, const float*) override {
        const float g1 = (float)g_, g0 = last_;
        if (g0 == g1) {
            for (int i = 0; i < n; ++i) { L[i] *= g1; R[i] *= g1; }
        } else {
            for (int i = 0; i < n; ++i) {
                const float g = g0 + (g1 - g0) * (float)(i + 1) / (float)n;
                L[i] *= g;
                R[i] *= g;
            }
        }
        last_ = g1;
    }
    double* param(const std::string& name) override {
        return name == key_ || name == "amount" || name == "gain" ? &g_ : nullptr;
    }
    void reset() override { last_ = (float)g_; }
private:
    double g_;
    float last_;
    std::string key_;
};

class Delay final : public Processor {
public:
    explicit Delay(const Params& p) : amount_(p.num("amount", 0.25)), fb_(p.num("feedback", 0.4)) {}
    void prepare(double sr) override {
        sr_ = sr;
        const size_t need = (size_t)(std::max(amount_ * 2, 4.0) * sr) + 2;
        d_[0].init(need);
        d_[1].init(need);
    }
    void process(float* L, float* R, int n, const float*, const float*) override {
        const size_t d = std::max<size_t>((size_t)(amount_ * sr_), 1);
        const float fb = (float)std::clamp(fb_, 0.0, 0.95);
        for (int i = 0; i < n; ++i) { L[i] = d_[0].tick(L[i], d, fb); R[i] = d_[1].tick(R[i], d, fb); }
    }
    double* param(const std::string& name) override {
        return name == "amount" ? &amount_ : name == "feedback" ? &fb_ : nullptr;
    }
    void reset() override { for (auto& d : d_) std::fill(d.ring.begin(), d.ring.end(), 0.0f); }
private:
    double amount_, fb_, sr_ = 48000;
    dsp::Delay d_[2];
};

class Reverb final : public Processor {
public:
    explicit Reverb(const Params& p) : wet_(p.num("amount", 0.3)) {}
    void prepare(double sr) override { r_[0].init(sr); r_[1].init(sr); }
    void process(float* L, float* R, int n, const float*, const float*) override {
        const float wet = (float)std::clamp(wet_, 0.0, 1.0);
        for (int i = 0; i < n; ++i) { L[i] = r_[0].tick(L[i], wet); R[i] = r_[1].tick(R[i], wet); }
    }
    double* param(const std::string& name) override { return name == "amount" ? &wet_ : nullptr; }
    void reset() override {
        for (auto& r : r_) {
            for (auto& c : r.comb) std::fill(c.buf.begin(), c.buf.end(), 0.0f);
            for (auto& a : r.ap) std::fill(a.buf.begin(), a.buf.end(), 0.0f);
        }
    }
private:
    double wet_;
    dsp::Reverb r_[2];
};

class Limiter final : public Processor {
public:
    explicit Limiter(const Params& p) : c_(p.num("amount", 1.0)) {}
    void process(float* L, float* R, int n, const float*, const float*) override {
        const float c = (float)(c_ == 0 ? 1.0 : std::fabs(c_));
        for (int i = 0; i < n; ++i) { L[i] = std::clamp(L[i], -c, c); R[i] = std::clamp(R[i], -c, c); }
    }
    double* param(const std::string& name) override { return name == "amount" ? &c_ : nullptr; }
private:
    double c_;
};

class Filter final : public Processor {
public:
    Filter(const Params& p, dsp::Svf::Mode m) : cutoff_(p.num("amount", 1000)), res_(p.num("feedback", 0.2)), mode_(m) {}
    void prepare(double sr) override { sr_ = sr; }
    void process(float* L, float* R, int n, const float*, const float*) override {
        for (int i = 0; i < n; ++i) {
            L[i] = f_[0].tick(L[i], cutoff_, res_, mode_, sr_);
            R[i] = f_[1].tick(R[i], cutoff_, res_, mode_, sr_);
        }
    }
    double* param(const std::string& name) override {
        return name == "amount" || name == "cutoff" ? &cutoff_ : name == "feedback" || name == "resonance" ? &res_ : nullptr;
    }
    void reset() override { f_[0] = {}; f_[1] = {}; }
private:
    double cutoff_, res_, sr_ = 48000;
    dsp::Svf::Mode mode_;
    dsp::Svf f_[2];
};

/* A feed-forward compressor; with something wired to `side`, it listens there
 * instead (ducking: a voice-over pressing the music down). backend.py
 * _compressor is the same arithmetic. */
class Compressor final : public Processor {
public:
    explicit Compressor(const Params& p)
        : thr_(p.num("threshold", -18)), ratio_(p.num("ratio", 4)), att_(p.num("attack", 0.01)),
          rel_(p.num("release", 0.15)), makeup_(p.num("makeup", 0)) {}
    void prepare(double sr) override { sr_ = sr; }
    void process(float* L, float* R, int n, const float* sL, const float* sR) override {
        const double a = std::exp(-1.0 / (std::max(att_, 1e-5) * sr_));
        const double r = std::exp(-1.0 / (std::max(rel_, 1e-5) * sr_));
        const double slope = 1.0 - 1.0 / std::max(ratio_, 1.0);
        for (int i = 0; i < n; ++i) {
            const double x = sL ? std::max(std::fabs(sL[i]), std::fabs(sR[i]))
                                : std::max(std::fabs(L[i]), std::fabs(R[i]));
            env_ = x > env_ ? a * env_ + (1 - a) * x : r * env_ + (1 - r) * x;
            const double over = 20.0 * std::log10(env_ + 1e-12) - thr_;
            const double gdb = (over > 0 ? -over * slope : 0.0) + makeup_;
            const float g = (float)std::pow(10.0, gdb / 20.0);
            L[i] *= g;
            R[i] *= g;
        }
    }
    double* param(const std::string& name) override {
        if (name == "threshold") return &thr_;
        if (name == "ratio") return &ratio_;
        if (name == "attack") return &att_;
        if (name == "release") return &rel_;
        if (name == "makeup") return &makeup_;
        return nullptr;
    }
    void reset() override { env_ = 0; }
private:
    double thr_, ratio_, att_, rel_, makeup_, sr_ = 48000, env_ = 0;
};

/* A node this engine cannot run yet (a VST effect) passes audio through dry,
 * as the reference degrades when a plugin dies. */
class Bypass final : public Processor {
public:
    void process(float*, float*, int, const float*, const float*) override {}
};

std::mutex& reg_mu() {
    static std::mutex m;
    return m;
}

std::vector<ProcessorInfo>& registry() {
    static std::vector<ProcessorInfo> r = [] {
        std::vector<ProcessorInfo> v;
        auto gain_kind = [](const char* kind, const char* key, const char* summary) {
            ProcessorInfo i;
            i.kind = kind;
            i.params = {key};
            i.summary = summary;
            std::string k = key;
            i.make = [k](const Params& p) { return std::make_unique<Gain>(p, k.c_str()); };
            return i;
        };
        v.push_back(gain_kind("gain", "amount", "multiply by `amount`"));
        v.push_back(gain_kind("mix", "gain", "sum its inputs (a bus), times `gain`"));
        v.push_back(gain_kind("output", "gain", "a patch's sink: sum, times `gain`; every output reaches the instance's out"));
        v.push_back({"delay", {"in"}, {"amount", "feedback"}, "echo: `amount` seconds, `feedback` 0..0.95", true,
                     [](const Params& p) { return std::make_unique<Delay>(p); }});
        v.push_back({"reverb", {"in"}, {"amount"}, "a small Schroeder room, `amount` = wet 0..1", true,
                     [](const Params& p) { return std::make_unique<Reverb>(p); }});
        v.push_back({"limiter", {"in"}, {"amount"}, "clamp to ±`amount`", false,
                     [](const Params& p) { return std::make_unique<Limiter>(p); }});
        v.push_back({"lowpass", {"in"}, {"amount", "feedback"}, "state-variable lowpass: `amount` Hz, `feedback` resonance", false,
                     [](const Params& p) { return std::make_unique<Filter>(p, dsp::Svf::Low); }});
        v.push_back({"highpass", {"in"}, {"amount", "feedback"}, "state-variable highpass", false,
                     [](const Params& p) { return std::make_unique<Filter>(p, dsp::Svf::High); }});
        v.push_back({"bandpass", {"in"}, {"amount", "feedback"}, "state-variable bandpass", false,
                     [](const Params& p) { return std::make_unique<Filter>(p, dsp::Svf::Band); }});
        v.push_back({"compressor", {"in", "side"}, {"threshold", "ratio", "attack", "release", "makeup"},
                     "dB threshold, ratio, seconds; listens to `side` when wired (ducking)", false,
                     [](const Params& p) { return std::make_unique<Compressor>(p); }});
        v.push_back({"vst-effect", {"in"}, {}, "a VST effect: passed through dry until native VST hosting (milestone 5)", true,
                     [](const Params&) { return std::make_unique<Bypass>(); }});
        return v;
    }();
    return r;
}

} // namespace

const std::vector<ProcessorInfo>& processor_kinds() {
    std::lock_guard<std::mutex> lk(reg_mu());
    return registry();
}

const ProcessorInfo* find_processor(const std::string& kind) {
    std::lock_guard<std::mutex> lk(reg_mu());
    for (const ProcessorInfo& i : registry())
        if (i.kind == kind) return &i;
    return nullptr;
}

void register_processor(ProcessorInfo info) {
    std::lock_guard<std::mutex> lk(reg_mu());
    for (ProcessorInfo& i : registry())
        if (i.kind == info.kind) { i = std::move(info); return; }
    registry().push_back(std::move(info));
}

} // namespace vls
