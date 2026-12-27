/* world.cpp — the world audio mixer (see vls/world.hpp). */
#include "vls/world.hpp"

#include "cJSON.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>

namespace vls {
namespace {

constexpr double kPi = 3.14159265358979323846;

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(const Vec3& a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(const Vec3& a) { return std::sqrt(dot(a, a)); }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 norm(const Vec3& a, const Vec3& fallback) {
    const double l = len(a);
    return l > 1e-12 ? mul(a, 1.0 / l) : fallback;
}

/* A listener's frame: x right, y up, z forward (the convention of world.hpp). */
struct Frame {
    Vec3 pos, r, u, f;
    explicit Frame(const ListenerSpec& l) {
        pos = l.pos;
        f = norm(l.forward, {0, 0, 1});
        r = norm(cross(norm(l.up, {0, 1, 0}), f), {1, 0, 0});
        u = cross(f, r);
    }
    Vec3 to_local(const Vec3& p) const { const Vec3 d = sub(p, pos); return {dot(d, r), dot(d, u), dot(d, f)}; }
    Vec3 to_world(const Vec3& q) const { return add(pos, add(mul(r, q.x), add(mul(u, q.y), mul(f, q.z)))); }
};

double attenuation(const EmitterSpec& e, double d) {
    const double mn = std::max(e.min_distance, 1e-6), mx = std::max(e.max_distance, mn);
    if (d > mx) return 0.0;   // beyond max_distance it is not heard (and can go virtual)
    const double dc = std::clamp(d, mn, mx);
    switch (e.model) {
    case Rolloff::Inverse: return mn / (mn + e.rolloff * (dc - mn));
    case Rolloff::Linear: return mx > mn ? std::max(0.0, 1.0 - e.rolloff * (dc - mn) / (mx - mn)) : 1.0;
    case Rolloff::Exponential: return std::pow(dc / mn, -e.rolloff);
    case Rolloff::None: return 1.0;
    }
    return 1.0;
}

/* Placement over an attached layout. Two speakers: the lateral pan law. Three or
 * more: pairwise panning by azimuth (2D VBAP) - the source's direction falls
 * between two neighbouring speakers and is shared between them at constant power. */
std::vector<double> pan_attached(const std::vector<Speaker>& spk, const Vec3& local, double width) {
    const size_t n = spk.size();
    std::vector<double> g(n, 0.0);
    if (n == 0) return g;
    if (n == 1) { g[0] = 1; return g; }
    const double horiz = std::hypot(local.x, local.z);
    if (horiz < 1e-9) {   // straight above or below, or at the listener: everywhere
        for (double& x : g) x = 1.0 / std::sqrt((double)n);
        return g;
    }
    if (n == 2) {
        // a pair (ears, headphones, a stereo bar): the lateral pan law. Hard left at
        // 90 degrees left, the middle straight ahead AND straight behind, continuous all
        // the way round (pairwise panning would carry a source to the left the long
        // way round the back).
        const size_t left = spk[0].pos.x <= spk[1].pos.x ? 0 : 1, right = 1 - left;
        const double pan = std::clamp(local.x / horiz, -1.0, 1.0) * std::clamp(width, 0.0, 1.0);
        g[left] = std::cos((pan + 1) * kPi / 4);
        g[right] = std::sin((pan + 1) * kPi / 4);
        return g;
    }
    const double az = std::atan2(local.x, local.z);
    std::vector<std::pair<double, size_t>> order;
    for (size_t i = 0; i < n; ++i) order.push_back({std::atan2(spk[i].pos.x, spk[i].pos.z), i});
    std::sort(order.begin(), order.end());
    for (size_t k = 0; k < n; ++k) {
        const auto [a0, i0] = order[k];
        const auto [a1raw, i1] = order[(k + 1) % n];
        double a1 = a1raw;
        if (k + 1 == n) a1 += 2 * kPi;               // the arc that wraps round the back
        double s = az;
        if (s < a0) s += 2 * kPi;
        if (s >= a0 && s <= a1) {
            const double span = a1 - a0;
            const double t = span > 1e-12 ? (s - a0) / span : 0.0;
            g[i0] += std::cos(t * kPi / 2);
            g[i1] += std::sin(t * kPi / 2);
            return g;
        }
    }
    g[order[0].second] = 1;
    return g;
}

/* Distance-based amplitude panning over a fixed layout (DBAP, Lossius et al.
 * 2009): every speaker gets 1/distance, normalized to constant power. Needs no
 * assumption about where the speakers stand — poles in a park, a ceiling grid. */
std::vector<double> pan_fixed(const std::vector<Vec3>& spk_world, const Vec3& p) {
    std::vector<double> g(spk_world.size(), 0.0);
    double sum = 0;
    for (size_t i = 0; i < spk_world.size(); ++i) {
        const double d = len(sub(p, spk_world[i]));
        g[i] = 1.0 / std::sqrt(d * d + 0.25);   // 0.5 units of blur: no singularity at a speaker
        sum += g[i] * g[i];
    }
    if (sum > 0)
        for (double& x : g) x /= std::sqrt(sum);
    return g;
}

const cJSON* get(const cJSON* o, const char* k) {
    return o && cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr;
}
std::string sarg(const cJSON* a, const char* k, const std::string& d = "") {
    const cJSON* v = get(a, k);
    return v && cJSON_IsString(v) && v->valuestring ? v->valuestring : d;
}
double narg(const cJSON* a, const char* k, double d) {
    const cJSON* v = get(a, k);
    return v && cJSON_IsNumber(v) ? v->valuedouble : d;
}
bool barg(const cJSON* a, const char* k, bool d) {
    const cJSON* v = get(a, k);
    if (v && cJSON_IsBool(v)) return cJSON_IsTrue(v);
    if (v && cJSON_IsNumber(v)) return v->valuedouble != 0;
    return d;
}
bool varg(const cJSON* a, const char* k, Vec3& out) {
    const cJSON* v = get(a, k);
    if (!v || !cJSON_IsArray(v) || cJSON_GetArraySize(v) < 2) return false;
    auto at = [&](int i) { const cJSON* x = cJSON_GetArrayItem(v, i); return x && cJSON_IsNumber(x) ? x->valuedouble : 0.0; };
    out = {at(0), at(1), cJSON_GetArraySize(v) > 2 ? at(2) : 0.0};
    return true;
}
cJSON* vjson(const Vec3& v) {
    cJSON* a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateNumber(v.x));
    cJSON_AddItemToArray(a, cJSON_CreateNumber(v.y));
    cJSON_AddItemToArray(a, cJSON_CreateNumber(v.z));
    return a;
}

} // namespace

struct World::Impl {
    Engine& eng;
    mutable std::recursive_mutex mu;
    struct E {
        EmitterSpec spec;
        std::string inst;
        bool active = true;
        double distance = 0, azimuth = 0, audibility = 0;
        double sent_d = -1, sent_az = 1e9, sent_aud = -1;
    };
    struct D {
        DuckRule rule;
        double coeff = 1;
    };
    std::map<std::string, ListenerSpec> listeners;
    std::map<std::string, E> emitters;
    std::map<std::string, float> group_base;
    std::vector<D> ducks;
    int budget = 0;
    double threshold = 1e-3;
    std::atomic<bool> run{false};
    std::thread th;

