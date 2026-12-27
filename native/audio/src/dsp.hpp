/*
 * dsp.hpp — the engine's signal primitives. Internal; header-only.
 *
 * Every primitive is a STREAMING port of voidloops/backend.py's whole-buffer
 * math (the reference implementation): same constants, same formulas, same
 * defaults, so a snapshot rendered here and there agrees (tests/test_native.py
 * holds the two to it). New primitives (the envelope, the filter, noise) land
 * in both places at once.
 *
 * Audio-thread rules: nothing here allocates after construction; buffers are
 * sized at load time on the host thread.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace vls::dsp {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kDeclickS = 0.005;   // backend.py _ENVELOPE_S

inline double midi_hz(double pitch) { return 440.0 * std::pow(2.0, (pitch - 69.0) / 12.0); }

enum class Wave : uint8_t { Sine, Saw, Square, Triangle, Noise };

/* backend.py _osc_sample; Noise is new (white, deterministic per voice). */
inline float osc(Wave w, double phase, uint32_t& rng) {
    double t = phase - std::floor(phase);
    switch (w) {
    case Wave::Sine: return (float)std::sin(2 * kPi * t);
    case Wave::Square: return t < 0.5 ? 1.0f : -1.0f;
    case Wave::Triangle: return (float)(4 * std::fabs(t - 0.5) - 1.0);
    case Wave::Noise: {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;   // xorshift32
        return (float)((double)rng / 2147483648.0 - 1.0);
    }
    case Wave::Saw:
    default: return (float)(2 * t - 1.0);
    }
}

/* The note envelope. LEGACY (no ADSR field set on the node) is the reference's
 * declick exactly: a 5 ms ramp in and a 5 ms ramp out INSIDE the note, nothing
 * after it. ADSR (any of attack/decay/sustain/release set): attack from 0 to 1,
 * decay to sustain, held while the note is on, released after note-off. */
struct EnvSpec {
    bool legacy = true;
    double a = kDeclickS, d = 0, s = 1, r = kDeclickS;   // seconds, level, seconds
};

struct Env {
    // runtime, per voice
    int64_t k = 0;          // samples since note-on
    int64_t gate = 0;       // note length in samples (note-off at k == gate)
    float level = 0;        // current level (ADSR)
    float rel_from = 0;     // level at note-off
    int64_t rel_k = -1;     // samples since note-off (ADSR), -1 = not released
    bool done = false;

    /* Next sample's gain. `ramp` = max(int(0.005*sr), 1) for legacy. */
    float next(const EnvSpec& sp, double sr, int64_t ramp) {
        if (done) return 0;
        if (sp.legacy) {
            if (k >= gate) { done = true; return 0; }
            double e = std::min({(double)k / ramp, (double)(gate - 1 - k) / ramp, 1.0});
            ++k;
            return (float)std::max(e, 0.0);
        }
        if (rel_k < 0 && k >= gate) { rel_k = 0; rel_from = level; }
        if (rel_k >= 0) {
            int64_t rn = std::max<int64_t>((int64_t)(sp.r * sr), 1);
            if (rel_k >= rn) { done = true; return 0; }
            level = rel_from * (1.0f - (float)rel_k / (float)rn);
            ++rel_k; ++k;
            return level;
        }
        int64_t an = (int64_t)(sp.a * sr), dn = (int64_t)(sp.d * sr);
        if (k < an) level = (float)k / (float)an;
        else if (k < an + dn) level = 1.0f - (1.0f - (float)sp.s) * (float)(k - an) / (float)dn;
        else level = (float)sp.s;
        ++k;
        return level;
    }
    /* Force a release now (a slot stopping, a voice stolen). */
    void release() {
        if (rel_k < 0) { gate = std::min(gate, k); }
    }
};

