/*
 * engine.cpp — the streaming engine (see vls/engine.hpp for the contract).
 *
 * One audio block (≤ kMaxBlock frames):
 *   1. drain the command queue; fire cues that are due
 *   2. smooth every global control toward its target
 *   3. per active instance: smooth its locals; evaluate its bindings (the
 *      control graph, local-first); start notes due in this block (its clock)
 *      and pending event notes; render voices into their generator nodes; run
 *      the processor graph in topological order (each node's input = the sum
 *      of its edges, per port); sum the outputs to the instance's stereo
 *   4. place each instance: (matrix × gain × group gain) onto N channels,
 *      ramped per block; crossfades on live replace
 *   5. master, the tier-3 limiter, per-channel peaks; group levels
 *
 * Nothing in 1–5 locks or allocates: every buffer is sized when the host
 * builds an instance; finished instances go back to the host to be freed.
 */
#include "vls/engine.hpp"

#include "dsp.hpp"
#include "program.hpp"
#include "vls/processor.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>

namespace vls {

namespace {

constexpr int kMaxBlock = 256;
constexpr int kMaxInstances = 256;
constexpr int kMaxControls = 512;
constexpr int kMaxLocals = 32;
constexpr int kMaxGroups = 32;
constexpr int kMaxEvents = 512;
constexpr int kVoices = 128;
constexpr int kPending = 16;
constexpr int kSends = 4;
constexpr int kCueRing = 128;   // per-channel delay line: ~2.6 ms at 48 kHz

struct ChanCue {
    std::array<float, kCueRing> ring{};
    int w = 0;
    float d = 0;      // delay now, samples
    float lp = 0;     // shade state
};
constexpr int kQueue = 4096;
constexpr double kXfadeS = 0.02;

template <class T, int N>
struct Spsc {
    std::array<T, N> buf{};
    std::atomic<uint32_t> head{0}, tail{0};
    bool push(const T& v) {
        uint32_t h = head.load(std::memory_order_relaxed);
        if (h - tail.load(std::memory_order_acquire) >= (uint32_t)N) return false;
        buf[h % N] = v;
        head.store(h + 1, std::memory_order_release);
        return true;
    }
    bool pop(T& v) {
        uint32_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return false;
        v = buf[t % N];
        tail.store(t + 1, std::memory_order_release);
        return true;
    }
};

struct Voice {
    bool on = false;
    bool raw = false;        // a sample-in played as it is: no envelope
    int src = 0;
    double pitch = 60;
    float amp = 0, pan = 0;
    dsp::Env env;
    // oscillator phase, computed as the reference does — f * k / sr from the last
    // frequency change, never accumulated (an accumulated ulp flips a saw's edge)
    double phase0 = 0, f = 0, spos = 0;
    int64_t kosc = 0, k0 = 0;
    int64_t delay = 0;       // samples to wait inside the block it starts in
    int64_t age = 0;
    uint32_t rng = 1;
};

struct Pending {
    int64_t delay = 0;
    float pitch = 0, vel = -1, pan = 0;
};

struct SourceRun {
    size_t cursor = 0;
    double tuning = 0, root = 60, pitch_off = 0, sgain = 1, pan = 0;
    std::array<Pending, kPending> pend{};
    int npend = 0;
};

struct BindRun {
    int expr = -1;
    std::vector<double*> targets;
    std::vector<double> offsets;   // value + offset → target (transpose/pitch deltas)
};

/* One playing copy of a program. Owned by the audio thread while installed. */
struct Instance {
    std::shared_ptr<const Program> prog;
    int slot = -1;
    std::vector<SourceRun> src;
    std::vector<std::unique_ptr<Processor>> proc;   // per node (null: a generator)
    std::vector<float> buf;                         // nodes × 2 × kMaxBlock
    std::vector<float> side;                        // 2 × kMaxBlock
    std::vector<BindRun> binds;
    std::vector<int> ctl_ref;                       // per control name: ≥0 global id, <0 local −(k+1)
    std::array<Voice, kVoices> voices{};
    float fade = 1, fade_step = 0;
    uint32_t rng = 0x9e3779b9u;
};

/* Audio-side per-slot state. */
struct SlotRun {
    Instance* cur = nullptr;
    Instance* old = nullptr;
    int64_t pos = 0;
    bool running = false, autostart = true, active = true, removing = false;
    Clock clock = Clock::Transport;
    bool cue_active = false, cue_start = false;
    int64_t cue_at = 0;
    std::array<float, 2 * kMaxChannels> place{};    // combined gain per (channel, side), last block
    std::array<float, kMaxLocals> local{};
    int locals_seen = 0;
    // a bus's entry: sends accumulate here and its input nodes consume them (a
    // send that arrives after the bus rendered is heard next block)
    std::array<float, 2 * kMaxBlock> bus_in{};
    std::array<float, kSends> send_s{};
    std::array<ChanCue, kMaxChannels> cue{};
    bool once = false;
    bool shared = false;   // SpawnOptions::shared_phase: a Free clock phased by the transport
    double cue_bpm = 0;
    int cue_bpb = 0;
};

/* Host ↔ audio per-slot atomics. */
struct SlotShared {
    std::atomic<float> gain{1};
    std::array<std::atomic<float>, 2 * kMaxChannels> matrix{};
    std::array<std::atomic<float>, kMaxLocals> local_target{};
    std::array<std::atomic<float>, kMaxLocals> local_tau{};
    std::atomic<int> nlocal{0};
    std::atomic<int> group{-1};
    std::atomic<float> peak_l{0}, peak_r{0};
    std::atomic<int64_t> pos{0}, cycle{0};
    std::atomic<bool> running{false}, active{true};
    std::array<std::atomic<int>, kSends> send_to{};      // target slot, -1 none
    std::array<std::atomic<float>, kSends> send_level{};
    std::array<std::atomic<float>, kMaxChannels> ch_delay{}, ch_shade{};   // seconds; Hz (0 open)
};

struct Cmd {
    enum T : uint8_t { Install, Remove, Play, Stop, Seek, Tempo, Cue, Event, Tone, Autostart, Active, Relink } t = Play;
    int slot = -1, id = 0;
    Instance* inst = nullptr;
    double a = 0, b = 0, c = 0, d = 0;
    Clock clock = Clock::Transport;
};

struct Retired {
    Instance* inst = nullptr;
    int freed_slot = -1;   // ≥0: the slot is empty now and may be reused
};

double local_utc_offset_s() {
    std::time_t now = std::time(nullptr);
    std::tm lt{}, gt{};
#ifdef _WIN32
    localtime_s(&lt, &now);
    gmtime_s(&gt, &now);
#else
    localtime_r(&now, &lt);
    gmtime_r(&now, &gt);
#endif
    lt.tm_isdst = 0;
    gt.tm_isdst = 0;
    return std::difftime(std::mktime(&lt), std::mktime(&gt));
}

void add_peak(std::atomic<float>& a, float v) {
    float cur = a.load(std::memory_order_relaxed);
    while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

void default_matrix(int channels, float* m) {
    for (int i = 0; i < 2 * kMaxChannels; ++i) m[i] = 0;
    if (channels == 1) { m[0] = 0.5f; m[1] = 0.5f; }
    else { m[0] = 1; m[3] = 1; }   // L → ch0, R → ch1
}

/* render.py _eval_control's semantics over a flattened expression; `ctl(i)`
 * reads control name i as resolved for this instance. */
template <class Ctl>
double eval_expr(const Program& p, int i, const Ctl& ctl, double hours) {
    const Expr& e = p.exprs[i];
    switch (e.op) {
    case Expr::Const: return e.v;
    case Expr::World: return ctl(e.name);
    case Expr::TimeOfDay: return std::isnan(e.v) ? hours : e.v;
    case Expr::Math: {
        double a = eval_expr(p, e.a, ctl, hours), b = eval_expr(p, e.b, ctl, hours);
        switch (e.code) {
        case 1: return a - b;
        case 2: return a * b;
        case 3: return b != 0 ? a / b : 0.0;
        case 4: return std::min(a, b);
        case 5: return std::max(a, b);
        case 6: return std::pow(a, b);
        case 7: return b != 0 ? a - b * std::floor(a / b) : 0.0;   // Python's floored %
        default: return a + b;
        }
    }
    case Expr::Compare: {
        double a = eval_expr(p, e.a, ctl, hours), b = eval_expr(p, e.b, ctl, hours);
        bool r;
        switch (e.code) {
        case 0: r = a < b; break;
        case 1: r = a <= b; break;
        case 3: r = a >= b; break;
        case 4: r = a == b; break;
        case 5: r = a != b; break;
        default: r = a > b;
        }
        return r ? 1.0 : 0.0;
    }
    case Expr::Map: {
        double x = eval_expr(p, e.a, ctl, hours);
        double t = e.in_max == e.in_min ? 0.0 : (x - e.in_min) / (e.in_max - e.in_min);
        t = std::clamp(t, 0.0, 1.0);
        return e.out_min + t * (e.out_max - e.out_min);
    }
    }
    return 0;
}

double wall_hours(double utc_off) {
    const double now = (double)std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch()).count() + utc_off;
    double h = std::fmod(now / 3600.0, 24.0);
    return h < 0 ? h + 24 : h;
}

} // namespace

struct Engine::Impl {
    // ── host side (guarded by mu) ──────────────────────────────────────────
    mutable std::mutex mu;
    std::mutex push_mu;   // producers only: several host threads may send; audio never takes it
    double sr = 48000;
    int nch = 2;
    struct HostPatch {
        std::string snapshot, base_dir;
        std::shared_ptr<const Program> prog;
        LoadReport report;
    };
    std::map<std::string, HostPatch> patches;
    struct HostSlot {
        std::string name, patch;
        enum State { Free, Live, Draining } state = Free;
        SpawnOptions opt;
        std::vector<std::string> locals;   // local name → index
        std::vector<float> local_val;
    };
    std::array<HostSlot, kMaxInstances> host_slots{};
    std::map<std::string, int> by_name;
    std::vector<ControlInfo> host_controls;
    std::vector<std::string> host_events;
    std::vector<std::string> host_groups;
    std::map<std::string, std::shared_ptr<const Sample>> samples;
    bool tempo_set = false;
    double host_bpm = 120;
    int host_bpb = 4;
    bool loop_slots = true;   // false: one pass (offline reference render)
    std::map<std::string, bool> pending_autostart;   // set_autostart before a name's first load