    explicit Impl(Engine& e) : eng(e) {}

    /* The emitter's placement over every listener, and its perceptions. With
     * `delay`/`shade`, also the per-channel ear cues of individual listeners. */
    std::vector<float> place(E& e, std::vector<float>* delay = nullptr, std::vector<float>* shade = nullptr) {
        const int nch = eng.channels();
        std::vector<float> m(2 * (size_t)nch, 0.0f);
        std::vector<float> cue_gain((size_t)nch, 0.0f);   // which listener's cues own a channel: the loudest
        if (delay) delay->assign((size_t)nch, 0.0f);
        if (shade) shade->assign((size_t)nch, 0.0f);
        e.distance = 1e30;
        e.audibility = 0;
        e.azimuth = 0;
        for (const auto& [id, l] : listeners) {
            const Frame fr(l);
            std::vector<Speaker> spk = l.speakers.empty() ? World::layout("stereo") : l.speakers;
            if (!e.spec.spatial) {   // a bed: its stereo onto each listener's left and right speakers
                std::vector<double> wl(spk.size(), 0), wr(spk.size(), 0);
                bool sides = false;
                for (size_t i = 0; i < spk.size(); ++i) {
                    const double x = l.attached ? spk[i].pos.x : fr.to_local(spk[i].pos).x;
                    if (x < -1e-6) { wl[i] = 1; sides = true; }
                    else if (x > 1e-6) { wr[i] = 1; sides = true; }
                }
                for (size_t i = 0; i < spk.size(); ++i)
                    if (wl[i] == 0 && wr[i] == 0) wl[i] = wr[i] = sides ? std::sqrt(0.5) : 0.5;
                double sl = 0, sr = 0;
                for (size_t i = 0; i < spk.size(); ++i) { sl += wl[i] * wl[i]; sr += wr[i] * wr[i]; }
                if (sides) {
                    sl = sl > 0 ? 1.0 / std::sqrt(sl) : 0;
                    sr = sr > 0 ? 1.0 / std::sqrt(sr) : 0;
                } else {
                    sl = sr = 1.0;
                }
                for (size_t i = 0; i < spk.size(); ++i) {
                    const int c = spk[i].channel;
                    if (c < 0 || c >= nch) continue;
                    m[2 * c] += (float)(wl[i] * sl * spk[i].gain * l.gain);
                    m[2 * c + 1] += (float)(wr[i] * sr * spk[i].gain * l.gain);
                }
                e.audibility = std::max(e.audibility, (double)l.gain);
                e.distance = std::min(e.distance, len(sub(e.spec.pos, l.pos)));
                continue;
            }
            const Vec3 local = fr.to_local(e.spec.pos);
            const double d = len(local);
            const double att = attenuation(e.spec, d);
            std::vector<double> g;
            if (l.attached) {
                g = pan_attached(spk, local, l.width);
            } else {
                std::vector<Vec3> w;
                for (const Speaker& s : spk) w.push_back(s.pos);
                g = pan_fixed(w, e.spec.pos);
            }
            const double s = std::clamp(e.spec.spread, 0.0, 1.0);
            const double u2 = 1.0 / std::max<size_t>(spk.size(), 1);
            for (size_t i = 0; i < spk.size(); ++i) {
                const int c = spk[i].channel;
                if (c < 0 || c >= nch) continue;
                const double gi = std::sqrt((1 - s) * g[i] * g[i] + s * u2) * att * spk[i].gain * l.gain;
                // a point has one position: its stereo folds to its middle
                m[2 * c] += (float)(0.5 * gi);
                m[2 * c + 1] += (float)(0.5 * gi);
            }
            // individual ears: when the sound reaches each, and how the head shades it
            if (delay && shade && l.attached && l.hearing == Hearing::Individual && l.binaural && spk.size() == 2) {
                const double horiz = std::hypot(local.x, local.z);
                if (horiz > 0.05) {
                    const size_t left = spk[0].pos.x <= spk[1].pos.x ? 0 : 1, right = 1 - left;
                    const double lat = std::clamp(local.x / horiz, -1.0, 1.0);    // sin of the lateral angle
                    const double phi = std::asin(std::fabs(lat));
                    const double itd = 0.0875 / 343.0 * (phi + std::sin(phi));   // Woodworth: ~0.66 ms at 90 degrees
                    const double far_cut = std::max(3000.0, 18000.0 - 15000.0 * std::fabs(lat));
                    const double front = local.z / horiz;                         // cos of the azimuth
                    const double back_cut = front < 0 ? 20000.0 + 11000.0 * front : 0.0;   // ~9 kHz straight behind
                    const size_t far_ear = lat > 0 ? left : right, near_ear = 1 - far_ear;
                    for (size_t ear : {near_ear, far_ear}) {
                        const int c = spk[ear].channel;
                        if (c < 0 || c >= nch) continue;
                        const float gc = m[2 * c];
                        if (gc < cue_gain[c]) continue;   // a louder listener's cues already own it
                        cue_gain[c] = gc;
                        double cut = ear == far_ear && std::fabs(lat) > 0.02 ? far_cut : 0.0;
                        if (back_cut > 0) cut = cut > 0 ? std::min(cut, back_cut) : back_cut;
                        (*delay)[c] = ear == far_ear ? (float)itd : 0.0f;
                        (*shade)[c] = (float)cut;
                    }
                }
            }
            if (d < e.distance) {
                e.distance = d;
                e.azimuth = std::atan2(local.x, local.z) * 180.0 / kPi;
            }
            e.audibility = std::max(e.audibility, att * l.gain);
        }
        if (listeners.empty()) e.distance = 0;
        e.audibility *= e.spec.gain;
        return m;
    }

