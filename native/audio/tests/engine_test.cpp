/*
 * engine_test.cpp — vls_audio's behavior, by ear where it can be.
 *
 * Every case drives the engine through its public faces (Engine, Session, the
 * C ABI) and measures what came out: a pitch by zero crossings, an onset by
 * the first sample over a threshold, a seam by the jump across a loop's ends.
 */
#include "vls/engine.hpp"
#include "vls/session.hpp"
#include "vls/vls.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_fail = 0, g_pass = 0;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (cond) {                                                   \
            ++g_pass;                                                 \
        } else {                                                      \
            ++g_fail;                                                 \
            std::printf("  FAIL %s:%d: %s — ", __FILE__, __LINE__, #cond); \
            std::printf(__VA_ARGS__);                                 \
            std::printf("\n");                                        \
        }                                                             \
    } while (0)

/* A one-voice snapshot, in the reference's shape. `extra_content` is spliced
 * into the generator's content, `effects` is the JSON array, `tail` is extra
 * top-level keys (controls, bindings) with a leading comma. */
std::string snap(const std::string& notes, const std::string& extra_content = "",
                 const std::string& effects = "[]", double duration_s = 0, const std::string& voice_extra = "",
                 const std::string& tail = "", double bpm = 120, const std::string& kind = "osc",
                 const std::string& gen = "osc1") {
    // sine unless the case names its own wave (a duplicate key would be ignored)
    std::string content = extra_content.find("\"wave\"") == std::string::npos ? "\"wave\":\"sine\"" + extra_content
                                                                             : extra_content.substr(1);
    char meta[256];
    std::snprintf(meta, sizeof meta,
                  "{\"ppqn\":96,\"bpm\":%g,\"beats_per_bar\":4,\"beat_unit\":4,\"duration_ticks\":0,\"duration_s\":%g}",
                  bpm, duration_s);
    return std::string("{\"meta\":") + meta + ",\"voices\":[{\"generator\":\"" + gen + "\",\"kind\":\"" + kind +
           "\",\"content\":{" + content + "},\"sequencer\":{\"name\":\"seq\"},"
           "\"clock\":null,\"sample\":null,\"effects\":" + effects + ",\"notes\":[" + notes +
           "],\"route\":[\"" + gen + "\",\"output1\"]" + voice_extra + "}],"
           "\"outputs\":[{\"name\":\"output1\",\"gain\":1}]" + tail + "}";
}

std::string note(double start_s, double len_s, int pitch = 60, int vel = 127) {
    char b[160];
    std::snprintf(b, sizeof b, "{\"pitch\":%d,\"velocity\":%d,\"start_s\":%g,\"length_s\":%g}", pitch, vel,
                  start_s, len_s);
    return b;
}

std::vector<float> left(const std::vector<float>& st) {
    std::vector<float> m(st.size() / 2);
    for (size_t i = 0; i < m.size(); ++i) m[i] = st[2 * i];
    return m;
}

double zc_hz(const std::vector<float>& x, size_t a, size_t b, int sr) {
    int z = 0;
    for (size_t i = a + 1; i < b && i < x.size(); ++i)
        if ((x[i - 1] < 0) != (x[i] < 0)) ++z;
    return z / 2.0 / ((double)(b - a) / sr);
}

double rms(const std::vector<float>& x, size_t a, size_t b) {
    double s = 0;
    for (size_t i = a; i < b && i < x.size(); ++i) s += (double)x[i] * x[i];
    return std::sqrt(s / std::max<size_t>(1, b - a));
}

long onset(const std::vector<float>& x, float thr = 1e-3f, size_t from = 0) {
    for (size_t i = from; i < x.size(); ++i)
        if (std::fabs(x[i]) > thr) return (long)i;
    return -1;
}

bool render(const std::string& s, int sr, bool loop, std::vector<float>& out, double secs = 0) {
    std::string err;
    std::vector<std::string> warns;
    bool ok = vls::Engine::render_offline({{"main", s}}, "", sr, loop, secs, out, err, &warns);
    if (!ok) std::printf("  render error: %s\n", err.c_str());
    return ok;
}

/* Pull an engine directly, `frames` at a time, recording the left channel. */
void pull(vls::Engine& e, int frames, std::vector<float>& rec, int block = 128) {
    std::vector<float> buf(2 * block);
    while (frames > 0) {
        int n = std::min(frames, block);
        e.process(buf.data(), n);
        for (int i = 0; i < n; ++i) rec.push_back(buf[2 * i]);
        frames -= n;
    }
}