    // ── shared ─────────────────────────────────────────────────────────────
    Spsc<Cmd, kQueue> cmds;
    Spsc<Retired, 1024> retire;
    std::array<SlotShared, kMaxInstances> slot_shared{};
    std::array<std::atomic<float>, kMaxControls> ctl_target{}, ctl_tau{}, ctl_min{}, ctl_max{};
    std::atomic<int> nctl{0};
    std::array<std::atomic<float>, kMaxGroups> group_gain{}, group_level{};
    std::atomic<bool> playing_a{false};
    std::atomic<int64_t> tpos_a{0};
    std::atomic<int> voices_a{0};
    std::atomic<float> master_target{1};
    std::array<std::atomic<float>, kMaxChannels> peaks{};
    std::atomic<uint64_t> blocks{0};

    // ── audio side ─────────────────────────────────────────────────────────
    std::array<SlotRun, kMaxInstances> slots{};
    std::array<float, kMaxControls> ctl_cur{};
    std::array<float, kMaxGroups> group_s{};
    std::array<float, kMaxGroups> group_peak{}, group_lvl{};   // this block's peak; the decaying level
    int ctl_seen = 0;
    bool playing = false;
    int64_t tpos = 0;
    int64_t grid_origin = 0;   // where the beat grid starts (a cue with a tempo moves it)
    double bpm = 120;
    int bpb = 4;
    float master_s = 1;
    double tone_hz = 0, tone_phase = 0, tone_gain = 0;
    int64_t tone_left = 0, tone_total = 0;
    std::array<float, kMaxChannels * kMaxBlock> mix{};   // planar
    std::array<float, 2 * kMaxBlock> inst_out{};
    double utc_off = local_utc_offset_s();
    double hours = 0;
    int hours_tick = 0;
    std::atomic<double> host_hours{std::numeric_limits<double>::quiet_NaN()};   // set_hours; NaN: the wall clock
    double hours_now() const {
        const double h = host_hours.load(std::memory_order_relaxed);
        return std::isnan(h) ? wall_hours(utc_off) : h;
    }

    Impl() {
        for (auto& g : group_gain) g.store(1);
        for (auto& g : group_s) g = 1;
        float m[2 * kMaxChannels];
        default_matrix(2, m);
        for (auto& s : slot_shared) {
            for (int i = 0; i < 2 * kMaxChannels; ++i) s.matrix[i].store(m[i]);
            for (auto& t : s.send_to) t.store(-1);
        }
    }

    // ═══ host helpers ═══════════════════════════════════════════════════════
    void collect() {
        Retired r;
        while (retire.pop(r)) {
            delete r.inst;
            if (r.freed_slot >= 0 && host_slots[r.freed_slot].state == HostSlot::Draining)
                host_slots[r.freed_slot] = HostSlot{};
        }
    }

    void push(const Cmd& c) {
        std::lock_guard<std::mutex> lk(push_mu);
        // the queue is deep; if a host floods it faster than audio drains,
        // waiting here (host thread) is the honest failure, never the audio thread
        while (!cmds.push(c)) std::this_thread::yield();
    }

    int declare(const ControlDecl& d) {
        for (size_t i = 0; i < host_controls.size(); ++i)
            if (host_controls[i].name == d.name) return (int)i;   // a snapshot never overrides a host's range
        if (host_controls.size() >= (size_t)kMaxControls) return -1;
        ControlInfo c;
        c.name = d.name;
        c.min = (float)std::min(d.min, d.max);
        c.max = (float)std::max(d.min, d.max);
        c.smooth_s = (float)d.smooth_s;
        c.value = std::clamp((float)d.initial, c.min, c.max);
        const int id = (int)host_controls.size();
        ctl_target[id].store(c.value, std::memory_order_relaxed);
        ctl_tau[id].store(c.smooth_s, std::memory_order_relaxed);
        ctl_min[id].store(c.min, std::memory_order_relaxed);
        ctl_max[id].store(c.max, std::memory_order_relaxed);
        host_controls.push_back(c);
        nctl.store(id + 1, std::memory_order_release);
        return id;
    }

    int event(const std::string& name) {
        for (size_t i = 0; i < host_events.size(); ++i)
            if (host_events[i] == name) return (int)i;
        if (host_events.size() >= (size_t)kMaxEvents) return -1;
        host_events.push_back(name);
        return (int)host_events.size() - 1;
    }

    int group(const std::string& name) {
        if (name.empty()) return -1;
        for (size_t i = 0; i < host_groups.size(); ++i)
            if (host_groups[i] == name) return (int)i;
        if (host_groups.size() >= (size_t)kMaxGroups) return -1;
        host_groups.push_back(name);
        return (int)host_groups.size() - 1;
    }

    std::shared_ptr<const Sample> sample(const std::string& path, const std::string& base_dir, std::string& err) {
        namespace fs = std::filesystem;
        std::vector<fs::path> cands;
        fs::path p = utf8_path(path);
        cands.push_back(p);
        if (p.is_relative() && !base_dir.empty()) cands.push_back(utf8_path(base_dir) / p);
        if (const char* roots = std::getenv("VLS_LIBRARY_PATH")) {
#ifdef _WIN32
            const char sep = ';';
#else
            const char sep = ':';
#endif
            std::string all = roots;
            size_t b = 0;
            while (b <= all.size()) {
                size_t e = all.find(sep, b);
                if (e == std::string::npos) e = all.size();
                if (e > b) {
                    fs::path root = utf8_path(all.substr(b, e - b));
                    cands.push_back(root / p);
                    for (const char* ext : {".wav", ".flac", ".mp3", ".ogg"}) cands.push_back(root / utf8_path(path + ext));
                }
                b = e + 1;
            }
        }
        for (const fs::path& c : cands) {
            std::error_code ec;
            if (!fs::is_regular_file(c, ec)) continue;
            const std::string key = path_utf8(c);
            auto hit = samples.find(key);
            if (hit != samples.end()) return hit->second;
            auto s = std::make_shared<Sample>();
            if (!read_audio_file(key, *s, err)) return nullptr;
            if (samples.size() > 256) samples.clear();
            samples[key] = s;
            return s;
        }
        err = "sample '" + path + "' not found (tried it as given" +
              std::string(base_dir.empty() ? "" : ", beside the project") + ", and under VLS_LIBRARY_PATH)";
        return nullptr;
    }

    std::shared_ptr<const Program> compile(const std::string& json, const std::string& base_dir, LoadReport& rep) {
        Resolvers r;
        r.event = [&](const std::string& n) { return event(n); };
        r.sample = [&](const std::string& path, std::string& err) { return sample(path, base_dir, err); };
        std::string err;
        auto prog = build_program(json, sr, r, err);
        if (!prog) { rep.error = err; return nullptr; }
        for (const ControlDecl& d : prog->controls) declare(d);
        rep.ok = true;
        rep.sources = (int)prog->sources.size();
        rep.nodes = (int)prog->nodes.size();
        rep.outputs = (int)prog->outputs.size();
        rep.bindings = (int)prog->bindings.size();
        for (const SourceSpec& s : prog->sources) rep.triggers += s.trigger_event >= 0;
        rep.cycle_s = (double)prog->cycle / sr;
        rep.controls = prog->control_names;
        rep.events = prog->events;
        rep.warnings = prog->warnings;
        return prog;
    }