/* backend.py's delay: y[i] = x[i] + fb * y[i - d]. A ring sized at load. */
struct Delay {
    std::vector<float> ring;
    size_t w = 0;
    void init(size_t max_samples) { ring.assign(std::max<size_t>(max_samples, 2), 0.0f); w = 0; }
    float tick(float x, size_t d, float fb) {
        const size_t n = ring.size();
        d = std::clamp<size_t>(d, 1, n - 1);
        float back = ring[(w + n - d) % n];
        float y = x + fb * back;
        ring[w] = y;
        w = (w + 1) % n;
        return y;
    }
};

/* backend.py _reverb: four parallel combs (0.25 each) then two series
 * allpasses (g = 0.7), wet-mixed with the dry signal. */
struct Reverb {
    struct Line { std::vector<float> buf; size_t w = 0; int d = 1; float g = 0; };
    Line comb[4], ap[2];
    void init(double sr) {
        const double ct[4] = {0.0297, 0.0371, 0.0411, 0.0437};
        const float cg[4] = {0.77f, 0.74f, 0.72f, 0.70f};
        for (int i = 0; i < 4; ++i) {
            comb[i].d = std::max((int)(ct[i] * sr), 1);
            comb[i].g = cg[i];
            comb[i].buf.assign(comb[i].d + 1, 0.0f);
            comb[i].w = 0;
        }
        const double at[2] = {0.005, 0.0017};
        for (int i = 0; i < 2; ++i) {
            ap[i].d = std::max((int)(at[i] * sr), 1);
            ap[i].g = 0.7f;
            ap[i].buf.assign(2 * (ap[i].d + 1), 0.0f);   // [input history | output history]
            ap[i].w = 0;
        }
    }
    static float past(const std::vector<float>& b, size_t w, int d, size_t n) {
        return b[(w + n - d) % n];
    }
    float tick(float x, float wet) {
        float acc = 0;
        for (auto& c : comb) {
            const size_t n = c.buf.size();
            float y = x + c.g * past(c.buf, c.w, c.d, n);
            c.buf[c.w] = y;
            c.w = (c.w + 1) % n;
            acc += y * 0.25f;
        }
        for (auto& a : ap) {
            // acc_new[i] = -g*prev[i] + prev[i-d] + g*acc_new[i-d]
            const size_t n = a.buf.size() / 2;
            float* in = a.buf.data();
            float* out = a.buf.data() + n;
            float prev_d = in[(a.w + n - a.d) % n];
            float out_d = out[(a.w + n - a.d) % n];
            float y = -a.g * acc + prev_d + a.g * out_d;
            in[a.w] = acc;
            out[a.w] = y;
            a.w = (a.w + 1) % n;
            acc = y;
        }
        return (1.0f - wet) * x + wet * acc;
    }
};

/* A topology-preserving state-variable filter (Zavalishin). New in both
 * places at once: backend.py _svf is the same arithmetic. `res` 0..0.98. */
struct Svf {
    double ic1 = 0, ic2 = 0;
    enum Mode : uint8_t { Low, High, Band };
    float tick(float x, double cutoff, double res, Mode m, double sr) {
        cutoff = std::clamp(cutoff, 10.0, sr * 0.49);
        double g = std::tan(kPi * cutoff / sr);
        double k = 2.0 - 2.0 * std::clamp(res, 0.0, 0.98);
        double a1 = 1.0 / (1.0 + g * (g + k));
        double a2 = g * a1, a3 = g * a2;
        double v3 = x - ic2;
        double v1 = a1 * ic1 + a2 * v3;
        double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2 * v1 - ic1;
        ic2 = 2 * v2 - ic2;
        double hp = x - k * v1 - v2;
        return (float)(m == Low ? v2 : m == High ? hp : v1);
    }
};

/* A one-pole smoother for gains and controls: reaches ~63% in `tau` seconds. */
struct Smooth {
    float y = 0;
    float coeff(double tau, double sr, int frames) const {
        if (tau <= 0) return 1.0f;
        return (float)(1.0 - std::exp(-(double)frames / (tau * sr)));
    }
};

} // namespace vls::dsp
