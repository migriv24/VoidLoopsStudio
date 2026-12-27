/*
 * core_test.cpp — the engine's fundamentals (2026-11-22): the processor graph,
 * patches and instances, local controls, clocks, virtual instances, N channels,
 * groups. Every case builds snapshots with an explicit `graph` and measures what
 * comes out.
 */
#include "vls/engine.hpp"
#include "vls/processor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (cond) ++g_pass;                                                    \
        else {                                                                 \
            ++g_fail;                                                          \
            std::printf("  FAIL %s:%d: %s — ", __FILE__, __LINE__, #cond);    \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

std::string num(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.9g", v);
    return b;
}

std::string note(double start, double len, int pitch = 60, int vel = 127) {
    return "{\"pitch\":" + std::to_string(pitch) + ",\"velocity\":" + std::to_string(vel) + ",\"start_s\":" + num(start) +
           ",\"length_s\":" + num(len) + "}";
}

/* A voice in the reference's shape (route kept minimal: the graph is what runs). */
std::string voice(const std::string& gen, const std::string& notes, const std::string& content = "\"wave\":\"sine\"",
                  const std::string& extra = "") {
    return "{\"generator\":\"" + gen + "\",\"kind\":\"osc\",\"content\":{" + content + "},\"sequencer\":{\"name\":\"seq_" + gen +
           "\"},\"sample\":null,\"effects\":[],\"notes\":[" + notes + "],\"route\":[\"" + gen + "\"]" + extra + "}";
}

std::string node(const std::string& id, const std::string& kind, const std::string& params = "") {
    return "{\"id\":\"" + id + "\",\"kind\":\"" + kind + "\",\"params\":{" + params + "}}";
}
std::string edge(const std::string& a, const std::string& b, const std::string& port = "") {
    return "{\"from\":\"" + a + "\",\"to\":\"" + b + "\"" + (port.empty() ? "" : ",\"port\":\"" + port + "\"") + "}";
}

std::string snap(const std::vector<std::string>& voices, const std::vector<std::string>& nodes,
                 const std::vector<std::string>& edges, double duration = 0, const std::string& tail = "") {
    auto join = [](const std::vector<std::string>& v) {
        std::string s;
        for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + v[i];
        return s;
    };
    return "{\"meta\":{\"ppqn\":96,\"bpm\":120,\"beats_per_bar\":4,\"duration_s\":" + num(duration) + "},\"voices\":[" +
           join(voices) + "],\"outputs\":[],\"graph\":{\"nodes\":[" + join(nodes) + "],\"edges\":[" + join(edges) + "]}" + tail + "}";
}

/* osc → output, holding one long note */
std::string tone_patch(int pitch = 69, double secs = 4.0, const std::string& tail = "", const std::string& out_params = "") {
    return snap({voice("o", note(0, secs, pitch))}, {node("o", "osc"), node("out", "output", out_params)}, {edge("o", "out")}, secs, tail);
}

std::vector<float> pull(vls::Engine& e, int frames) {
    const int ch = e.channels();
    std::vector<float> buf((size_t)frames * ch);
    e.process(buf.data(), frames);
    return buf;
}

float peak_ch(const std::vector<float>& x, int ch, int nch, size_t from = 0) {
    float p = 0;
    for (size_t i = from * nch + ch; i < x.size(); i += nch) p = std::max(p, std::fabs(x[i]));
    return p;
}

// ── the graph ────────────────────────────────────────────────────────────────

void test_a_mix_is_a_bus() {
    std::printf("the graph: a limiter after a mix limits the SUM\n");
    // two full-scale-ish sines into one mix, a 0.3 limiter after it
    const std::string s = snap({voice("a", note(0, 1, 60)), voice("b", note(0, 1, 67))},
                               {node("a", "osc"), node("b", "osc"), node("m", "mix"),
                                node("lim", "limiter", "\"amount\":0.3"), node("out", "output")},
                               {edge("a", "m"), edge("b", "m"), edge("m", "lim"), edge("lim", "out")}, 1);
    std::vector<float> st;
    std::string err;
    CHECK(vls::Engine::render_offline({{"p", s}}, "", 48000, false, 0, st, err), "%s", err.c_str());
    float pk = 0;
    for (float x : st) pk = std::max(pk, std::fabs(x));
    CHECK(pk <= 0.3001f && pk > 0.29f, "the bus is limited once, at 0.3 (peak %.4f; per-voice copies would reach 0.6)", pk);
}

void test_sidechain_ducks() {
    std::printf("the graph: a compressor listening on its side port ducks the bed\n");
    // bed (C4, the whole time) → comp(in) → out ; voice (from 1 s) → comp(side) only
    const std::string s = snap({voice("bed", note(0, 2, 60)), voice("vo", note(1, 1, 76))},
                               {node("bed", "osc"), node("vo", "osc"),
                                node("comp", "compressor", "\"threshold\":-30,\"ratio\":20,\"attack\":0.005,\"release\":0.1"),
                                node("out", "output")},
                               {edge("bed", "comp"), edge("vo", "comp", "side"), edge("comp", "out")}, 2);
    std::vector<float> st;
    std::string err;
    CHECK(vls::Engine::render_offline({{"p", s}}, "", 48000, false, 0, st, err), "%s", err.c_str());
    auto rms = [&](double a, double b) {
        double acc = 0;
        size_t n = 0;
        for (size_t i = (size_t)(a * 48000); i < (size_t)(b * 48000); ++i, ++n) acc += st[2 * i] * st[2 * i];
        return std::sqrt(acc / std::max<size_t>(n, 1));
    };
    const double before = rms(0.5, 0.9), during = rms(1.2, 1.8);
    CHECK(before > 0.2, "the bed is heard alone (%.3f)", before);
    CHECK(during < before * 0.2, "pressed down while the side port hears the voice (%.3f vs %.3f)", during, before);
}

class Invert final : public vls::Processor {
public:
    void process(float* L, float* R, int n, const float*, const float*) override {
        for (int i = 0; i < n; ++i) { L[i] = -L[i]; R[i] = -R[i]; }
    }
};

void test_a_host_registers_a_processor() {
    std::printf("the registry: a host adds a processor kind and a snapshot uses it\n");
    vls::register_processor({"invert", {"in"}, {}, "flip polarity", false,
                             [](const vls::Params&) { return std::make_unique<Invert>(); }});
    CHECK(vls::find_processor("invert") != nullptr, "registered");
    const std::string plain = snap({voice("o", note(0, 0.2, 69))}, {node("o", "osc"), node("out", "output")}, {edge("o", "out")}, 0.2);
    const std::string flip = snap({voice("o", note(0, 0.2, 69))}, {node("o", "osc"), node("x", "invert"), node("out", "output")},
                                  {edge("o", "x"), edge("x", "out")}, 0.2);
    std::vector<float> a, b;
    std::string err;
    vls::Engine::render_offline({{"p", plain}}, "", 48000, false, 0, a, err);
    CHECK(vls::Engine::render_offline({{"p", flip}}, "", 48000, false, 0, b, err), "%s", err.c_str());
    double worst = 0;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) worst = std::max(worst, (double)std::fabs(a[i] + b[i]));
    CHECK(!a.empty() && a.size() == b.size() && worst < 1e-6, "exactly the polarity flipped (worst %.2e)", worst);
}

void test_the_graph_refuses_with_a_sentence() {
    std::printf("the graph: a cycle, an unknown kind, a wrong port are refused\n");
    vls::Engine e(48000);
    auto cyc = e.define("c", snap({voice("o", note(0, 1))}, {node("o", "osc"), node("g1", "gain"), node("g2", "gain"), node("out", "output")},
                                  {edge("o", "g1"), edge("g1", "g2"), edge("g2", "g1"), edge("g2", "out")}));
    CHECK(!cyc.ok && cyc.error.find("cycle") != std::string::npos, "cycle: %s", cyc.error.c_str());
    auto unk = e.define("u", snap({voice("o", note(0, 1))}, {node("o", "osc"), node("w", "wobble"), node("out", "output")},
                                  {edge("o", "w"), edge("w", "out")}));
    CHECK(!unk.ok && unk.error.find("wobble") != std::string::npos, "unknown kind: %s", unk.error.c_str());
    auto port = e.define("p", snap({voice("o", note(0, 1))}, {node("o", "osc"), node("g", "gain"), node("out", "output")},
                                   {edge("o", "g", "side"), edge("g", "out")}));
    CHECK(!port.ok && port.error.find("port") != std::string::npos, "port: %s", port.error.c_str());
}

// ── patches and instances ────────────────────────────────────────────────────

void test_instances_with_locals() {
    std::printf("instances: one patch, three copies, each its own intensity\n");
    vls::Engine e(48000);
    // output gain = world-in "intensity": local where given, else the global
    const std::string tail =
        ",\"bindings\":[{\"node\":\"out\",\"field\":\"gain\",\"expr\":{\"op\":\"world\",\"name\":\"intensity\",\"default\":0.5}}]";
    auto rep = e.define("fountain", tone_patch(69, 4.0, tail));
    CHECK(rep.ok, "%s", rep.error.c_str());
    vls::SpawnOptions quiet, loud, plain;
    quiet.clock = loud.clock = plain.clock = vls::Clock::Free;
    quiet.locals = {{"intensity", 0.0f}};
    loud.locals = {{"intensity", 1.0f}};
    CHECK(e.spawn("f1", "fountain", quiet).ok && e.spawn("f2", "fountain", loud).ok && e.spawn("f3", "fountain", plain).ok, "spawned");
    pull(e, 9600);
    vls::Status st = e.status();
    auto peak = [&](const std::string& n) {
        for (auto& s : st.slots) if (s.name == n) return s.peak_l;
        return -1.0f;
    };
    CHECK(peak("f1") < 1e-4, "local 0: silent (%.4f)", peak("f1"));
    CHECK(peak("f2") > 0.4, "local 1: full (%.4f)", peak("f2"));
    CHECK(std::fabs(peak("f3") - 0.5f * peak("f2")) < 0.02, "no local: the global's default, half (%.4f)", peak("f3"));
    // a local set later; and the global moves only the instance that has no local
    e.set_local("f1", "intensity", 1.0f);
    e.set_control("intensity", 0.0f);
    pull(e, 9600);
    e.status();           // a fresh window for the peaks
    pull(e, 4800);
    st = e.status();
    CHECK(peak("f1") > 0.4 && peak("f3") < 0.02 && peak("f2") > 0.4, "f1 up by its local, f3 down by the global (%.3f %.3f)", peak("f1"), peak("f3"));
}

void test_clocks() {
    std::printf("clocks: a free instance runs without the transport; a transport one waits for play\n");
    vls::Engine e(48000);
    e.define("t", tone_patch(69, 2.0));
    vls::SpawnOptions free;
    free.clock = vls::Clock::Free;
    e.spawn("ambience", "t", free);
    e.spawn("music", "t");   // transport
    pull(e, 4800);
    vls::Status st = e.status();
    float amb = 0, mus = 0;
    for (auto& s : st.slots) (s.name == "ambience" ? amb : mus) = s.peak_l;
    CHECK(amb > 0.3 && mus < 1e-6, "ambience plays, music waits (%.3f %.3f)", amb, mus);
    e.play();
    pull(e, 4800);
    st = e.status();
    for (auto& s : st.slots) (s.name == "ambience" ? amb : mus) = s.peak_l;
    CHECK(mus > 0.3, "play starts the music (%.3f)", mus);
    e.stop();
    pull(e, 4800);
    e.status();
    pull(e, 4800);
    st = e.status();
    for (auto& s : st.slots) (s.name == "ambience" ? amb : mus) = s.peak_l;
    CHECK(amb > 0.3 && mus < 1e-3, "stop silences only the transport's (%.3f %.3f)", amb, mus);
}

void test_virtual_keeps_its_clock() {
    std::printf("virtual: no sound, no CPU, the clock running\n");
    vls::Engine e(48000);
    e.define("t", tone_patch(69, 10.0));
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    e.spawn("bird", "t", o);
    pull(e, 4800);
    e.status();
    e.set_active("bird", false);
    pull(e, 48000);   // one second, virtual
    vls::Status st = e.status();
    CHECK(st.slots.size() == 1 && st.slots[0].peak_l < 1e-6 && !st.slots[0].active, "silent while virtual (%.4f)", st.slots[0].peak_l);
    CHECK(st.slots[0].position_s > 1.05, "its clock kept running (%.2f s)", st.slots[0].position_s);
    e.set_active("bird", true);
    pull(e, 4800);
    st = e.status();
    CHECK(st.slots[0].active, "back");
}

void test_spawn_despawn_recycles_slots() {
    std::printf("instances: 600 spawns and despawns through 256 slots\n");
    vls::Engine e(48000);
    e.define("blip", snap({voice("o", note(0, 0.01))}, {node("o", "osc"), node("out", "output")}, {edge("o", "out")}, 0.01));
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    int ok = 0;
    for (int i = 0; i < 600; ++i) {
        if (e.spawn("b" + std::to_string(i), "blip", o).ok) ++ok;
        pull(e, 256);
        e.despawn("b" + std::to_string(i));
        pull(e, 2048);   // the 20 ms tail fade, then the slot comes back
        if (i % 50 == 0) e.status();
    }
    e.status();
    CHECK(ok == 600, "every spawn found a slot (%d/600)", ok);
    CHECK(e.instances().empty(), "none left (%zu)", e.instances().size());
}

void test_n_channels_and_placement() {
    std::printf("channels: 4 out, an instance placed on channel 3 only\n");
    vls::Engine e(48000, 4);
    e.define("t", tone_patch(69, 2.0));
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    o.matrix = std::vector<float>(8, 0.0f);
    o.matrix[6] = 0.5f;   // L → ch3
    o.matrix[7] = 0.5f;   // R → ch3
    e.spawn("x", "t", o);
    auto out = pull(e, 4800);
    CHECK(peak_ch(out, 3, 4) > 0.4 && peak_ch(out, 0, 4) == 0 && peak_ch(out, 1, 4) == 0 && peak_ch(out, 2, 4) == 0,
          "only channel 3 (%.3f; others %.3f %.3f %.3f)", peak_ch(out, 3, 4), peak_ch(out, 0, 4), peak_ch(out, 1, 4), peak_ch(out, 2, 4));
    std::vector<float> m(8, 0.0f);
    m[0] = 1;   // move it to channel 0
    e.set_matrix("x", m);
    pull(e, 512);
    out = pull(e, 4800);
    CHECK(peak_ch(out, 0, 4) > 0.4 && peak_ch(out, 3, 4) < 1e-6, "moved to channel 0, ramped (%.3f %.3f)", peak_ch(out, 0, 4), peak_ch(out, 3, 4));
}

void test_groups() {
    std::printf("groups: a bus gain, and a level anyone can read\n");
    vls::Engine e(48000);
    e.define("t", tone_patch(69, 4.0));
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    o.group = "music";
    e.spawn("m", "t", o);
    pull(e, 4800);
    auto g = e.groups();
    CHECK(g.size() == 1 && g[0].name == "music" && g[0].level > 0.3, "music's level (%.3f)", g.empty() ? 0 : g[0].level);
    auto g2 = e.groups();
    CHECK(!g2.empty() && g2[0].level > 0.3, "a read does not reset it (%.3f)", g2.empty() ? 0 : g2[0].level);
    e.set_group_gain("music", 0.0f);
    pull(e, 4800);
    auto out = pull(e, 4800);
    CHECK(peak_ch(out, 0, 2) < 1e-4, "group gain 0: silent (%.5f)", peak_ch(out, 0, 2));
}

void test_redefine_replaces_every_instance() {
    std::printf("patches: redefining one live-replaces all its instances\n");
    vls::Engine e(48000);
    e.define("t", tone_patch(57, 4.0));
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    e.spawn("a", "t", o);
    e.spawn("b", "t", o);
    pull(e, 4800);
    e.define("t", tone_patch(69, 4.0, "", "\"gain\":0"));   // redefined: silent
    pull(e, 4800);
    e.status();
    pull(e, 4800);
    vls::Status st = e.status();
    CHECK(st.slots.size() == 2 && st.slots[0].peak_l < 1e-4 && st.slots[1].peak_l < 1e-4, "both replaced (%.4f %.4f)",
          st.slots.size() > 0 ? st.slots[0].peak_l : -1, st.slots.size() > 1 ? st.slots[1].peak_l : -1);
}

void test_buses_and_sends() {
    std::printf("buses: three instances send to one shared room\n");
    vls::Engine e(48000);
    // the room: input → reverb (all wet) → output
    auto r = e.define("room", snap({}, {node("in", "input"), node("rv", "reverb", "\"amount\":1"), node("out", "output")},
                                   {edge("in", "rv"), edge("rv", "out")}));
    CHECK(r.ok, "%s", r.error.c_str());
    e.define("step", snap({voice("o", note(0, 0.2, 72))}, {node("o", "osc"), node("out", "output")},
                          {edge("o", "out")}, 0.5));
    vls::SpawnOptions o;
    o.clock = vls::Clock::Free;
    CHECK(e.spawn("room", "room", o).ok, "the bus");
    vls::SpawnOptions unplaced = o;
    unplaced.matrix = std::vector<float>(2 * vls::kMaxChannels, 0.0f);   // dry not placed anywhere; sends still go
    for (int i = 0; i < 3; ++i) {
        CHECK(e.spawn("s" + std::to_string(i), "step", unplaced).ok, "a sender");
        CHECK(e.set_send("s" + std::to_string(i), "room", 0.5f), "a send");
    }
    pull(e, 4800);
    e.status();
    pull(e, 4800);
    vls::Status st = e.status();
    float room = 0;
    for (auto& x : st.slots) if (x.name == "room") room = x.peak_l;
    CHECK(room > 0.01, "the room rings with what was sent (%.4f)", room);
    CHECK(std::fabs(st.peak_l - room) < 0.02, "and is all that is heard: the senders are unplaced (out %.4f, room %.4f)", st.peak_l, room);
    CHECK(!e.set_send("s0", "nobody", 1), "a send to nothing is refused");
    CHECK(!e.define("bad", snap({voice("o", note(0, 1))}, {node("o", "osc"), node("in", "input"), node("out", "output")},
                                {edge("o", "in"), edge("in", "out")})).ok, "nothing is wired INTO an input");
    for (int i = 0; i < 3; ++i) e.despawn("s" + std::to_string(i));
    pull(e, 48000 * 3);   // the steps are gone; the reverb tail rings out
    e.status();
    pull(e, 4800);
    st = e.status();
    for (auto& x : st.slots) if (x.name == "room") room = x.peak_l;
    CHECK(room < 1e-4, "with no senders the room falls silent (%.6f)", room);
}

} // namespace

int main() {
    test_a_mix_is_a_bus();
    test_sidechain_ducks();
    test_a_host_registers_a_processor();
    test_the_graph_refuses_with_a_sentence();
    test_instances_with_locals();
    test_clocks();
    test_virtual_keeps_its_clock();
    test_spawn_despawn_recycles_slots();
    test_n_channels_and_placement();
    test_groups();
    test_redefine_replaces_every_instance();
    test_buses_and_sends();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