    /* A runnable copy of `prog` for `slot`: processors, buffers, bindings, and
     * each control name resolved local-first against the slot's locals. */
    Instance* instantiate(const std::shared_ptr<const Program>& prog, int slot, std::vector<std::string>* warnings) {
        auto* in = new Instance;
        in->prog = prog;
        in->slot = slot;
        const Program& p = *prog;
        in->src.resize(p.sources.size());
        for (size_t i = 0; i < p.sources.size(); ++i) {
            in->src[i].tuning = p.sources[i].tuning;
            in->src[i].root = p.sources[i].root;
            in->src[i].sgain = p.sources[i].sgain;
            in->src[i].pan = p.sources[i].pan;
        }
        in->proc.resize(p.nodes.size());
        for (size_t i = 0; i < p.nodes.size(); ++i) {
            const NodeSpec& n = p.nodes[i];
            if (n.info) {
                in->proc[i] = n.info->make(n.params);
                in->proc[i]->prepare(sr);
            }
        }
        in->buf.assign(p.nodes.size() * 2 * kMaxBlock, 0.0f);
        in->side.assign(2 * kMaxBlock, 0.0f);
        const HostSlot& hs = host_slots[slot];
        in->ctl_ref.resize(p.control_names.size());
        for (size_t i = 0; i < p.control_names.size(); ++i) {
            const std::string& name = p.control_names[i];
            int ref = INT32_MIN;
            for (size_t k = 0; k < hs.locals.size(); ++k)
                if (hs.locals[k] == name) ref = -(int)k - 1;
            if (ref == INT32_MIN) {
                ControlDecl d;
                d.name = name;
                ref = declare(d);
            }
            in->ctl_ref[i] = ref;
        }
        for (const BindingSpec& b : p.bindings) {
            BindRun br;
            br.expr = b.expr;
            auto add = [&](double* t, double off = 0) { if (t) { br.targets.push_back(t); br.offsets.push_back(off); } };
            for (size_t i = 0; i < p.sources.size(); ++i) {
                const SourceSpec& s = p.sources[i];
                SourceRun& run = in->src[i];
                if (s.generator == b.node) {
                    if (b.field == "tuning") add(&run.tuning);
                    else if (b.field == "root") add(&run.root);
                    else if (b.field == "pan") add(&run.pan);
                }
                if (!s.sample_node.empty() && s.sample_node == b.node && b.field == "gain") add(&run.sgain);
                if (!s.sequencer.empty() && s.sequencer == b.node) {
                    if (b.field == "transpose") add(&run.pitch_off, -s.seq_transpose);
                    else if (b.field == "pitch" && s.trigger_event >= 0) add(&run.pitch_off, -s.trigger_pitch);
                }
            }
            for (size_t i = 0; i < p.nodes.size(); ++i)
                if (in->proc[i] && p.nodes[i].id == b.node) add(in->proc[i]->param(b.field));
            if (br.targets.empty()) {
                if (warnings)
                    warnings->push_back("binding " + b.node + "." + b.field +
                                        " reaches nothing this engine can move live: ignored");
                continue;
            }
            in->binds.push_back(std::move(br));
        }
        // bound params start where their controls already are (no first-block jump)
        if (!in->binds.empty()) {
            const SlotShared& sh = slot_shared[slot];
            auto ctl = [&](int name) -> double {
                const int ref = in->ctl_ref[name];
                if (ref >= 0) return ctl_target[ref].load(std::memory_order_relaxed);
                return sh.local_target[-ref - 1].load(std::memory_order_relaxed);
            };
            const double h = hours_now();
            for (BindRun& b : in->binds) {
                const double v = eval_expr(p, b.expr, ctl, h);
                for (size_t t = 0; t < b.targets.size(); ++t) *b.targets[t] = v + b.offsets[t];
            }
            // processors ramp from where they were; start them where the bindings put them
            for (auto& pr : in->proc) if (pr) pr->reset();
        }
        return in;
    }

    int free_slot() {
        for (int i = 0; i < kMaxInstances; ++i)
            if (host_slots[i].state == HostSlot::Free) return i;
        return -1;
    }

    void install(int slot, Instance* in) {
        Cmd c;
        c.t = Cmd::Install;
        c.slot = slot;
        c.inst = in;
        c.a = host_slots[slot].opt.autostart ? 1 : 0;
        c.b = host_slots[slot].opt.active ? 1 : 0;
        c.clock = host_slots[slot].opt.clock;
        c.d = host_slots[slot].opt.once ? 1 : 0;
        c.c = host_slots[slot].opt.start_s;
        c.id = host_slots[slot].opt.shared_phase ? 1 : 0;
        push(c);
    }

    void adopt_tempo(const Program& p) {
        if (tempo_set) return;
        bool first = true;
        for (const HostSlot& s : host_slots) if (s.state == HostSlot::Live) first = false;
        if (!first) return;
        host_bpm = p.bpm;
        host_bpb = p.beats_per_bar;
        Cmd t;
        t.t = Cmd::Tempo;
        t.a = host_bpm;
        t.b = host_bpb;
        push(t);
    }

    int64_t grid(Quantize q) const {   // audio thread
        const double beat = 60.0 / std::max(bpm, 1.0) * sr;
        switch (q) {
        case Quantize::Sixteenth: return (int64_t)std::llround(beat / 4);
        case Quantize::Eighth: return (int64_t)std::llround(beat / 2);
        case Quantize::Beat: return (int64_t)std::llround(beat);
        case Quantize::Bar: return (int64_t)std::llround(beat * bpb);
        default: return 0;
        }
    }
    int64_t until(Quantize q) const {
        const int64_t g = grid(q);
        if (!playing || g <= 0) return 0;
        const int64_t rel = tpos - grid_origin;
        return ((rel + g - 1) / g) * g - rel;
    }

    // ═══ audio thread ═══════════════════════════════════════════════════════
    void reset_cursors(SlotRun& s) {
        if (!s.cur) return;
        const Program& p = *s.cur->prog;
        for (size_t i = 0; i < p.sources.size(); ++i) {
            const auto& n = p.sources[i].notes;
            s.cur->src[i].cursor = (size_t)(std::lower_bound(n.begin(), n.end(), s.pos,
                [](const NoteEv& e, int64_t v) { return e.start < v; }) - n.begin());
        }
    }

    void release_all(Instance* in) {
        if (!in) return;
        const int64_t ramp = std::max<int64_t>((int64_t)(dsp::kDeclickS * sr), 1);
        for (Voice& v : in->voices) {
            if (!v.on || v.raw) continue;
            if (in->prog->sources[v.src].env.legacy) v.env.gate = std::min(v.env.gate, v.env.k + ramp);
            else v.env.release();
        }
    }

    Voice* start_voice(Instance* in, int si, int64_t delay, double pitch, float vel, float pan_add, int64_t len, bool raw) {
        const SourceSpec& s = in->prog->sources[si];
        Voice* v = nullptr;
        for (Voice& c : in->voices) if (!c.on) { v = &c; break; }
        if (!v) {   // steal the oldest
            v = &in->voices[0];
            for (Voice& c : in->voices) if (c.age > v->age) v = &c;
        }
        *v = Voice{};
        v->on = true;
        v->raw = raw;
        v->src = si;
        v->pitch = pitch;
        v->pan = pan_add;
        v->delay = delay;
        v->env.gate = len;
        in->rng = in->rng * 1664525u + 1013904223u;
        v->rng = in->rng | 1u;
        v->amp = s.kind == SourceSpec::Osc ? 0.5f * vel / 127.0f : vel / 127.0f;
        if (s.kind == SourceSpec::Sampler && s.sample && s.env.legacy) {
            // the reference cuts a sampler note at whichever ends first: the note or the sample
            const double step = std::pow(2.0, (pitch - s.root) / 12.0) * s.sample->rate / sr;
            if (step > 0) v->env.gate = std::min<int64_t>(len, (int64_t)(s.sample->data.size() / step));
        }
        return v;
    }

    /* The notes already sounding at s.pos (after a seek, or a spawn part-way into its cycle), started where they
     * would be by now: an oscillator at its phase, a sample at its frame, an envelope at its age. A machine that
     * joins a shared clock then hears what one that was there all along hears; only the tails of what it missed
     * (a release, a reverb) are not there (2026-11-25). Notes that wrap the cycle's end are not rejoined. */
    void join_in_progress(SlotRun& s) {
        Instance* in = s.cur;
        if (!in || s.pos <= 0) return;
        const Program& p = *in->prog;
        if (p.cycle <= 0) return;
        for (size_t i = 0; i < p.sources.size(); ++i) {
            const SourceSpec& sp = p.sources[i];
            const SourceRun& run = in->src[i];
            if (sp.kind == SourceSpec::Silent || sp.node < 0) continue;
            if (sp.kind == SourceSpec::SampleIn) {   // a whole sample from the cycle's top: part-way through it
                if (!sp.sample || sp.sample->rate <= 0) continue;
                const int64_t len = (int64_t)(sp.sample->data.size() * sr / sp.sample->rate) + 1;
                if (s.pos >= len) continue;
                Voice* v = start_voice(in, (int)i, 0, 60, 127, 0, len, true);
                v->spos = (double)s.pos * sp.sample->rate / sr;
                v->age = s.pos;
                continue;
            }
            for (const NoteEv& e : sp.notes) {
                if (e.start >= s.pos) break;   // sorted by start
                const int64_t off = s.pos - e.start;
                if (off >= e.len) continue;
                Voice* v = start_voice(in, (int)i, 0, e.pitch, e.vel, 0, e.len, false);
                v->env.k = off;
                v->age = off;
                if (sp.kind == SourceSpec::Osc) {
                    v->f = dsp::midi_hz(e.pitch + run.pitch_off + run.tuning);   // so the first block does not re-anchor
                    v->kosc = off;
                    v->k0 = 0;
                } else if (sp.sample && sp.sample->rate > 0) {
                    const double step = std::pow(2.0, (e.pitch + run.pitch_off - run.root) / 12.0) * sp.sample->rate / sr;
                    v->spos = (double)off * step;
                }
            }
        }
    }

    /* Notes due in [pos, pos+n) of this slot's cycle, wrapping (looping is the
     * default posture). With `fire` false the clock only advances (virtual). */
    void schedule(SlotRun& s, int n, bool fire) {
        Instance* in = s.cur;
        const Program& p = *in->prog;
        if (p.cycle <= 0) return;
        int64_t pos = s.pos;
        int off = 0, left = n;
        while (left > 0) {
            if (pos >= p.cycle) {
                if (!loop_slots || s.once) { s.running = s.running && !s.once; break; }
                pos = 0;
                for (auto& r : in->src) r.cursor = 0;
            }
            const int seg = (int)std::min<int64_t>(left, p.cycle - pos);
            for (size_t i = 0; i < p.sources.size(); ++i) {
                const SourceSpec& sp = p.sources[i];
                SourceRun& run = in->src[i];
                if (sp.kind == SourceSpec::Silent || sp.node < 0) continue;
                if (sp.kind == SourceSpec::SampleIn) {
                    if (pos == 0 && sp.sample && fire)
                        start_voice(in, (int)i, off, 60, 127, 0,
                                    (int64_t)(sp.sample->data.size() * sr / sp.sample->rate) + 1, true);
                    continue;
                }
                while (run.cursor < sp.notes.size() && sp.notes[run.cursor].start < pos + seg) {
                    const NoteEv& e = sp.notes[run.cursor++];
                    if (e.start < pos || !fire) continue;
                    start_voice(in, (int)i, off + (e.start - pos), e.pitch, e.vel, 0, e.len, false);
                }
            }
            pos += seg;
            off += seg;
            left -= seg;
        }
        s.pos = pos;
    }