    void send_perceptions(E& e) {
        auto changed = [](double a, double b) { return std::fabs(a - b) > 1e-4 * std::max(1.0, std::fabs(a)); };
        if (changed(e.distance, e.sent_d)) { eng.set_local(e.inst, "emitter:distance", (float)e.distance); e.sent_d = e.distance; }
        if (changed(e.azimuth, e.sent_az)) { eng.set_local(e.inst, "emitter:azimuth", (float)e.azimuth); e.sent_az = e.azimuth; }
        if (changed(e.audibility, e.sent_aud)) { eng.set_local(e.inst, "emitter:audibility", (float)e.audibility); e.sent_aud = e.audibility; }
    }

    void place_one(E& e) {
        std::vector<float> d, sh;
        eng.set_matrix(e.inst, place(e, &d, &sh));
        eng.set_channel_cues(e.inst, d, sh);
        send_perceptions(e);
    }

    void place_all() {
        for (auto& [id, e] : emitters) place_one(e);
    }

    void apply_budget() {
        std::vector<E*> order;
        for (auto& [id, e] : emitters) order.push_back(&e);
        std::stable_sort(order.begin(), order.end(), [](const E* a, const E* b) {
            if (a->spec.priority != b->spec.priority) return a->spec.priority > b->spec.priority;
            return a->audibility > b->audibility;
        });
        int rank = 0;
        for (E* e : order) {
            // hysteresis: an active emitter stays until it falls well below the threshold
            const double thr = e->active ? threshold * 0.5 : threshold;
            const bool want = e->audibility >= thr && (budget <= 0 || rank < budget);
            if (want) ++rank;
            if (want != e->active) {
                e->active = want;
                eng.set_active(e->inst, want);
            }
        }
    }