void test_pitch_and_window() {
    std::printf("pitch and window\n");
    std::vector<float> out;
    const int sr = 44100;
    CHECK(render(snap(note(0, 1.0, 69)), sr, false, out), "render");
    auto m = left(out);
    CHECK(m.size() == (size_t)sr, "window = the last note's end (got %zu frames)", m.size());
    double hz = zc_hz(m, 2000, 40000, sr);
    CHECK(std::fabs(hz - 440.0) < 2.0, "A4 by zero crossings, got %.2f Hz", hz);
}

void test_legacy_envelope_matches_reference() {
    std::printf("legacy envelope = the reference's declick\n");
    std::vector<float> out;
    const int sr = 44100;
    CHECK(render(snap(note(0, 0.1, 60, 127), ",\"wave\":\"saw\""), sr, false, out), "render");
    auto m = left(out);
    // backend.py: amp*env*saw(f*k/sr), env = min(k/ramp, (count-1-k)/ramp, 1)
    const int count = (int)std::llround(0.1 * sr), ramp = (int)(0.005 * sr);
    const double f = 440.0 * std::pow(2.0, (60 - 69) / 12.0);
    double worst = 0;
    for (int k = 0; k < count; ++k) {
        double env = std::min({(double)k / ramp, (double)(count - 1 - k) / ramp, 1.0});
        double t = f * k / sr;
        t -= std::floor(t);
        double want = 0.5 * env * (2 * t - 1);
        worst = std::max(worst, std::fabs(want - m[k]));
    }
    CHECK(worst < 1e-4, "sample-for-sample with backend.py, worst error %.2e", worst);
}

void test_adsr_release_rings_past_note_off() {
    std::printf("ADSR: the release rings after note-off\n");
    const int sr = 48000;
    vls::Engine e(sr);
    auto rep = e.load("main", snap(note(0, 0.2), ",\"attack\":0.01,\"release\":0.3", "[]", 4.0), "");
    CHECK(rep.ok, "load: %s", rep.error.c_str());
    e.play();
    std::vector<float> m;
    pull(e, (int)(0.8 * sr), m);
    double during = rms(m, (size_t)(0.25 * sr), (size_t)(0.3 * sr));
    double after = rms(m, (size_t)(0.55 * sr), (size_t)(0.6 * sr));
    CHECK(during > 0.01, "still sounding 50 ms after note-off (rms %.4f)", during);
    CHECK(after < 1e-6, "silent once the release is over (rms %.2e)", after);
}

void test_noise_and_filter() {
    std::printf("noise, and a lowpass that darkens it\n");
    const int sr = 48000;
    std::vector<float> raw, dark, again;
    CHECK(render(snap(note(0, 0.5), ",\"wave\":\"noise\""), sr, false, raw), "render raw");
    CHECK(render(snap(note(0, 0.5), ",\"wave\":\"noise\""), sr, false, again), "render again");
    CHECK(raw == again, "noise is deterministic per render (reproducible bounces)");
    CHECK(render(snap(note(0, 0.5), ",\"wave\":\"noise\"",
                      "[{\"name\":\"lp\",\"kind\":\"effect\",\"type\":\"lowpass\",\"amount\":300,\"feedback\":0.1}]"),
                 sr, false, dark), "render dark");
    auto r = left(raw), d = left(dark);
    double rr = rms(r, 1000, 20000), dr = rms(d, 1000, 20000);
    CHECK(rr > 0.1, "noise has energy (rms %.3f)", rr);
    // high-frequency content: the first difference's energy
    auto hf = [](const std::vector<float>& x) { double s = 0; for (size_t i = 1001; i < 20000; ++i) s += (x[i] - x[i - 1]) * (x[i] - x[i - 1]); return s; };
    CHECK(hf(d) < 0.05 * hf(r), "the lowpass removed most of the highs (%.3g vs %.3g)", hf(d), hf(r));
}

void test_seamless_loop() {
    std::printf("loop render: the tail wraps onto the start\n");
    const int sr = 44100;
    std::vector<float> once, loop;
    const std::string s = snap(note(0, 0.25) + "," + note(1.5, 0.25, 64), "",
                               "[{\"name\":\"echo\",\"kind\":\"effect\",\"type\":\"delay\",\"amount\":0.3,\"feedback\":0.6}]",
                               2.0);
    CHECK(render(s, sr, false, once), "render once");
    CHECK(render(s, sr, true, loop), "render loop");
    auto o = left(once), l = left(loop);
    CHECK(l.size() == (size_t)(2.0 * sr), "a loop render is exactly one cycle (%zu)", l.size());
    // the second note's echoes (from 1.5 s) spill past 2.0 s; in a loop they land at the start
    double head_once = rms(o, (size_t)(0.26 * sr), (size_t)(0.29 * sr));
    double head_loop = rms(l, (size_t)(0.26 * sr), (size_t)(0.29 * sr));
    CHECK(head_loop > head_once + 1e-4, "echoes of the last note arrive at the top (%.4f > %.4f)", head_loop, head_once);
    double seam = std::fabs(l.back() - l.front());
    CHECK(seam < 0.05, "the seam is continuous (jump %.4f)", seam);
}