    /* The instance's stereo for this block, into inst_out (added). */
    void render_instance(Instance* in, SlotRun& s, int n, bool events) {
        const Program& p = *in->prog;
        const SlotShared& sh = slot_shared[in->slot];
        // bindings: the control graph, local-first, per block
        if (!in->binds.empty()) {
            auto ctl = [&](int name) -> double {
                const int ref = in->ctl_ref[name];
                return ref >= 0 ? (double)ctl_cur[ref] : (double)s.local[-ref - 1];
            };
            for (BindRun& b : in->binds) {
                const double v = eval_expr(p, b.expr, ctl, hours);
                for (size_t t = 0; t < b.targets.size(); ++t) *b.targets[t] = v + b.offsets[t];
            }
        }
        (void)sh;
        if (events) {
            for (size_t i = 0; i < in->src.size(); ++i) {
                SourceRun& run = in->src[i];
                const SourceSpec& sp = p.sources[i];
                for (int k = 0; k < run.npend;) {
                    Pending& pe = run.pend[k];
                    if (pe.delay < n) {
                        const float vel = pe.vel >= 0 ? std::clamp(pe.vel, 0.0f, 1.0f) * 127.0f : sp.trigger_vel;
                        start_voice(in, (int)i, pe.delay, sp.trigger_pitch + pe.pitch, vel, pe.pan, sp.trigger_len, false);
                        run.pend[k] = run.pend[--run.npend];
                    } else {
                        pe.delay -= n;
                        ++k;
                    }
                }
            }
        }
        // a bus's input nodes: what was sent to it
        if (p.has_input)
            for (size_t k = 0; k < p.nodes.size(); ++k)
                if (p.nodes[k].input) {
                    float* b = in->buf.data() + k * 2 * kMaxBlock;
                    std::copy(s.bus_in.begin(), s.bus_in.begin() + n, b);
                    std::copy(s.bus_in.begin() + kMaxBlock, s.bus_in.begin() + kMaxBlock + n, b + kMaxBlock);
                }
        // generators start silent; voices add into their node's buffer
        for (const SourceSpec& sp : p.sources)
            if (sp.node >= 0) {
                float* b = in->buf.data() + (size_t)sp.node * 2 * kMaxBlock;
                std::fill(b, b + n, 0.0f);
                std::fill(b + kMaxBlock, b + kMaxBlock + n, 0.0f);
            }
        const int64_t ramp = std::max<int64_t>((int64_t)(dsp::kDeclickS * sr), 1);
        int live = 0;
        for (Voice& v : in->voices) {
            if (!v.on) continue;
            ++live;
            const SourceSpec& sp = p.sources[v.src];
            const SourceRun& run = in->src[v.src];
            if (sp.node < 0) { v.on = false; continue; }
            float* L = in->buf.data() + (size_t)sp.node * 2 * kMaxBlock;
            float* R = L + kMaxBlock;
            const double pan = std::clamp(run.pan + v.pan, -1.0, 1.0);
            const float gl = (float)std::min(1.0, 1.0 - pan), gr = (float)std::min(1.0, 1.0 + pan);
            const double pitch = v.pitch + run.pitch_off;
            int i = 0;
            if (v.delay > 0) {
                if (v.delay >= n) { v.delay -= n; continue; }
                i = (int)v.delay;
                v.delay = 0;
            }
            if (sp.kind == SourceSpec::Osc) {
                const double f = dsp::midi_hz(pitch + run.tuning);
                if (f != v.f) {   // a live tuning/transpose moved it: re-anchor, continuously
                    v.phase0 += v.f * (double)(v.kosc - v.k0) / sr;
                    v.k0 = v.kosc;
                    v.f = f;
                }
                for (; i < n; ++i) {
                    const float e = v.env.next(sp.env, sr, ramp);
                    if (v.env.done) { v.on = false; break; }
                    const double phase = v.phase0 + v.f * (double)(v.kosc - v.k0) / sr;
                    const float x = v.amp * e * dsp::osc(sp.wave, phase, v.rng);
                    ++v.kosc;
                    L[i] += x * gl;
                    R[i] += x * gr;
                }
            } else if (sp.sample) {
                const auto& d = sp.sample->data;
                const double ratio = (double)sp.sample->rate / sr;
                const double step = v.raw ? ratio : std::pow(2.0, (pitch - run.root) / 12.0) * ratio;
                const float g = (float)run.sgain;
                for (; i < n; ++i) {
                    float e = 1.0f;
                    if (!v.raw) {
                        e = v.env.next(sp.env, sr, ramp);
                        if (v.env.done) { v.on = false; break; }
                    }
                    const size_t i0 = (size_t)v.spos;
                    if (i0 + 1 >= d.size()) {
                        if (i0 < d.size()) { const float x = v.amp * g * e * d[i0]; L[i] += x * gl; R[i] += x * gr; }
                        v.on = false;
                        break;
                    }
                    const double fr = v.spos - (double)i0;
                    const float smp = (float)(d[i0] + (d[i0 + 1] - d[i0]) * fr);
                    const float x = (v.raw ? g : v.amp * g * e) * smp;
                    v.spos += step;
                    L[i] += x * gl;
                    R[i] += x * gr;
                }
            } else {
                v.on = false;
            }
            ++v.age;
        }
        voices_a.fetch_add(live, std::memory_order_relaxed);

        // the processor graph, in topological order
        for (size_t k = 0; k < p.nodes.size(); ++k) {
            const NodeSpec& nd = p.nodes[k];
            if (!in->proc[k]) continue;   // a generator (its voices) or an input (its sends)
            float* L = in->buf.data() + k * 2 * kMaxBlock;
            float* R = L + kMaxBlock;
            std::fill(L, L + n, 0.0f);
            std::fill(R, R + n, 0.0f);
            for (int src : nd.in_main) {
                const float* a = in->buf.data() + (size_t)src * 2 * kMaxBlock;
                for (int i = 0; i < n; ++i) { L[i] += a[i]; R[i] += a[kMaxBlock + i]; }
            }
            const float* sL = nullptr;
            const float* sR = nullptr;
            if (!nd.in_side.empty()) {
                float* S = in->side.data();
                std::fill(S, S + 2 * kMaxBlock, 0.0f);
                for (int src : nd.in_side) {
                    const float* a = in->buf.data() + (size_t)src * 2 * kMaxBlock;
                    for (int i = 0; i < n; ++i) { S[i] += a[i]; S[kMaxBlock + i] += a[kMaxBlock + i]; }
                }
                sL = S;
                sR = S + kMaxBlock;
            }
            in->proc[k]->process(L, R, n, sL, sR);
        }
        // every output reaches the instance's stereo, through the crossfade
        for (int o : p.outputs) {
            const float* b = in->buf.data() + (size_t)o * 2 * kMaxBlock;
            for (int i = 0; i < n; ++i) {
                float f = in->fade;
                if (in->fade_step != 0) f = std::clamp(in->fade + in->fade_step * (float)(i + 1), 0.0f, 1.0f);
                inst_out[2 * i] += b[i] * f;
                inst_out[2 * i + 1] += b[kMaxBlock + i] * f;
            }
        }
        if (in->fade_step != 0) {
            in->fade = std::clamp(in->fade + in->fade_step * (float)n, 0.0f, 1.0f);
            if (in->fade >= 1.0f && in->fade_step > 0) { in->fade = 1; in->fade_step = 0; }
        }
    }