    void apply_groups(double dt) {
        std::map<std::string, float> level;
        for (const GroupStatus& g : eng.groups()) level[g.name] = g.level;
        std::map<std::string, double> mult;
        for (D& d : ducks) {
            const double target = level[d.rule.trigger] > d.rule.threshold ? std::pow(10.0, d.rule.depth_db / 20.0) : 1.0;
            const double tau = std::max(target < d.coeff ? d.rule.attack : d.rule.release, 1e-4);
            d.coeff += (target - d.coeff) * (1.0 - std::exp(-std::max(dt, 0.0) / tau));
            auto [it, fresh] = mult.emplace(d.rule.target, 1.0);
            it->second *= d.coeff;
        }
        std::map<std::string, double> gains;
        for (const auto& [g, b] : group_base) gains[g] = b;
        for (const auto& [g, k] : mult) gains.emplace(g, 1.0);
        for (auto& [g, v] : gains) {
            auto it = mult.find(g);
            eng.set_group_gain(g, (float)(v * (it == mult.end() ? 1.0 : it->second)));
        }
    }
};

World::World(Engine& engine, bool autoupdate) : impl_(std::make_unique<Impl>(engine)) {
    if (autoupdate) {
        impl_->run = true;
        impl_->th = std::thread([this] {
            auto last = std::chrono::steady_clock::now();
            while (impl_->run.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                auto now = std::chrono::steady_clock::now();
                update(std::chrono::duration<double>(now - last).count());
                last = now;
            }
        });
    }
}

World::~World() {
    impl_->run = false;
    if (impl_->th.joinable()) impl_->th.join();
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    for (auto& [id, e] : impl_->emitters) impl_->eng.despawn(e.inst);
}

std::vector<Speaker> World::layout(const std::string& name, int first) {
    auto at = [](double deg) { const double a = deg * kPi / 180.0; return Vec3{std::sin(a), 0, std::cos(a)}; };
    std::vector<Speaker> s;
    if (name == "mono") s = {{first, {0, 0, 1}, 1}};
    else if (name == "quad") s = {{first, at(-45), 1}, {first + 1, at(45), 1}, {first + 2, at(-135), 1}, {first + 3, at(135), 1}};
    else if (name == "5.1") s = {{first, at(-30), 1}, {first + 1, at(30), 1}, {first + 2, at(0), 1}, {first + 4, at(-110), 1}, {first + 5, at(110), 1}};
    else if (name == "7.1") s = {{first, at(-30), 1}, {first + 1, at(30), 1}, {first + 2, at(0), 1}, {first + 4, at(-135), 1},
                                 {first + 5, at(135), 1}, {first + 6, at(-90), 1}, {first + 7, at(90), 1}};
    else s = {{first, at(-30), 1}, {first + 1, at(30), 1}};   // stereo
    return s;
}

bool World::set_listener(const std::string& id, const ListenerSpec& spec) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    impl_->listeners[id] = spec;
    impl_->place_all();
    return true;
}

