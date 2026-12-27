/*
 * world_test.cpp — the world audio mixer, in two worlds at once: a game (one
 * listener with ears, an emitter moving round it) and a theme park (speakers on
 * poles at fixed places, a fountain near one of them). Then the policies:
 * perceptions a patch reacts to, the budget, ducking, beds, the verbs.
 */
#include "vls/engine.hpp"
#include "vls/session.hpp"
#include "vls/world.hpp"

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

/* osc (one long note) → [lowpass] → output; optional tail (bindings, triggers) */
std::string patch(int pitch, const std::string& wave = "sine", bool lowpass = false, const std::string& tail = "",
                  const std::string& voice_extra = "", double secs = 30, const std::string& content_extra = "") {
    const std::string notes = secs > 0 ? "{\"pitch\":" + std::to_string(pitch) + ",\"velocity\":127,\"start_s\":0,\"length_s\":" + num(secs) + "}" : "";
    std::string nodes = "{\"id\":\"o\",\"kind\":\"osc\",\"params\":{}},{\"id\":\"out\",\"kind\":\"output\",\"params\":{}}";
    std::string edges = lowpass ? "{\"from\":\"o\",\"to\":\"lp\"},{\"from\":\"lp\",\"to\":\"out\"}" : "{\"from\":\"o\",\"to\":\"out\"}";
    if (lowpass) nodes += ",{\"id\":\"lp\",\"kind\":\"lowpass\",\"params\":{\"amount\":12000}}";
    return "{\"meta\":{\"bpm\":120,\"duration_s\":" + num(secs) + "},\"voices\":[{\"generator\":\"o\",\"kind\":\"osc\",\"content\":{\"wave\":\"" +
           wave + "\"" + content_extra + "},\"sequencer\":{\"name\":\"s\"},\"notes\":[" + notes + "],\"route\":[\"o\"]" + voice_extra + "}],"
           "\"graph\":{\"nodes\":[" + nodes + "],\"edges\":[" + edges + "]}" + tail + "}";
}

std::vector<float> pull(vls::Engine& e, int frames) {
    std::vector<float> b((size_t)frames * e.channels());
    e.process(b.data(), frames);
    return b;
}

double rms_ch(const std::vector<float>& x, int ch, int nch) {
    double s = 0;
    size_t n = 0;
    for (size_t i = ch; i < x.size(); i += nch, ++n) s += (double)x[i] * x[i];
    return std::sqrt(s / std::max<size_t>(n, 1));
}

/* settle placement ramps, then measure */
std::vector<float> listen(vls::Engine& e, vls::World& w, int frames = 9600) {
    w.update(0.02);
    pull(e, 1024);
    return pull(e, frames);
}