    void render_slot(int idx, int n) {
        SlotRun& s = slots[idx];
        SlotShared& sh = slot_shared[idx];
        // locals: newly declared ones start where the host put them; all smooth
        const int nl = sh.nlocal.load(std::memory_order_acquire);
        for (; s.locals_seen < nl; ++s.locals_seen) s.local[s.locals_seen] = sh.local_target[s.locals_seen].load(std::memory_order_relaxed);
        for (int i = 0; i < nl; ++i) {
            const float tau = sh.local_tau[i].load(std::memory_order_relaxed);
            const float t = sh.local_target[i].load(std::memory_order_relaxed);
            const float k = tau <= 0 ? 1.0f : (float)(1.0 - std::exp(-(double)n / (tau * sr)));
            s.local[i] += (t - s.local[i]) * k;
        }
        const bool clocked = s.running && (s.clock == Clock::Free || playing);
        if (!s.active) {   // virtual: the clock runs, nothing renders
            if (s.cur && clocked) schedule(s, n, false);
            sh.pos.store(s.pos, std::memory_order_relaxed);
            return;
        }
        std::fill(inst_out.begin(), inst_out.begin() + 2 * n, 0.0f);
        if (s.cur) {
            if (clocked) schedule(s, n, true);
            render_instance(s.cur, s, n, true);
        }
        if (s.cur && s.cur->prog->has_input) {   // consumed: the next block's sends start from silence
            std::fill(s.bus_in.begin(), s.bus_in.begin() + n, 0.0f);
            std::fill(s.bus_in.begin() + kMaxBlock, s.bus_in.begin() + kMaxBlock + n, 0.0f);
        }
        if (s.old) {
            render_instance(s.old, s, n, false);
            if (s.old->fade <= 0.0f) {
                const bool empty = !s.cur;
                if (retire.push({s.old, empty ? idx : -1})) {
                    s.old = nullptr;
                    if (empty) { s.removing = false; sh.running.store(false); }
                }
            }
        }
        // placement: matrix × gain × group gain, ramped across the block
        const float gain = sh.gain.load(std::memory_order_relaxed);
        const int grp = sh.group.load(std::memory_order_relaxed);
        const float gg = grp >= 0 ? group_s[grp] : 1.0f;
        float pl = 0, pr = 0;
        for (int i = 0; i < n; ++i) {
            pl = std::max(pl, std::fabs(inst_out[2 * i]) * gain);
            pr = std::max(pr, std::fabs(inst_out[2 * i + 1]) * gain);
        }
        if (grp >= 0) group_peak[grp] = std::max(group_peak[grp], std::max(pl, pr));
        for (int c = 0; c < nch; ++c) {
            const float gl1 = sh.matrix[2 * c].load(std::memory_order_relaxed) * gain * gg;
            const float gr1 = sh.matrix[2 * c + 1].load(std::memory_order_relaxed) * gain * gg;
            const float gl0 = s.place[2 * c], gr0 = s.place[2 * c + 1];
            s.place[2 * c] = gl1;
            s.place[2 * c + 1] = gr1;
            ChanCue& q = s.cue[c];
            const float dt = std::clamp(sh.ch_delay[c].load(std::memory_order_relaxed) * (float)sr, 0.0f, (float)(kCueRing - 2));
            const float shade = sh.ch_shade[c].load(std::memory_order_relaxed);
            const bool cues = dt > 0 || q.d > 0.01f || shade > 0;
            if (gl0 == 0 && gl1 == 0 && gr0 == 0 && gr1 == 0 && !cues) continue;
            float* out = mix.data() + (size_t)c * kMaxBlock;
            if (!cues) {
                for (int i = 0; i < n; ++i) {
                    const float t = (float)(i + 1) / (float)n;
                    out[i] += inst_out[2 * i] * (gl0 + (gl1 - gl0) * t) + inst_out[2 * i + 1] * (gr0 + (gr1 - gr0) * t);
                }
                continue;
            }
            // an ear's cues: a fractional delay (ramped) and a one-pole shade
            const float a = shade > 0 ? (float)(1.0 - std::exp(-2.0 * dsp::kPi * std::min((double)shade, sr * 0.45) / sr)) : 1.0f;
            const float d0 = q.d;
            for (int i = 0; i < n; ++i) {
                const float t = (float)(i + 1) / (float)n;
                const float x = inst_out[2 * i] * (gl0 + (gl1 - gl0) * t) + inst_out[2 * i + 1] * (gr0 + (gr1 - gr0) * t);
                q.ring[q.w] = x;
                const float d = d0 + (dt - d0) * t;
                const float rp = (float)q.w - d;
                const float rpos = rp < 0 ? rp + kCueRing : rp;
                const int i0 = (int)rpos;
                const float fr = rpos - (float)i0;
                const float y = q.ring[i0 % kCueRing] * (1 - fr) + q.ring[(i0 + 1) % kCueRing] * fr;
                q.lp += a * (y - q.lp);
                out[i] += q.lp;
                q.w = (q.w + 1) % kCueRing;
            }
            q.d = dt;
        }
        // sends: this instance's sound (after its gain and its group's) into buses, ramped
        for (int k = 0; k < kSends; ++k) {
            const int to = sh.send_to[k].load(std::memory_order_relaxed);
            const float l1 = to >= 0 ? sh.send_level[k].load(std::memory_order_relaxed) * gain * gg : 0.0f;
            const float l0 = s.send_s[k];
            s.send_s[k] = l1;
            if (to < 0 || to == idx || (l0 == 0 && l1 == 0)) continue;
            SlotRun& bus = slots[to];
            if (!bus.cur || !bus.cur->prog->has_input) continue;
            for (int i = 0; i < n; ++i) {
                const float l = l0 + (l1 - l0) * (float)(i + 1) / (float)n;
                bus.bus_in[i] += inst_out[2 * i] * l;
                bus.bus_in[kMaxBlock + i] += inst_out[2 * i + 1] * l;
            }
        }
        add_peak(sh.peak_l, pl);
        add_peak(sh.peak_r, pr);
        sh.pos.store(s.pos, std::memory_order_relaxed);
        sh.running.store(s.running, std::memory_order_relaxed);
    }

    void apply(const Cmd& c) {
        switch (c.t) {
        case Cmd::Install: {
            SlotRun& s = slots[c.slot];
            const bool fresh = !s.cur && !s.old;
            if (s.old && retire.push({s.old, -1})) s.old = nullptr;
            if (s.cur && !s.old) {
                s.old = s.cur;
                s.old->fade = 1.0f;
                s.old->fade_step = -1.0f / (float)(kXfadeS * sr);
                c.inst->fade = 0.0f;
                c.inst->fade_step = 1.0f / (float)(kXfadeS * sr);
            } else if (s.cur) {
                retire.push({s.cur, -1});
            }
            if (fresh) {   // a new instance: its own clock, its placement from the start (no blip)
                s.bus_in.fill(0.0f);
                s.send_s.fill(0.0f);
                s.once = c.d != 0;
                for (int ch = 0; ch < kMaxChannels; ++ch) {
                    s.cue[ch] = ChanCue{};
                    s.cue[ch].d = std::clamp(slot_shared[c.slot].ch_delay[ch].load() * (float)sr, 0.0f, (float)(kCueRing - 2));
                }
                s.pos = std::isfinite(c.c) ? (int64_t)std::llround(c.c * sr) : 0;   // where its clock begins
                s.shared = c.id != 0;
                if (s.shared) s.pos += tpos;   // on the shared clock: the transport's phase
                s.autostart = c.a != 0;
                s.active = c.b != 0;
                s.clock = c.clock;
                s.removing = false;
                s.cue_active = false;
                s.locals_seen = 0;
                s.running = s.clock == Clock::Free && s.autostart;
                const SlotShared& sh = slot_shared[c.slot];
                const float gain = sh.gain.load(std::memory_order_relaxed);
                const int grp = sh.group.load(std::memory_order_relaxed);
                const float gg = grp >= 0 ? group_s[grp] : 1.0f;
                for (int m = 0; m < 2 * kMaxChannels; ++m) s.place[m] = sh.matrix[m].load(std::memory_order_relaxed) * gain * gg;
            }
            s.cur = c.inst;
            if (s.cur->prog->cycle > 0) s.pos = ((s.pos % s.cur->prog->cycle) + s.cur->prog->cycle) % s.cur->prog->cycle;
            else s.pos = 0;
            reset_cursors(s);
            if (fresh && s.running && s.pos > 0) join_in_progress(s);   // spawned part-way (start_s, shared_phase)
            slot_shared[c.slot].cycle.store(s.cur->prog->cycle, std::memory_order_relaxed);
            break;
        }
        case Cmd::Remove: {
            SlotRun& s = slots[c.slot];
            if (s.old && retire.push({s.old, -1})) s.old = nullptr;
            if (s.cur) {
                release_all(s.cur);
                s.old = s.cur;
                s.old->fade = 1.0f;
                s.old->fade_step = -1.0f / (float)(kXfadeS * sr);
                s.cur = nullptr;
                s.removing = true;
            } else {
                retire.push({nullptr, c.slot});
            }
            s.running = false;
            s.active = true;   // a draining tail is heard even if it was virtual
            break;
        }
        case Cmd::Play:
            playing = true;
            tpos = 0;
            grid_origin = 0;
            for (SlotRun& s : slots) {
                if (!s.cur || !s.autostart || s.clock != Clock::Transport) continue;
                s.running = true;
                s.pos = 0;
                reset_cursors(s);
            }
            break;
        case Cmd::Stop:
            playing = false;
            for (SlotRun& s : slots) {
                if (s.clock != Clock::Transport) continue;
                s.running = false;
                s.cue_active = false;
                release_all(s.cur);
            }
            break;
        case Cmd::Seek:
            tpos = (int64_t)std::llround(c.a * sr);   // the transport and its grid go too: quantised things land on the beat
            grid_origin = 0;
            for (SlotRun& s : slots) {
                if (!s.cur || (s.clock != Clock::Transport && !s.shared)) continue;   // and the shared-phase Free ones
                const int64_t cyc = s.cur->prog->cycle;
                const int64_t at = (int64_t)(c.a * sr);
                s.pos = cyc > 0 ? ((at % cyc) + cyc) % cyc : 0;
                release_all(s.cur);
                reset_cursors(s);
                if (s.running) join_in_progress(s);   // what is sounding there, from where it would be
            }
            break;
        case Cmd::Tempo:
            if (c.a > 0) bpm = c.a;
            if (c.b > 0) bpb = (int)c.b;
            break;
        case Cmd::Cue: {
            SlotRun& s = slots[c.slot];
            if (!s.cur) break;
            const bool start = c.a != 0;
            if (start && !playing && s.clock == Clock::Transport) {   // a cue on a silent transport starts it
                playing = true;
                tpos = 0;
                grid_origin = 0;
                if (c.b > 0) bpm = c.b;
                if (c.c > 0) bpb = (int)c.c;
                s.running = true;
                s.pos = 0;
                reset_cursors(s);
                s.cue_active = false;
                break;
            }
            s.cue_active = true;
            s.cue_start = start;
            s.cue_at = tpos + until((Quantize)c.id);
            s.cue_bpm = start ? c.b : 0;
            s.cue_bpb = start ? (int)c.c : 0;
            break;
        }
        case Cmd::Event: {
            for (int si = 0; si < kMaxInstances; ++si) {
                if (c.slot >= 0 && si != c.slot) continue;
                Instance* in = slots[si].cur;
                if (!in || !slots[si].active) continue;
                const Program& p = *in->prog;
                for (size_t i = 0; i < p.sources.size(); ++i) {
                    if (p.sources[i].trigger_event != c.id) continue;
                    SourceRun& run = in->src[i];
                    if (run.npend >= kPending) continue;   // a flood: the oldest keep their place
                    Pending& pe = run.pend[run.npend++];
                    pe.delay = until(p.sources[i].trigger_q);
                    pe.vel = (float)c.a;
                    pe.pitch = (float)c.b;
                    pe.pan = (float)c.c;
                }
            }
            break;
        }
        case Cmd::Tone:
            tone_hz = c.a;
            tone_total = tone_left = (int64_t)(c.b * sr);
            tone_gain = c.c;
            tone_phase = 0;
            break;
        case Cmd::Autostart:
            slots[c.slot].autostart = c.a != 0;
            break;
        case Cmd::Active: {
            SlotRun& s = slots[c.slot];
            const bool on = c.a != 0;
            if (on == s.active || s.removing) break;
            s.active = on;
            slot_shared[c.slot].active.store(on, std::memory_order_relaxed);
            if (s.cur) {
                if (!on) {   // going virtual: silence now, memory forgotten
                    for (Voice& v : s.cur->voices) v.on = false;
                    for (auto& pr : s.cur->proc) if (pr) pr->reset();
                    for (auto& r : s.cur->src) r.npend = 0;
                } else {
                    reset_cursors(s);
                    for (int m = 0; m < 2 * kMaxChannels; ++m) s.place[m] = 0;   // fade the return in
                }
            }
            break;
        }
        case Cmd::Relink: {
            SlotRun& s = slots[c.slot];
            for (Instance* in : {s.cur, s.old})
                if (in && c.id >= 0 && c.id < (int)in->ctl_ref.size()) in->ctl_ref[c.id] = (int)c.a;
            break;
        }
        }
    }