bool World::move_listener(const std::string& id, const Vec3& pos, const Vec3* forward, const Vec3* up) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    auto it = impl_->listeners.find(id);
    if (it == impl_->listeners.end()) return false;
    it->second.pos = pos;
    if (forward) it->second.forward = *forward;
    if (up) it->second.up = *up;
    impl_->place_all();
    return true;
}

bool World::remove_listener(const std::string& id) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    if (!impl_->listeners.erase(id)) return false;
    impl_->place_all();
    return true;
}

LoadReport World::add_emitter(const std::string& id, const EmitterSpec& spec) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    LoadReport rep;
    if (impl_->emitters.count(id)) { rep.error = "an emitter named '" + id + "' is already in the world"; return rep; }
    Impl::E e;
    e.spec = spec;
    e.inst = "emitter:" + id;
    std::vector<float> cd, cs;
    std::vector<float> m = impl_->place(e, &cd, &cs);
    SpawnOptions opt;
    opt.channel_delay = cd;
    opt.channel_shade = cs;
    opt.clock = spec.clock;
    opt.autostart = spec.autostart;
    opt.start_s = spec.start_s;
    opt.shared_phase = spec.shared_phase;
    opt.gain = spec.gain;
    opt.group = spec.group;
    opt.matrix = m;
    opt.locals = spec.props;
    opt.locals.push_back({"emitter:distance", (float)e.distance});
    opt.locals.push_back({"emitter:azimuth", (float)e.azimuth});
    opt.locals.push_back({"emitter:audibility", (float)e.audibility});
    e.sent_d = e.distance;
    e.sent_az = e.azimuth;
    e.sent_aud = e.audibility;
    rep = impl_->eng.spawn(e.inst, spec.patch, opt);
    if (!rep.ok) return rep;
    if (impl_->listeners.empty()) rep.warnings.push_back("the world has no listener yet: '" + id + "' is unheard until one is added");
    impl_->emitters[id] = e;
    for (const auto& [bus, level] : spec.sends)
        if (!send(id, bus, level)) rep.warnings.push_back("send to '" + bus + "': no such bus emitter (add it first)");
    impl_->apply_budget();
    return rep;
}

bool World::move_emitter(const std::string& id, const Vec3& pos) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    auto it = impl_->emitters.find(id);
    if (it == impl_->emitters.end()) return false;
    it->second.spec.pos = pos;
    impl_->place_one(it->second);
    return true;
}

bool World::set_property(const std::string& id, const std::string& name, float value) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    auto it = impl_->emitters.find(id);
    if (it == impl_->emitters.end()) return false;
    return impl_->eng.set_local(it->second.inst, name, value);
}

bool World::emitter_event(const std::string& id, const std::string& event, float velocity, float pitch) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    auto it = impl_->emitters.find(id);
    if (it == impl_->emitters.end()) return false;
    return impl_->eng.send_event_to(it->second.inst, event, velocity, pitch, 0);
}

bool World::send(const std::string& id, const std::string& bus, float level) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    auto a = impl_->emitters.find(id), b = impl_->emitters.find(bus);
    if (a == impl_->emitters.end() || b == impl_->emitters.end()) return false;
    return impl_->eng.set_send(a->second.inst, b->second.inst, level);
}