void test_game_listener_pans_by_direction() {
    std::printf("a game: one listener with ears; the emitter goes round it\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    e.define("hum", patch(57));
    w.set_listener("player", {});   // at the origin, facing +z, stereo ears
    vls::EmitterSpec s;
    s.patch = "hum";
    s.pos = {-5, 0, 0};             // to the left
    CHECK(w.add_emitter("bee", s).ok, "added");
    auto x = listen(e, w);
    double L = rms_ch(x, 0, 2), R = rms_ch(x, 1, 2);
    CHECK(L > 0.05 && R < L * 0.05, "left: heard in the left ear (L %.4f R %.4f)", L, R);
    w.move_emitter("bee", {5, 0, 0});
    x = listen(e, w);
    L = rms_ch(x, 0, 2), R = rms_ch(x, 1, 2);
    CHECK(R > 0.05 && L < R * 0.05, "right: the right ear (L %.4f R %.4f)", L, R);
    w.move_emitter("bee", {0, 0, 5});
    x = listen(e, w);
    L = rms_ch(x, 0, 2), R = rms_ch(x, 1, 2);
    CHECK(std::fabs(L - R) < 0.02 * L, "ahead: both ears alike (L %.4f R %.4f)", L, R);
    w.move_emitter("bee", {0, 0, -5});
    x = listen(e, w);
    double bl = rms_ch(x, 0, 2), br = rms_ch(x, 1, 2);
    CHECK(std::fabs(bl - br) < 0.02 * bl, "behind: both ears alike, never a jump (L %.4f R %.4f)", bl, br);
    // the listener turns to face the bee at (-5, 0, 0): now it is ahead
    w.move_emitter("bee", {-5, 0, 0});
    vls::Vec3 fwd{-1, 0, 0};
    w.move_listener("player", {0, 0, 0}, &fwd);
    x = listen(e, w);
    L = rms_ch(x, 0, 2), R = rms_ch(x, 1, 2);
    CHECK(std::fabs(L - R) < 0.02 * L, "the listener turned to face it: centered (L %.4f R %.4f)", L, R);
}

void test_distance() {
    std::printf("distance: inverse rolloff, and silence past max_distance\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    e.define("hum", patch(57));
    w.set_listener("player", {});
    vls::EmitterSpec s;
    s.patch = "hum";
    s.pos = {0, 0, 2};
    s.max_distance = 50;
    w.add_emitter("near", s);
    auto x = listen(e, w);
    const double near = rms_ch(x, 0, 2);
    w.move_emitter("near", {0, 0, 20});
    x = listen(e, w);
    const double far = rms_ch(x, 0, 2);
    // inverse, min 1: 1/2 vs 1/20 → a factor of 10
    CHECK(std::fabs(near / far - 10.0) < 0.3, "2 m vs 20 m: a factor of 10 (%.2f)", near / far);
    w.move_emitter("near", {0, 0, 60});
    x = listen(e, w);
    CHECK(rms_ch(x, 0, 2) < 1e-6, "beyond max_distance: unheard (%.2e)", rms_ch(x, 0, 2));
}

void test_theme_park_fixed_speakers() {
    std::printf("a theme park: four speaker poles at fixed places, a fountain near one\n");
    vls::Engine e(48000, 4);
    vls::World w(e, false);
    e.define("water", patch(64, "noise"));
    vls::ListenerSpec plaza;
    plaza.attached = false;
    plaza.pos = {0, 0, 0};
    plaza.speakers = {{0, {-10, 3, 10}, 1}, {1, {10, 3, 10}, 1}, {2, {-10, 3, -10}, 1}, {3, {10, 3, -10}, 1}};
    w.set_listener("plaza", plaza);
    vls::EmitterSpec f;
    f.patch = "water";
    f.pos = {9, 0, -9};   // beside pole 3
    f.max_distance = 200;
    CHECK(w.add_emitter("fountain", f).ok, "added");
    auto x = listen(e, w);
    double r[4];
    for (int c = 0; c < 4; ++c) r[c] = rms_ch(x, c, 4);
    CHECK(r[3] > r[0] && r[3] > r[1] && r[3] > r[2], "pole 3 is loudest (%.4f %.4f %.4f %.4f)", r[0], r[1], r[2], r[3]);
    CHECK(r[0] < r[3] * 0.25, "the far pole is much quieter (%.4f vs %.4f)", r[0], r[3]);
    CHECK(r[0] > 0, "but DBAP keeps every pole alive (%.5f)", r[0]);
    // a parade passes through the middle: every pole alike
    w.move_emitter("fountain", {0, 0, 0});
    x = listen(e, w);
    for (int c = 0; c < 4; ++c) r[c] = rms_ch(x, c, 4);
    const double hi = *std::max_element(r, r + 4), lo = *std::min_element(r, r + 4);
    CHECK(lo > hi * 0.95, "at the centre, all four poles share it (%.4f..%.4f)", lo, hi);
}

void test_perception_drives_the_patch() {
    std::printf("perceptions: a patch decides what distance sounds like (emitter:distance → lowpass)\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    // cutoff = map(emitter:distance, 1..30 → 12000..400 Hz)
    const std::string tail =
        ",\"bindings\":[{\"node\":\"lp\",\"field\":\"amount\",\"expr\":{\"op\":\"map\",\"in\":{\"op\":\"world\",\"name\":\"emitter:distance\"},"
        "\"in_min\":1,\"in_max\":30,\"out_min\":12000,\"out_max\":400}}]";
    auto rep = e.define("engine-hum", patch(45, "saw", true, tail));
    CHECK(rep.ok, "%s", rep.error.c_str());
    w.set_listener("player", {});
    vls::EmitterSpec s;
    s.patch = "engine-hum";
    s.pos = {0, 0, 1.5};
    s.model = vls::Rolloff::None;   // so loudness does not hide the colour
    w.add_emitter("car", s);
    auto hf = [](const std::vector<float>& x) {
        double a = 0;
        for (size_t i = 2; i < x.size(); i += 2) a += (x[i] - x[i - 2]) * (x[i] - x[i - 2]);
        return a;
    };
    auto x = listen(e, w);
    const double near = hf(x);
    w.move_emitter("car", {0, 0, 28});
    pull(e, 4800);
    x = listen(e, w);
    const double far = hf(x);
    CHECK(far < near * 0.2, "far away it is darker, by the patch's own rule (%.3g vs %.3g)", far, near);
    auto st = w.emitters();
    CHECK(st.size() == 1 && std::fabs(st[0].distance - 28) < 1e-6, "its distance, perceived (%.2f)", st.empty() ? 0 : st[0].distance);
}

void test_budget() {
    std::printf("the budget: three birds, room for one\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    e.define("chirp", patch(84));
    w.set_listener("player", {});
    const double zs[3] = {3, 10, 30};
    for (int i = 0; i < 3; ++i) {
        vls::EmitterSpec s;
        s.patch = "chirp";
        s.pos = {0, 0, zs[i]};
        w.add_emitter("bird" + std::to_string(i), s);
    }
    w.set_budget(1);
    w.update(0.02);
    int active = 0;
    std::string who;
    for (auto& em : w.emitters()) if (em.active) { ++active; who = em.id; }
    CHECK(active == 1 && who == "bird0", "only the nearest renders (%d, %s)", active, who.c_str());
    // the nearest flies away: the next comes in
    w.move_emitter("bird0", {0, 0, 90});
    w.update(0.02);
    who.clear();
    active = 0;
    for (auto& em : w.emitters()) if (em.active) { ++active; who = em.id; }
    CHECK(active == 1 && who == "bird1", "the next nearest takes the voice (%d, %s)", active, who.c_str());
    vls::Status st = e.status();
    int virt = 0;
    for (auto& s : st.slots) virt += !s.active;
    CHECK(virt == 2, "two are virtual in the engine (%d)", virt);
}

void test_ducking() {
    std::printf("ducking: an announcement presses the area music down, then lets it back\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    e.define("music", patch(48, "sine", false, "", "", 30));
    // an announcement: silent until its event, then a long note
    e.define("announce", patch(72, "sine", false, "", ",\"trigger\":{\"event\":\"speak\",\"pitch\":72,\"length_s\":1.0}", 0));
    w.set_listener("park", {});
    vls::EmitterSpec m;
    m.patch = "music";
    m.spatial = false;
    m.group = "music";
    w.add_emitter("bed", m);
    vls::EmitterSpec a;
    a.patch = "announce";
    a.pos = {0, 0, 1};
    a.group = "voice";
    w.add_emitter("pa", a);
    w.duck({"voice", "music", -18, 0.02, 0.05, 0.4});
    auto gain_of = [&](const std::string& g) {
        for (auto& x : e.groups()) if (x.name == g) return x.gain;
        return -1.0f;
    };
    for (int i = 0; i < 10; ++i) { pull(e, 960); w.update(0.02); }
    CHECK(gain_of("music") > 0.95, "music at full before (%.3f)", gain_of("music"));
    w.emitter_event("pa", "speak", 1.0f);
    for (int i = 0; i < 20; ++i) { pull(e, 960); w.update(0.02); }   // 0.4 s into the announcement
    const float during = gain_of("music");
    CHECK(during < 0.25, "pressed down while the voice is heard (%.3f; -18 dB is 0.126)", during);
    for (int i = 0; i < 150; ++i) { pull(e, 960); w.update(0.02); }  // 3 s: well after it ends
    CHECK(gain_of("music") > 0.9, "and back after (%.3f)", gain_of("music"));
}

void test_bed_keeps_its_stereo() {
    std::printf("a bed (not spatial): the music's own stereo, on the listener's left and right\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    e.define("left-only", patch(60, "sine", false, "", "", 30, ",\"pan\":-1"));
    w.set_listener("player", {});
    vls::EmitterSpec m;
    m.patch = "left-only";
    m.spatial = false;
    m.pos = {50, 0, 50};   // a bed's position does not place it
    w.add_emitter("bed", m);
    auto x = listen(e, w);
    CHECK(rms_ch(x, 0, 2) > 0.1 && rms_ch(x, 1, 2) < 1e-6, "left stays left (L %.4f R %.4f)", rms_ch(x, 0, 2), rms_ch(x, 1, 2));
}

void test_the_world_through_verbs() {
    std::printf("the world through the session's verbs\n");
    vls::Session s(48000, 2);
    auto ok = [&](const std::string& v, const std::string& a) {
        auto r = s.dispatch(v, a);
        if (!r.ok) std::printf("  %s %s -> %s\n", v.c_str(), a.c_str(), r.json.c_str());
        return r.ok;
    };
    CHECK(ok("define", "{\"patch\":\"hum\",\"snapshot\":" + patch(57) + "}"), "define");
    CHECK(ok("world.listener", "{\"id\":\"player\",\"pos\":[0,0,0],\"layout\":\"stereo\"}"), "listener");
    CHECK(ok("world.emitter", "{\"id\":\"bee\",\"patch\":\"hum\",\"pos\":[-4,0,0],\"props\":{\"anger\":0.3}}"), "emitter");
    CHECK(ok("world.move", "{\"emitter\":\"bee\",\"pos\":[4,0,0]}"), "move");
    CHECK(ok("world.prop", "{\"emitter\":\"bee\",\"name\":\"anger\",\"value\":0.9}"), "prop");
    CHECK(ok("world.set", "{\"property\":\"weather:rain\",\"value\":0.5}"), "set");
    CHECK(ok("world.budget", "{\"voices\":8}"), "budget");
    auto st = s.dispatch("world.status", "{}");
    CHECK(st.ok && st.json.find("\"bee\"") != std::string::npos && st.json.find("\"azimuth\":90") != std::string::npos,
          "status sees the bee at 90 degrees right: %s", st.json.c_str());
    CHECK(!s.dispatch("world.move", "{\"emitter\":\"wasp\",\"pos\":[0,0,0]}").ok, "an unknown emitter is refused");
    auto d = s.dispatch("describe", "{}");
    CHECK(d.json.find("world.emitter") != std::string::npos && d.json.find("\"compressor\"") != std::string::npos,
          "describe lists the world verbs and the processors");
    CHECK(ok("world.emitter.remove", "{\"id\":\"bee\"}"), "remove");
}

void test_two_listeners_split_channels() {
    std::printf("two listeners on their own channels (split screen; two zones)\n");
    vls::Engine e(48000, 4);
    vls::World w(e, false);
    e.define("hum", patch(57));
    vls::ListenerSpec p1, p2;
    p1.speakers = vls::World::layout("stereo", 0);
    p2.speakers = vls::World::layout("stereo", 2);
    p2.pos = {100, 0, 0};
    w.set_listener("p1", p1);
    w.set_listener("p2", p2);
    vls::EmitterSpec s;
    s.patch = "hum";
    s.pos = {0, 0, 3};    // near player 1, 100 m from player 2
    s.max_distance = 50;
    w.add_emitter("bee", s);
    auto x = listen(e, w);
    CHECK(rms_ch(x, 0, 4) > 0.05 && rms_ch(x, 2, 4) < 1e-6, "player 1 hears it, player 2 does not (%.4f %.5f)",
          rms_ch(x, 0, 4), rms_ch(x, 2, 4));
}

void test_a_plaza_shares_one_room() {
    std::printf("a plaza: every emitter sends to one shared room (a bus emitter)\n");
    vls::Engine e(48000);
    vls::World w(e, false);
    e.define("room", "{\"meta\":{},\"voices\":[],\"graph\":{\"nodes\":[{\"id\":\"in\",\"kind\":\"input\",\"params\":{}},"
                     "{\"id\":\"rv\",\"kind\":\"reverb\",\"params\":{\"amount\":1}},{\"id\":\"out\",\"kind\":\"output\",\"params\":{}}],"
                     "\"edges\":[{\"from\":\"in\",\"to\":\"rv\"},{\"from\":\"rv\",\"to\":\"out\"}]}}");
    e.define("hum", patch(57));
    w.set_listener("you", {});
    vls::EmitterSpec room;
    room.patch = "room";
    room.spatial = false;
    CHECK(w.add_emitter("room", room).ok, "the room");
    vls::EmitterSpec h;
    h.patch = "hum";
    h.pos = {-3, 0, 0};
    h.sends = {{"room", 0.4f}};
    auto rep = w.add_emitter("bee", h);
    CHECK(rep.ok && rep.warnings.empty(), "a sender, its send made (%zu warnings)", rep.warnings.size());
    listen(e, w);
    e.status();
    pull(e, 4800);
    vls::Status st = e.status();
    float room_pk = 0;
    for (auto& x : st.slots) if (x.name == "emitter:room") room_pk = x.peak_l;
    CHECK(room_pk > 0.01, "the room rings with the bee (%.4f)", room_pk);
    auto verbs = vls::World::verbs();
    bool has = false;
    for (auto& v : verbs) has |= v.verb == "send";
    CHECK(has, "world.send is a verb");
}

} // namespace

int main() {
    test_game_listener_pans_by_direction();
    test_distance();
    test_theme_park_fixed_speakers();
    test_perception_drives_the_patch();
    test_budget();
    test_ducking();
    test_bed_keeps_its_stereo();
    test_the_world_through_verbs();
    test_two_listeners_split_channels();
    test_a_plaza_shares_one_room();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