    int cue_cut(int n) const {
        if (!playing) return n;
        int cut = n;
        for (const SlotRun& s : slots) {
            if (!s.cue_active) continue;
            const int64_t d = s.cue_at - tpos;
            if (d > 0 && d < cut) cut = (int)d;
        }
        return cut;
    }

    void fire_cues() {
        for (SlotRun& s : slots) {
            if (!s.cue_active || s.cue_at > tpos) continue;
            s.cue_active = false;
            if (s.cue_start) {
                s.running = true;
                s.pos = 0;
                reset_cursors(s);
                if (s.cue_bpm > 0) {   // a new piece takes the transport: its tempo, its grid from here
                    bpm = s.cue_bpm;
                    if (s.cue_bpb > 0) bpb = s.cue_bpb;
                    grid_origin = tpos;
                }
            } else {
                s.running = false;
                release_all(s.cur);
            }
        }
    }

    void block(float* out, int n) {
        Cmd c;
        while (cmds.pop(c)) apply(c);
        fire_cues();

        const int nc = nctl.load(std::memory_order_acquire);
        for (; ctl_seen < nc; ++ctl_seen) ctl_cur[ctl_seen] = ctl_target[ctl_seen].load(std::memory_order_relaxed);
        for (int i = 0; i < nc; ++i) {
            const float tau = ctl_tau[i].load(std::memory_order_relaxed);
            const float t = ctl_target[i].load(std::memory_order_relaxed);
            const float k = tau <= 0 ? 1.0f : (float)(1.0 - std::exp(-(double)n / (tau * sr)));
            ctl_cur[i] += (t - ctl_cur[i]) * k;
        }
        const float gk = (float)(1.0 - std::exp(-(double)n / (0.01 * sr)));   // group gains: a 10 ms time constant
        for (int g = 0; g < kMaxGroups; ++g) {
            const float t = group_gain[g].load(std::memory_order_relaxed);
            group_s[g] += (t - group_s[g]) * gk;
            if (std::fabs(t - group_s[g]) < 1e-6f) group_s[g] = t;
        }
        {
            const double hh = host_hours.load(std::memory_order_relaxed);
            if (!std::isnan(hh)) {   // the host's day (a game's own, shared by its players)
                hours = hh;
            } else if (--hours_tick <= 0) {   // the wall clock, about once a second
                hours_tick = (int)(sr / n);
                hours = wall_hours(utc_off);
            }
        }

        for (int ch = 0; ch < nch; ++ch) std::fill(mix.begin() + (size_t)ch * kMaxBlock, mix.begin() + (size_t)ch * kMaxBlock + n, 0.0f);
        voices_a.store(0, std::memory_order_relaxed);
        // instances first, then the buses they send to
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i < kMaxInstances; ++i) {
                const SlotRun& s = slots[i];
                if (!s.cur && !s.old) continue;
                const bool bus = s.cur && s.cur->prog->has_input;
                if (bus == (pass == 1)) render_slot(i, n);
            }

        if (tone_left > 0) {
            const int64_t fade = std::max<int64_t>((int64_t)(0.01 * sr), 1);
            for (int i = 0; i < n && tone_left > 0; ++i, --tone_left) {
                const int64_t k = tone_total - tone_left;
                const double e = std::min({1.0, (double)k / fade, (double)tone_left / fade});
                const float x = (float)(tone_gain * e * std::sin(2 * dsp::kPi * tone_phase));
                tone_phase += tone_hz / sr;
                for (int ch = 0; ch < std::min(nch, 2); ++ch) mix[(size_t)ch * kMaxBlock + i] += x;
            }
        }

        const float m0 = master_s, m1 = master_target.load(std::memory_order_relaxed);
        for (int ch = 0; ch < nch; ++ch) {
            const float* src = mix.data() + (size_t)ch * kMaxBlock;
            float pk = 0;
            for (int i = 0; i < n; ++i) {
                const float g = m0 + (m1 - m0) * (float)(i + 1) / (float)n;
                // the tier-3 limiter: speaker safety at the edge, never in the model
                const float x = std::clamp(src[i] * g, -1.0f, 1.0f);
                out[(size_t)i * nch + ch] = x;
                pk = std::max(pk, std::fabs(x));
            }
            add_peak(peaks[ch], pk);
        }
        master_s = m1;
        // group levels: peak-hold with a ~100 ms release, readable by anyone, never reset by a read
        const float decay = (float)std::exp(-(double)n / (0.1 * sr));
        for (int g = 0; g < kMaxGroups; ++g) {
            group_lvl[g] = std::max(group_peak[g], group_lvl[g] * decay);
            group_peak[g] = 0;
            group_level[g].store(group_lvl[g], std::memory_order_relaxed);
        }
        if (playing) tpos += n;
        playing_a.store(playing, std::memory_order_relaxed);
        tpos_a.store(tpos, std::memory_order_relaxed);
        blocks.fetch_add(1, std::memory_order_relaxed);
    }

    // ═══ host operations shared by the public calls ═════════════════════════
    LoadReport spawn_locked(const std::string& name, const std::string& patch, const SpawnOptions& opt) {
        LoadReport rep;
        auto pit = patches.find(patch);
        if (pit == patches.end()) { rep.error = "no patch named '" + patch + "' is defined"; return rep; }
        if (by_name.count(name)) { rep.error = "an instance named '" + name + "' already plays (despawn it, or define its patch again to replace it)"; return rep; }
        const int slot = free_slot();
        if (slot < 0) { rep.error = "no room for another instance (" + std::to_string(kMaxInstances) + " at once)"; return rep; }
        HostSlot& hs = host_slots[slot];
        hs = HostSlot{};
        for (auto& t : slot_shared[slot].send_to) t.store(-1);
        hs.name = name;
        hs.patch = patch;
        hs.state = HostSlot::Live;
        hs.opt = opt;
        SlotShared& sh = slot_shared[slot];
        sh.gain.store(std::max(opt.gain, 0.0f));
        sh.group.store(group(opt.group));
        float m[2 * kMaxChannels];
        default_matrix(nch, m);
        for (int i = 0; i < 2 * kMaxChannels; ++i)
            sh.matrix[i].store(opt.matrix.empty() ? m[i] : (i < (int)opt.matrix.size() ? std::max(opt.matrix[i], 0.0f) : 0.0f));
        for (int c = 0; c < kMaxChannels; ++c) {
            sh.ch_delay[c].store(c < (int)opt.channel_delay.size() ? std::max(opt.channel_delay[c], 0.0f) : 0.0f);
            sh.ch_shade[c].store(c < (int)opt.channel_shade.size() ? std::max(opt.channel_shade[c], 0.0f) : 0.0f);
        }
        sh.nlocal.store(0);
        for (const auto& [ln, lv] : opt.locals) {
            if (hs.locals.size() >= (size_t)kMaxLocals) break;
            const int k = (int)hs.locals.size();
            hs.locals.push_back(ln);
            hs.local_val.push_back(lv);
            sh.local_target[k].store(lv);
            sh.local_tau[k].store(opt.local_smooth_s);
        }
        sh.nlocal.store((int)hs.locals.size(), std::memory_order_release);
        sh.active.store(opt.active);
        adopt_tempo(*pit->second.prog);
        rep = pit->second.report;
        Instance* in = instantiate(pit->second.prog, slot, &rep.warnings);
        by_name[name] = slot;
        install(slot, in);
        return rep;
    }