void test_event_quantized_to_beat() {
    std::printf("event-in: the world plays a note, on the beat\n");
    const int sr = 48000;
    vls::Engine e(sr);
    // an SFX patch: no notes, a trigger; and a silent clock patch so the transport has a tempo
    std::string sfx = snap("", "", "[]", 0,
                           ",\"trigger\":{\"event\":\"land\",\"pitch\":72,\"length_s\":0.1,\"quantize\":\"beat\",\"velocity\":100}");
    auto rep = e.load("sfx", sfx, "");
    CHECK(rep.ok && rep.triggers == 1, "load: %s triggers=%d", rep.error.c_str(), rep.triggers);
    auto bed = e.load("bed", snap("", "", "[]", 4.0), "");
    CHECK(bed.ok, "bed load");
    e.play();
    std::vector<float> m;
    pull(e, (int)(0.3 * sr), m);            // 0.3 s in: the next beat at 120 BPM is 0.5 s
    e.send_event(e.event_id("land"), 1.0f, 0.0f, 0.0f);
    pull(e, (int)(0.5 * sr), m);
    long at = onset(m);
    long want = (long)(0.5 * sr);
    CHECK(at >= want && at < want + 8, "the note starts on beat 2 (sample %ld, want %ld)", at, want);
    double hz = zc_hz(m, (size_t)want + 600, (size_t)want + 4000, sr);
    CHECK(std::fabs(hz - 523.25) < 6, "at the trigger's pitch, C5 (%.1f Hz)", hz);
}

void test_event_while_stopped_plays_now() {
    std::printf("an event with the transport stopped plays now\n");
    const int sr = 48000;
    vls::Engine e(sr);
    e.load("sfx", snap("", "", "[]", 0, ",\"trigger\":{\"event\":\"jump\",\"pitch\":60,\"length_s\":0.1,\"quantize\":\"bar\"}"), "");
    std::vector<float> m;
    pull(e, 256, m);
    e.send_event(e.event_id("jump"));
    pull(e, 4800, m);
    long at = onset(m);
    CHECK(at >= 256 && at < 256 + 260, "heard within one block (sample %ld)", at);
}

void test_cue_on_the_bar() {
    std::printf("sections: a cued slot starts on the next bar\n");
    const int sr = 48000;
    vls::Engine e(sr);
    e.load("meadow", snap(note(0, 4.0, 48), "", "[]", 4.0), "");
    e.set_autostart("islands", false);
    e.load("islands", snap(note(0, 0.5, 79), "", "[]", 4.0, "", "", 120, "osc", "bells"), "");
    e.set_slot_gain("meadow", 0.0f);         // listen to the islands alone
    e.play();
    std::vector<float> m;
    pull(e, (int)(0.7 * sr), m);
    CHECK(onset(m, 1e-3f) < 0, "the islands are silent before the cue");
    e.cue("islands", true, vls::Quantize::Bar);
    pull(e, (int)(1.6 * sr), m);
    long at = onset(m, 1e-3f);
    long bar = (long)(2.0 * sr);             // 4/4 at 120 BPM
    CHECK(at >= bar && at < bar + 8, "starts on bar 2 (sample %ld, want %ld)", at, bar);
}

void test_world_control_moves_a_gain() {
    std::printf("world-in: a control the host sets moves the output's gain\n");
    const int sr = 48000;
    vls::Engine e(sr);
    const std::string tail =
        ",\"controls\":[{\"name\":\"world:level\",\"default\":0,\"min\":0,\"max\":1,\"smooth\":0.01}]"
        ",\"bindings\":[{\"node\":\"output1\",\"field\":\"gain\",\"expr\":{\"op\":\"world\",\"name\":\"world:level\"}}]";
    auto rep = e.load("main", snap(note(0, 3.0), "", "[]", 3.0, "", tail), "");
    CHECK(rep.ok && rep.bindings == 1, "load: %s bindings=%d", rep.error.c_str(), rep.bindings);
    e.play();
    std::vector<float> m;
    pull(e, sr / 2, m);
    CHECK(rms(m, sr / 4, sr / 2) < 1e-4, "silent while the control is 0 (%.2e)", rms(m, sr / 4, sr / 2));
    e.set_control(e.control_id("world:level"), 1.0f);
    pull(e, sr / 2, m);
    double loud = rms(m, sr * 3 / 4, sr);
    CHECK(loud > 0.2, "audible once the control is 1 (%.3f)", loud);
    // no zipper: the gain ramps, so no step bigger than the sine itself allows
    double worst = 0;
    for (size_t i = sr / 2 + 1; i < (size_t)(sr * 0.6); ++i) worst = std::max(worst, (double)std::fabs(m[i] - m[i - 1]));
    CHECK(worst < 0.05, "the move is smoothed (largest step %.4f)", worst);
}