bool World::remove_emitter(const std::string& id) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    auto it = impl_->emitters.find(id);
    if (it == impl_->emitters.end()) return false;
    impl_->eng.despawn(it->second.inst);
    impl_->emitters.erase(it);
    return true;
}

bool World::set_world(const std::string& property, float value) {
    Engine& e = impl_->eng;
    if (e.control_id(property) < 0) e.declare_control(property, value, std::min(0.0f, value), std::max(1.0f, value));
    return e.set_control(property, value);
}

bool World::set_group(const std::string& group, float gain) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    impl_->group_base[group] = std::max(gain, 0.0f);
    impl_->apply_groups(0);
    return true;
}

void World::duck(const DuckRule& rule) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    for (Impl::D& d : impl_->ducks)
        if (d.rule.trigger == rule.trigger && d.rule.target == rule.target) { d.rule = rule; return; }
    impl_->ducks.push_back({rule, 1.0});
    if (!impl_->group_base.count(rule.target)) impl_->group_base[rule.target] = 1.0f;
}

void World::set_budget(int max_active, double threshold) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    impl_->budget = max_active;
    impl_->threshold = threshold;
    impl_->apply_budget();
}

void World::update(double dt) {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    impl_->place_all();
    impl_->apply_budget();
    impl_->apply_groups(dt);
}

std::vector<EmitterStatus> World::emitters() const {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    std::vector<EmitterStatus> out;
    for (const auto& [id, e] : impl_->emitters)
        out.push_back({id, e.spec.patch, e.spec.group, e.spec.pos, e.active, e.distance, e.azimuth, e.audibility});
    return out;
}

std::vector<std::string> World::listeners() const {
    std::lock_guard<std::recursive_mutex> lk(impl_->mu);
    std::vector<std::string> out;
    for (const auto& [id, l] : impl_->listeners) out.push_back(id);
    return out;
}

const std::vector<World::VerbInfo>& World::verbs() {
    static const std::vector<VerbInfo> v = {
        {"listener", "{id, hearing?: individual|communal, width?, binaural?, pos?, forward?, up?, attached?, layout?: stereo|mono|quad|5.1|7.1, first_channel?, speakers?: [{channel, pos, gain?}], gain?}",
         "add or replace a listener: individual (ears, headphones, a TV: ear cues) or communal (an audience: no hard panning); attached to it or fixed in the world (a park's speakers)"},
        {"listener.remove", "{id}", "remove a listener"},
        {"emitter", "{id, patch, pos?, gain?, group?, spatial?, min_distance?, max_distance?, rolloff?, model?: inverse|linear|exponential|none, spread?, priority?, props?: {name: value}, sends?: {bus: level}, clock?: free|transport}",
         "put something that makes sound into the world: an instance of a patch, placed"},
        {"emitter.remove", "{id}", "take it out (its tail rings)"},
        {"move", "{emitter | listener, pos, forward?, up?}", "move an emitter or a listener (placement follows at once)"},
        {"prop", "{emitter, name, value}", "set one of an emitter's properties (a control local to it)"},
        {"event", "{emitter, name, velocity?, pitch?}", "an event at one emitter (its event-in nodes play)"},
        {"send", "{emitter, bus, level}", "send some of an emitter's sound to a bus emitter (a shared room)"},
        {"set", "{property, value}", "a property of the whole world (a global control)"},
        {"group", "{name, gain}", "a group's base gain (ducking multiplies it)"},
        {"duck", "{trigger, target, depth_db?, threshold?, attack?, release?}", "when the trigger group is heard, press the target group down"},
        {"budget", "{voices, threshold?}", "at most `voices` emitters render; the rest go virtual (clock running)"},
        {"update", "{dt?}", "recompute placements, perceptions, the budget and ducking now"},
        {"status", "{}", "every listener and emitter: position, distance, azimuth, audibility, active"},
    };
    return v;
}