    bool despawn_locked(const std::string& name) {
        auto it = by_name.find(name);
        if (it == by_name.end()) return false;
        const int slot = it->second;
        for (auto& sh : slot_shared)   // nobody sends to a slot that is going away
            for (auto& t : sh.send_to) {
                int v = slot;
                t.compare_exchange_strong(v, -1);
            }
        by_name.erase(it);
        host_slots[slot].state = HostSlot::Draining;
        Cmd c;
        c.t = Cmd::Remove;
        c.slot = slot;
        push(c);
        return true;
    }

    int slot_of(const std::string& name) const {
        auto it = by_name.find(name);
        return it == by_name.end() ? -1 : it->second;
    }
};

// ═══ the public face ════════════════════════════════════════════════════════

Engine::Engine(int sample_rate, int channels) : impl_(std::make_unique<Impl>()) {
    impl_->sr = sample_rate > 0 ? sample_rate : 48000;
    impl_->nch = std::clamp(channels, 1, kMaxChannels);
}

Engine::~Engine() {
    Impl& m = *impl_;
    Cmd c;
    while (m.cmds.pop(c))
        if (c.t == Cmd::Install) delete c.inst;
    for (SlotRun& s : m.slots) {
        delete s.cur;
        delete s.old;
        s.cur = s.old = nullptr;
    }
    m.collect();
}

LoadReport Engine::define(const std::string& patch, const std::string& json, const std::string& base_dir) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    m.collect();
    LoadReport rep;
    auto prog = m.compile(json, base_dir, rep);
    if (!prog) return rep;
    Impl::HostPatch& hp = m.patches[patch];
    hp.snapshot = json;
    hp.base_dir = base_dir;
    hp.prog = prog;
    hp.report = rep;
    // live: every instance of it is replaced in place
    for (int i = 0; i < kMaxInstances; ++i) {
        if (m.host_slots[i].state != Impl::HostSlot::Live || m.host_slots[i].patch != patch) continue;
        m.install(i, m.instantiate(prog, i, &rep.warnings));
    }
    return rep;
}

bool Engine::forget(const std::string& patch) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    return m.patches.erase(patch) > 0;
}

std::vector<std::string> Engine::patches() const {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    std::vector<std::string> out;
    for (const auto& [n, p] : m.patches) out.push_back(n);
    return out;
}

LoadReport Engine::spawn(const std::string& instance, const std::string& patch, const SpawnOptions& opt) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    m.collect();
    return m.spawn_locked(instance, patch, opt);
}

bool Engine::despawn(const std::string& instance) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    m.collect();
    return m.despawn_locked(instance);
}

bool Engine::exists(const std::string& instance) const {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    return m.by_name.count(instance) > 0;
}

std::vector<std::string> Engine::instances() const {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    std::vector<std::pair<int, std::string>> v;
    for (const auto& [n, s] : m.by_name) v.push_back({s, n});
    std::sort(v.begin(), v.end());
    std::vector<std::string> out;
    for (auto& [s, n] : v) out.push_back(n);
    return out;
}

bool Engine::set_active(const std::string& instance, bool active) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    m.host_slots[s].opt.active = active;
    Cmd c;
    c.t = Cmd::Active;
    c.slot = s;
    c.a = active ? 1 : 0;
    m.push(c);
    return true;
}

bool Engine::set_gain(const std::string& instance, float gain) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    m.slot_shared[s].gain.store(std::max(gain, 0.0f), std::memory_order_relaxed);
    return true;
}

bool Engine::set_group(const std::string& instance, const std::string& group) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    m.host_slots[s].opt.group = group;
    m.slot_shared[s].group.store(m.group(group), std::memory_order_relaxed);
    return true;
}

bool Engine::set_matrix(const std::string& instance, const std::vector<float>& gains) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    SlotShared& sh = m.slot_shared[s];
    for (int i = 0; i < 2 * kMaxChannels; ++i)
        sh.matrix[i].store(i < (int)gains.size() ? std::max(gains[i], 0.0f) : 0.0f, std::memory_order_relaxed);
    return true;
}

bool Engine::set_send(const std::string& instance, const std::string& bus, float level) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance), b = m.slot_of(bus);
    if (s < 0 || b < 0 || s == b) return false;
    SlotShared& sh = m.slot_shared[s];
    int free_k = -1;
    for (int k = 0; k < kSends; ++k) {
        const int to = sh.send_to[k].load();
        if (to == b) {
            sh.send_level[k].store(std::max(level, 0.0f));
            return true;
        }
        if (to < 0 && free_k < 0) free_k = k;
    }
    if (free_k < 0) return false;
    sh.send_level[free_k].store(std::max(level, 0.0f));
    sh.send_to[free_k].store(b);
    return true;
}

bool Engine::set_local(const std::string& instance, const std::string& control, float value) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    Impl::HostSlot& hs = m.host_slots[s];
    SlotShared& sh = m.slot_shared[s];
    for (size_t k = 0; k < hs.locals.size(); ++k) {
        if (hs.locals[k] != control) continue;
        hs.local_val[k] = value;
        sh.local_target[k].store(value, std::memory_order_relaxed);
        return true;
    }
    if (hs.locals.size() >= (size_t)kMaxLocals) return false;
    // a new local: declare it, then relink every name the instance reads by it
    const int k = (int)hs.locals.size();
    hs.locals.push_back(control);
    hs.local_val.push_back(value);
    sh.local_target[k].store(value, std::memory_order_relaxed);
    sh.local_tau[k].store(hs.opt.local_smooth_s, std::memory_order_relaxed);
    sh.nlocal.store(k + 1, std::memory_order_release);
    auto pit = m.patches.find(hs.patch);
    if (pit != m.patches.end()) {
        const auto& names = pit->second.prog->control_names;
        for (size_t i = 0; i < names.size(); ++i) {
            if (names[i] != control) continue;
            Cmd c;
            c.t = Cmd::Relink;
            c.slot = s;
            c.id = (int)i;
            c.a = -(k + 1);
            m.push(c);
        }
    }
    return true;
}

bool Engine::cue(const std::string& instance, bool start, Quantize at, double bpm, int beats_per_bar) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    Cmd c;
    c.t = Cmd::Cue;
    c.slot = s;
    c.a = start ? 1 : 0;
    c.id = (int)at;
    c.b = start ? bpm : 0;
    c.c = start ? beats_per_bar : 0;
    if (start && bpm > 0) {
        m.host_bpm = bpm;
        if (beats_per_bar > 0) m.host_bpb = beats_per_bar;
    }
    m.push(c);
    return true;
}

bool Engine::set_channel_cues(const std::string& instance, const std::vector<float>& delay_s,
                              const std::vector<float>& shade_hz) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    SlotShared& sh = m.slot_shared[s];
    for (int c = 0; c < kMaxChannels; ++c) {
        sh.ch_delay[c].store(c < (int)delay_s.size() ? std::max(delay_s[c], 0.0f) : 0.0f, std::memory_order_relaxed);
        sh.ch_shade[c].store(c < (int)shade_hz.size() ? std::max(shade_hz[c], 0.0f) : 0.0f, std::memory_order_relaxed);
    }
    return true;
}

LoadReport Engine::load(const std::string& slot, const std::string& json, const std::string& base_dir) {
    LoadReport rep = define(slot, json, base_dir);
    if (!rep.ok) return rep;
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    if (m.by_name.count(slot)) return rep;   // define replaced it in place
    SpawnOptions o;
    // a set_autostart before the first load is remembered under the name
    auto it = m.pending_autostart.find(slot);
    if (it != m.pending_autostart.end()) o.autostart = it->second;
    LoadReport sp = m.spawn_locked(slot, slot, o);
    if (!sp.ok) return sp;
    return rep;
}

bool Engine::unload(const std::string& slot) {
    if (!despawn(slot)) return false;
    forget(slot);
    return true;
}

bool Engine::set_autostart(const std::string& slot, bool on) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(slot);
    if (s < 0) {
        m.pending_autostart[slot] = on;
        return true;
    }
    m.host_slots[s].opt.autostart = on;
    Cmd c;
    c.t = Cmd::Autostart;
    c.slot = s;
    c.a = on ? 1 : 0;
    m.push(c);
    return true;
}

void Engine::set_sample_rate(int sr) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    if (sr <= 0 || sr == (int)m.sr) return;
    m.sr = sr;
    for (auto& [name, hp] : m.patches) {
        LoadReport rep;
        auto prog = m.compile(hp.snapshot, hp.base_dir, rep);
        if (!prog) continue;
        hp.prog = prog;
        hp.report = rep;
        for (int i = 0; i < kMaxInstances; ++i)
            if (m.host_slots[i].state == Impl::HostSlot::Live && m.host_slots[i].patch == name)
                m.install(i, m.instantiate(prog, i, nullptr));
    }
}

int Engine::sample_rate() const { return (int)impl_->sr; }

void Engine::set_channels(int channels) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int n = std::clamp(channels, 1, kMaxChannels);
    if (n == m.nch) return;
    m.nch = n;
    float mat[2 * kMaxChannels];
    default_matrix(n, mat);
    for (int i = 0; i < kMaxInstances; ++i)   // placements made for the old layout start over
        for (int k = 0; k < 2 * kMaxChannels; ++k) m.slot_shared[i].matrix[k].store(mat[k]);
}

int Engine::channels() const { return impl_->nch; }