void test_math_map_graph_live() {
    std::printf("a control graph (map → math) evaluated live\n");
    const int sr = 48000;
    vls::Engine e(sr);
    // tuning = map(world:speed, 0..1 → 0..12) + 0 : speed 1 raises the note an octave
    const std::string tail =
        ",\"controls\":[{\"name\":\"world:speed\",\"default\":0,\"min\":0,\"max\":1,\"smooth\":0}]"
        ",\"bindings\":[{\"node\":\"osc1\",\"field\":\"tuning\",\"expr\":{\"op\":\"math\",\"fn\":\"add\","
        "\"a\":{\"op\":\"map\",\"in\":{\"op\":\"world\",\"name\":\"world:speed\"},\"in_min\":0,\"in_max\":1,"
        "\"out_min\":0,\"out_max\":12},\"b\":{\"op\":\"const\",\"value\":0}}}]";
    e.load("main", snap(note(0, 3.0, 57), "", "[]", 3.0, "", tail), "");
    e.play();
    std::vector<float> m;
    pull(e, sr / 2, m);
    double lo = zc_hz(m, sr / 8, sr / 2, sr);
    e.set_control("world:speed", 1.0f);
    pull(e, sr / 2, m);
    double hi = zc_hz(m, sr * 5 / 8, sr, sr);
    CHECK(std::fabs(lo - 220) < 3 && std::fabs(hi - 440) < 4, "A3 → A4 (%.1f → %.1f Hz)", lo, hi);
}

void test_live_replace_keeps_place() {
    std::printf("a live edit replaces a slot in place\n");
    const int sr = 48000;
    vls::Engine e(sr);
    e.load("main", snap(note(0, 4.0, 60), "", "[]", 4.0), "");
    e.play();
    std::vector<float> m;
    pull(e, sr, m);
    auto rep = e.load("main", snap(note(0, 4.0, 67), "", "[]", 4.0), "");
    CHECK(rep.ok, "reload");
    pull(e, sr / 2, m);
    vls::Status st = e.status();
    CHECK(st.slots.size() == 1, "still one slot (%zu)", st.slots.size());
    CHECK(st.slots.size() == 1 && st.slots[0].position_s > 1.4, "its place kept (%.2f s)", st.slots.empty() ? 0 : st.slots[0].position_s);
    // the old note was mid-flight; the new one starts at its next cycle (the edit is heard on the loop)
    pull(e, (int)(3.0 * sr), m);
    double hz = zc_hz(m, (size_t)(4.05 * sr), (size_t)(4.4 * sr), sr);
    CHECK(std::fabs(hz - 392.0) < 4, "the next cycle plays the edit, G4 (%.1f Hz)", hz);
}

void test_session_verbs_and_c_abi() {
    std::printf("the verb table and the C ABI\n");
    vls_engine* e = vls_engine_new("{\"sample_rate\":44100}");
    CHECK(e != nullptr, "engine");
    vls_result* r = vls_dispatch(e, "describe", nullptr);
    CHECK(vls_result_ok(r) && std::strstr(vls_result_json(r), "\"render\""), "describe lists render");
    vls_result_free(r);
    r = vls_dispatch(e, "nonsense", "{}");
    CHECK(!vls_result_ok(r) && std::strstr(vls_result_json(r), "unknown verb"), "an unknown verb is a sentence");
    vls_result_free(r);
    r = vls_dispatch(e, "load", "not json");
    CHECK(!vls_result_ok(r), "bad arguments refused");
    vls_result_free(r);
    std::string args = "{\"slot\":\"m\",\"snapshot\":" + snap(note(0, 0.5)) + "}";
    r = vls_dispatch(e, "load", args.c_str());
    CHECK(vls_result_ok(r), "load: %s", vls_result_json(r));
    vls_result_free(r);
    const auto wav = (std::filesystem::temp_directory_path() / "vls_test_render.wav").string();
    r = vls_dispatch(e, "render", ("{\"path\":\"" + std::string() + "\"}").c_str());
    CHECK(!vls_result_ok(r), "render without a path refused");
    vls_result_free(r);
    std::string rp;
    for (char c : wav) { if (c == '\\') rp += "\\\\"; else rp += c; }
    r = vls_dispatch(e, "render", ("{\"path\":\"" + rp + "\"}").c_str());
    CHECK(vls_result_ok(r) && std::filesystem::exists(wav), "render wrote a WAV: %s", vls_result_json(r));
    vls_result_free(r);
    std::error_code ec;
    CHECK(std::filesystem::file_size(wav, ec) > 44100, "a real file (%ju bytes)", (uintmax_t)std::filesystem::file_size(wav, ec));
    std::filesystem::remove(wav, ec);
    std::vector<float> buf(2 * 512);
    r = vls_dispatch(e, "play", nullptr);
    vls_result_free(r);
    vls_process(e, buf.data(), 512);
    float peak = 0;
    for (float x : buf) peak = std::max(peak, std::fabs(x));
    CHECK(peak > 0.05, "vls_process pulls sound for a host that owns its device (%.3f)", peak);
    vls_engine_free(e);
}