bool World::dispatch(const std::string& verb, const cJSON* a, cJSON*& data, std::string& error,
                     std::vector<std::string>& warnings) {
    if (verb == "listener") {
        const std::string id = sarg(a, "id", "main");
        ListenerSpec l;
        {
            std::lock_guard<std::recursive_mutex> lk(impl_->mu);
            auto it = impl_->listeners.find(id);
            if (it != impl_->listeners.end()) l = it->second;   // an update keeps what it does not name
        }
        varg(a, "pos", l.pos);
        varg(a, "forward", l.forward);
        varg(a, "up", l.up);
        l.attached = barg(a, "attached", l.attached);
        l.gain = (float)narg(a, "gain", l.gain);
        const std::string hearing = sarg(a, "hearing");
        if (hearing == "communal") { l.hearing = Hearing::Communal; l.width = 0.6; l.binaural = false; }
        else if (hearing == "individual") { l.hearing = Hearing::Individual; l.width = 1.0; l.binaural = true; }
        else if (!hearing.empty()) { error = "`hearing` is individual or communal"; return false; }
        l.width = narg(a, "width", l.width);
        l.binaural = barg(a, "binaural", l.binaural);
        const std::string lay = sarg(a, "layout");
        if (!lay.empty()) l.speakers = layout(lay, (int)narg(a, "first_channel", 0));
        const cJSON* sp = get(a, "speakers");
        if (sp && cJSON_IsArray(sp)) {
            l.speakers.clear();
            const cJSON* s = nullptr;
            cJSON_ArrayForEach(s, sp) {
                Speaker k;
                k.channel = (int)narg(s, "channel", 0);
                varg(s, "pos", k.pos);
                k.gain = (float)narg(s, "gain", 1);
                l.speakers.push_back(k);
            }
        }
        for (const Speaker& k : l.speakers)
            if (k.channel >= impl_->eng.channels())
                warnings.push_back("speaker on channel " + std::to_string(k.channel) + " is past the engine's " +
                                   std::to_string(impl_->eng.channels()) + " channels (open with more `channels`)");
        return set_listener(id, l);
    }
    if (verb == "listener.remove") {
        if (!remove_listener(sarg(a, "id"))) { error = "no listener named '" + sarg(a, "id") + "'"; return false; }
        return true;
    }
    if (verb == "emitter") {
        const std::string id = sarg(a, "id");
        EmitterSpec e;
        e.patch = sarg(a, "patch");
        if (id.empty() || e.patch.empty()) { error = "world.emitter needs an `id` and a `patch`"; return false; }
        varg(a, "pos", e.pos);
        e.gain = (float)narg(a, "gain", 1);
        e.group = sarg(a, "group");
        e.spatial = barg(a, "spatial", true);
        e.min_distance = narg(a, "min_distance", e.min_distance);
        e.max_distance = narg(a, "max_distance", e.max_distance);
        e.rolloff = narg(a, "rolloff", e.rolloff);
        const std::string model = sarg(a, "model", "inverse");
        if (model == "linear") e.model = Rolloff::Linear;
        else if (model == "exponential") e.model = Rolloff::Exponential;
        else if (model == "none") e.model = Rolloff::None;
        else if (model != "inverse") { error = "`model` is inverse, linear, exponential or none"; return false; }
        e.spread = narg(a, "spread", 0);
        e.priority = (int)narg(a, "priority", 0);
        e.clock = sarg(a, "clock", "free") == "transport" ? Clock::Transport : Clock::Free;
        const cJSON* p = nullptr;
        cJSON_ArrayForEach(p, get(a, "props")) if (p->string && cJSON_IsNumber(p)) e.props.push_back({p->string, (float)p->valuedouble});
        cJSON_ArrayForEach(p, get(a, "sends")) if (p->string && cJSON_IsNumber(p)) e.sends.push_back({p->string, (float)p->valuedouble});
        LoadReport rep = add_emitter(id, e);
        if (!rep.ok) { error = rep.error; return false; }
        warnings = rep.warnings;
        return true;
    }
    if (verb == "emitter.remove") {
        if (!remove_emitter(sarg(a, "id"))) { error = "no emitter named '" + sarg(a, "id") + "'"; return false; }
        return true;
    }
    if (verb == "move") {
        Vec3 pos;
        if (!varg(a, "pos", pos)) { error = "world.move needs a `pos` [x, y, z]"; return false; }
        const std::string em = sarg(a, "emitter"), li = sarg(a, "listener");
        if (!em.empty()) {
            if (!move_emitter(em, pos)) { error = "no emitter named '" + em + "'"; return false; }
            return true;
        }
        Vec3 f, u;
        const bool hf = varg(a, "forward", f), hu = varg(a, "up", u);
        if (!move_listener(li.empty() ? "main" : li, pos, hf ? &f : nullptr, hu ? &u : nullptr)) {
            error = "no listener named '" + (li.empty() ? std::string("main") : li) + "'";
            return false;
        }
        return true;
    }
    if (verb == "prop") {
        if (!set_property(sarg(a, "emitter"), sarg(a, "name"), (float)narg(a, "value", 0))) {
            error = "no emitter named '" + sarg(a, "emitter") + "' (or no `name`)";
            return false;
        }
        return true;
    }
    if (verb == "event") {
        if (!emitter_event(sarg(a, "emitter"), sarg(a, "name"), (float)narg(a, "velocity", -1), (float)narg(a, "pitch", 0))) {
            error = "no emitter '" + sarg(a, "emitter") + "', or its patch does not listen for '" + sarg(a, "name") + "'";
            return false;
        }
        return true;
    }
    if (verb == "send") {
        if (!send(sarg(a, "emitter"), sarg(a, "bus"), (float)narg(a, "level", 1))) {
            error = "no emitter '" + sarg(a, "emitter") + "' or bus '" + sarg(a, "bus") + "'";
            return false;
        }
        return true;
    }
    if (verb == "set") {
        const std::string p = sarg(a, "property");
        if (p.empty()) { error = "world.set needs a `property`"; return false; }
        set_world(p, (float)narg(a, "value", 0));
        return true;
    }
    if (verb == "group") {
        set_group(sarg(a, "name"), (float)narg(a, "gain", 1));
        return true;
    }
    if (verb == "duck") {
        DuckRule r;
        r.trigger = sarg(a, "trigger");
        r.target = sarg(a, "target");
        if (r.trigger.empty() || r.target.empty()) { error = "world.duck needs a `trigger` and a `target` group"; return false; }
        r.depth_db = narg(a, "depth_db", r.depth_db);
        r.threshold = narg(a, "threshold", r.threshold);
        r.attack = narg(a, "attack", r.attack);
        r.release = narg(a, "release", r.release);
        duck(r);
        return true;
    }
    if (verb == "budget") {
        set_budget((int)narg(a, "voices", 0), narg(a, "threshold", 1e-3));
        return true;
    }
    if (verb == "update") {
        update(narg(a, "dt", 0.02));
        return true;
    }
    if (verb == "status") {
        data = cJSON_CreateObject();
        cJSON* ls = cJSON_AddArrayToObject(data, "listeners");
        {
            std::lock_guard<std::recursive_mutex> lk(impl_->mu);
            for (const auto& [id, l] : impl_->listeners) {
                cJSON* j = cJSON_CreateObject();
                cJSON_AddStringToObject(j, "id", id.c_str());
                cJSON_AddItemToObject(j, "pos", vjson(l.pos));
                cJSON_AddBoolToObject(j, "attached", l.attached);
                cJSON_AddStringToObject(j, "hearing", l.hearing == Hearing::Communal ? "communal" : "individual");
                cJSON_AddNumberToObject(j, "speakers", l.speakers.empty() ? 2 : (double)l.speakers.size());
                cJSON_AddItemToArray(ls, j);
            }
        }
        cJSON* es = cJSON_AddArrayToObject(data, "emitters");
        for (const EmitterStatus& e : emitters()) {
            cJSON* j = cJSON_CreateObject();
            cJSON_AddStringToObject(j, "id", e.id.c_str());
            cJSON_AddStringToObject(j, "patch", e.patch.c_str());
            if (!e.group.empty()) cJSON_AddStringToObject(j, "group", e.group.c_str());
            cJSON_AddItemToObject(j, "pos", vjson(e.pos));
            cJSON_AddBoolToObject(j, "active", e.active);
            cJSON_AddNumberToObject(j, "distance", e.distance);
            cJSON_AddNumberToObject(j, "azimuth", e.azimuth);
            cJSON_AddNumberToObject(j, "audibility", e.audibility);
            cJSON_AddItemToArray(es, j);
        }
        return true;
    }
    error = "unknown world verb '" + verb + "' (`describe` lists them)";
    return false;
}

} // namespace vls