int Engine::declare_control(const std::string& name, float initial, float min, float max, float smooth_s) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    for (size_t i = 0; i < m.host_controls.size(); ++i) {
        ControlInfo& c = m.host_controls[i];
        if (c.name != name) continue;
        c.min = std::min(min, max);
        c.max = std::max(min, max);
        c.smooth_s = smooth_s;
        c.value = std::clamp(initial, c.min, c.max);
        m.ctl_tau[i].store(smooth_s, std::memory_order_relaxed);
        m.ctl_min[i].store(c.min, std::memory_order_relaxed);
        m.ctl_max[i].store(c.max, std::memory_order_relaxed);
        m.ctl_target[i].store(c.value, std::memory_order_relaxed);
        return (int)i;
    }
    ControlDecl d;
    d.name = name;
    d.initial = initial;
    d.min = min;
    d.max = max;
    d.smooth_s = smooth_s;
    return m.declare(d);
}

int Engine::control_id(const std::string& name) const {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    for (size_t i = 0; i < m.host_controls.size(); ++i)
        if (m.host_controls[i].name == name) return (int)i;
    return -1;
}

void Engine::set_control(int id, float value) {
    Impl& m = *impl_;
    if (id < 0 || id >= m.nctl.load(std::memory_order_acquire)) return;
    value = std::clamp(value, m.ctl_min[id].load(std::memory_order_relaxed), m.ctl_max[id].load(std::memory_order_relaxed));
    m.ctl_target[id].store(value, std::memory_order_relaxed);
}

bool Engine::set_control(const std::string& name, float value) {
    const int id = control_id(name);
    if (id < 0) return false;
    set_control(id, value);
    return true;
}

std::vector<ControlInfo> Engine::controls() const {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    std::vector<ControlInfo> out = m.host_controls;
    for (size_t i = 0; i < out.size(); ++i) out[i].value = m.ctl_target[i].load(std::memory_order_relaxed);
    return out;
}

int Engine::event_id(const std::string& name) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    return m.event(name);
}

void Engine::send_event(int id, float velocity, float pitch, float pan) {
    if (id < 0) return;
    Cmd c;
    c.t = Cmd::Event;
    c.id = id;
    c.a = velocity;
    c.b = pitch;
    c.c = pan;
    impl_->push(c);
}

bool Engine::send_event(const std::string& name, float velocity, float pitch, float pan) {
    int id = -1;
    {
        Impl& m = *impl_;
        std::lock_guard<std::mutex> lk(m.mu);
        for (size_t i = 0; i < m.host_events.size(); ++i)
            if (m.host_events[i] == name) id = (int)i;
    }
    if (id < 0) return false;
    send_event(id, velocity, pitch, pan);
    return true;
}

bool Engine::send_event_to(const std::string& instance, const std::string& name, float velocity, float pitch, float pan) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int s = m.slot_of(instance);
    if (s < 0) return false;
    int id = -1;
    for (size_t i = 0; i < m.host_events.size(); ++i)
        if (m.host_events[i] == name) id = (int)i;
    if (id < 0) return false;
    Cmd c;
    c.t = Cmd::Event;
    c.slot = s;
    c.id = id;
    c.a = velocity;
    c.b = pitch;
    c.c = pan;
    m.push(c);
    return true;
}

std::vector<std::string> Engine::events() const {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    return m.host_events;
}

bool Engine::set_group_gain(const std::string& group, float gain) {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    const int g = m.group(group);
    if (g < 0) return false;
    m.group_gain[g].store(std::max(gain, 0.0f), std::memory_order_relaxed);
    return true;
}

std::vector<GroupStatus> Engine::groups() {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    std::vector<GroupStatus> out;
    for (size_t i = 0; i < m.host_groups.size(); ++i)
        out.push_back({m.host_groups[i], m.group_gain[i].load(std::memory_order_relaxed),
                       m.group_level[i].load(std::memory_order_relaxed)});
    return out;
}

void Engine::play() { Cmd c; c.t = Cmd::Play; impl_->push(c); }
void Engine::stop() { Cmd c; c.t = Cmd::Stop; impl_->push(c); }
void Engine::seek(double seconds) { Cmd c; c.t = Cmd::Seek; c.a = seconds; impl_->push(c); }
void Engine::set_hours(double h) {
    if (!std::isnan(h)) h = std::fmod(std::fmod(h, 24.0) + 24.0, 24.0);
    impl_->host_hours.store(h, std::memory_order_relaxed);
}
double Engine::hours() const { return impl_->hours_now(); }

void Engine::set_tempo(double bpm, int beats_per_bar) {
    Impl& m = *impl_;
    {
        std::lock_guard<std::mutex> lk(m.mu);
        m.tempo_set = true;
        if (bpm > 0) m.host_bpm = bpm;
        if (beats_per_bar > 0) m.host_bpb = beats_per_bar;
    }
    Cmd c;
    c.t = Cmd::Tempo;
    c.a = bpm;
    c.b = beats_per_bar;
    m.push(c);
}

void Engine::set_master(float gain) { impl_->master_target.store(std::max(gain, 0.0f), std::memory_order_relaxed); }

void Engine::tone(float hz, float seconds, float gain) {
    Cmd c;
    c.t = Cmd::Tone;
    c.a = hz;
    c.b = seconds;
    c.c = std::clamp(gain, 0.0f, 1.0f);
    impl_->push(c);
}

Status Engine::status() {
    Impl& m = *impl_;
    std::lock_guard<std::mutex> lk(m.mu);
    m.collect();
    Status st;
    st.playing = m.playing_a.load(std::memory_order_relaxed);
    st.sample_rate = (int)m.sr;
    st.channels = m.nch;
    st.transport_s = (double)m.tpos_a.load(std::memory_order_relaxed) / m.sr;
    st.bpm = m.host_bpm;
    st.beats_per_bar = m.host_bpb;
    st.active_voices = m.voices_a.load(std::memory_order_relaxed);
    st.master = m.master_target.load(std::memory_order_relaxed);
    for (int c = 0; c < m.nch; ++c) st.peaks.push_back(m.peaks[c].exchange(0, std::memory_order_relaxed));
    st.peak_l = st.peaks.empty() ? 0 : st.peaks[0];
    st.peak_r = st.peaks.size() > 1 ? st.peaks[1] : st.peak_l;
    st.blocks = m.blocks.load(std::memory_order_relaxed);
    std::vector<std::pair<int, std::string>> live;
    for (const auto& [n, s] : m.by_name) live.push_back({s, n});
    std::sort(live.begin(), live.end());
    for (const auto& [s, n] : live) {
        const auto& hs = m.host_slots[s];
        SlotShared& sh = m.slot_shared[s];
        InstanceStatus is;
        is.name = n;
        is.patch = hs.patch;
        is.group = hs.opt.group;
        is.clock = hs.opt.clock;
        is.running = sh.running.load(std::memory_order_relaxed);
        is.active = hs.opt.active;
        is.cycle_s = (double)sh.cycle.load(std::memory_order_relaxed) / m.sr;
        is.position_s = (double)sh.pos.load(std::memory_order_relaxed) / m.sr;
        is.gain = sh.gain.load(std::memory_order_relaxed);
        is.peak_l = sh.peak_l.exchange(0, std::memory_order_relaxed);
        is.peak_r = sh.peak_r.exchange(0, std::memory_order_relaxed);
        st.slots.push_back(is);
    }
    for (size_t i = 0; i < m.host_groups.size(); ++i)
        st.groups.push_back({m.host_groups[i], m.group_gain[i].load(std::memory_order_relaxed),
                             m.group_level[i].load(std::memory_order_relaxed)});
    return st;
}

void Engine::process(float* out, int frames) noexcept {
    Impl& m = *impl_;
    const int nch = m.nch;
    while (frames > 0) {
        int n = std::min(frames, kMaxBlock);
        n = std::max(1, m.cue_cut(n));
        m.block(out, n);
        out += (size_t)nch * n;
        frames -= n;
    }
}

bool Engine::render_offline(const std::vector<std::pair<std::string, std::string>>& snaps,
                            const std::string& base_dir, int sr, bool loop, double seconds,
                            std::vector<float>& out, std::string& error, std::vector<std::string>* warnings) {
    Engine e(sr, 2);
    e.impl_->loop_slots = loop;
    int64_t cycle = 0, window = 0;
    for (const auto& [name, json] : snaps) {
        LoadReport r = e.load(name, json, base_dir);
        if (!r.ok) {
            error = "slot '" + name + "': " + r.error;
            return false;
        }
        if (warnings)
            for (auto& w : r.warnings) warnings->push_back(name + ": " + w);
        const auto& hp = e.impl_->patches[name];
        cycle = std::max(cycle, hp.prog->cycle);
        window = std::max(window, hp.prog->window);
    }
    e.play();
    int64_t warm = 0, total = 0;
    if (loop) {
        if (cycle <= 0) {
            error = "nothing is scheduled, so there is no cycle to loop";
            return false;
        }
        warm = cycle;   // one pass fills every tail; the next pass's start carries them
        total = seconds > 0 ? (int64_t)std::llround(seconds * sr) : cycle;
    } else {
        total = seconds > 0 ? (int64_t)std::llround(seconds * sr) : window;
    }
    std::vector<float> buf(2 * 4096);
    out.assign((size_t)total * 2, 0.0f);
    int64_t done = -warm;
    while (done < total) {
        int64_t n = std::min<int64_t>(4096, total - done);
        if (done < 0) n = std::min<int64_t>(n, -done);
        e.process(buf.data(), (int)n);
        if (done >= 0) std::copy(buf.begin(), buf.begin() + 2 * n, out.begin() + 2 * done);
        done += n;
    }
    return true;
}

} // namespace vls