void test_null_device_runs_real_time() {
    std::printf("the null device: an engine with no sound card still runs\n");
    vls::Session s(48000);
    auto r = s.dispatch("open", "{\"backend\":\"null\"}");
    CHECK(r.ok, "open null: %s", r.json.c_str());
    s.dispatch("load", "{\"slot\":\"m\",\"snapshot\":" + snap(note(0, 1.0)) + "}");
    s.dispatch("play");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    vls::Status st = s.engine().status();
    CHECK(st.blocks > 10 && st.transport_s > 0.15 && st.transport_s < 0.6,
          "the transport moved in real time (%.3f s, %llu blocks)", st.transport_s, (unsigned long long)st.blocks);
    CHECK(st.peak_l > 0.05, "the meters saw sound (%.3f)", st.peak_l);
    s.dispatch("close");
}

void test_threads_hammering() {
    std::printf("host threads hammering a running engine\n");
    const int sr = 48000;
    vls::Engine e(sr);
    e.load("a", snap(note(0, 0.5) + "," + note(0.5, 0.5, 64), "", "[{\"name\":\"rv\",\"kind\":\"effect\",\"type\":\"reverb\",\"amount\":0.3}]", 1.0,
                    ",\"trigger\":{\"event\":\"hit\",\"pitch\":72,\"length_s\":0.05}"), "");
    e.declare_control("x", 0, 0, 1);
    e.play();
    std::atomic<bool> run{true};
    std::atomic<long> frames{0};
    std::thread audio([&] {
        std::vector<float> buf(2 * 256);
        while (run.load()) { e.process(buf.data(), 256); frames += 256; }
    });
    std::thread game([&] {
        const int hit = e.event_id("hit"), x = e.control_id("x");
        for (int i = 0; run.load(); ++i) {
            e.send_event(hit, 0.5f, (float)(i % 12));
            e.set_control(x, (float)(i % 100) / 100.0f);
            if (i % 50 == 0) e.status();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    for (int i = 0; i < 20; ++i) {   // the UI thread live-editing
        e.load("a", snap(note(0, 0.5, 60 + i % 5), "", "[]", 1.0), "");
        e.cue("a", i % 2 == 0, vls::Quantize::Eighth);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    run = false;
    audio.join();
    game.join();
    e.status();
    CHECK(frames.load() > 0, "the audio thread ran throughout (%ld frames)", frames.load());
}

void test_vst_is_silent_honestly() {
    std::printf("a VST voice is silent, and says so\n");
    vls::Engine e(48000);
    auto rep = e.load("m", snap(note(0, 0.5), "", "[]", 0, "", "", 120, "vst-instrument", "vst1"), "");
    CHECK(rep.ok, "loads");
    bool said = false;
    for (auto& w : rep.warnings) said |= w.find("milestone 5") != std::string::npos;
    CHECK(said, "the warning names why");
}

} // namespace

int main() {
    test_pitch_and_window();
    test_legacy_envelope_matches_reference();
    test_adsr_release_rings_past_note_off();
    test_noise_and_filter();
    test_seamless_loop();
    test_event_quantized_to_beat();
    test_event_while_stopped_plays_now();
    test_cue_on_the_bar();
    test_world_control_moves_a_gain();
    test_math_map_graph_live();
    test_live_replace_keeps_place();
    test_session_verbs_and_c_abi();
    test_null_device_runs_real_time();
    test_threads_hammering();
    test_vst_is_silent_honestly();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
