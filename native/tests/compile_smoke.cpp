/*
 * compile_smoke — the native compile, end to end: the starter patch built
 * through the dispatcher compiles to the snapshot render.py would make, and the
 * audio library plays it (C4-E4-G4-C5, heard by zero crossings — the Python
 * era's first-sound test, natively). Then the new vocabulary: a world-in wired
 * into a param becomes a live binding, an event-in becomes a trigger, a Loop is
 * refused with a sentence.
 */
#include "compile.hpp"
#include "glyphs.hpp"

#include "vls/engine.hpp"
#include "voidmaiz/embed.hpp"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

static bool has(const std::string& s, const std::string& needle) { return s.find(needle) != std::string::npos; }

static double zc_hz(const std::vector<float>& st, double a_s, double b_s, int sr) {
    size_t a = (size_t)(a_s * sr), b = (size_t)(b_s * sr);
    int z = 0;
    for (size_t i = a + 1; i < b; ++i)
        if ((st[2 * (i - 1)] < 0) != (st[2 * i] < 0)) ++z;
    return z / 2.0 / (b_s - a_s);
}

int main() {
    maiz::Core core;
    vls::register_glyphs(core);
    CHECK(vls::build_starter_patch(core));

    // ── the starter compiles ─────────────────────────────────────────────────
    vls::CompileResult r = vls::compile_snapshot(core.export_state());
    CHECK(r.ok);
    if (!r.ok) std::printf("  compile: %s\n", r.error.c_str());
    CHECK(r.patch == "main");
    CHECK(has(r.snapshot, "\"generator\":\"osc1\""));
    CHECK(has(r.snapshot, "\"route\":[\"osc1\",\"out1\"]"));
    CHECK(has(r.snapshot, "\"start_s\":1.5"));   // n4 at tick 288 = beat 3 at 120 BPM

    // ── and sounds like the reference's first sound ──────────────────────────
    std::vector<float> st;
    std::string err;
    const int sr = 44100;
    CHECK(vls::Engine::render_offline({{"main", r.snapshot}}, "", sr, false, 0, st, err));
    CHECK(st.size() == (size_t)(2 * 2.0 * sr));   // four quarter notes at 120 BPM
    const double want[4] = {261.63, 329.63, 392.0, 523.25};
    for (int k = 0; k < 4 && st.size() >= (size_t)(2 * 2.0 * sr); ++k) {
        double hz = zc_hz(st, 0.5 * k + 0.05, 0.5 * k + 0.45, sr);
        CHECK(std::fabs(hz - want[k]) < want[k] * 0.02);
        if (std::fabs(hz - want[k]) >= want[k] * 0.02) std::printf("  note %d: %.1f Hz, want %.1f\n", k, hz, want[k]);
    }

    // ── a world-in on the output's gain: folded to its default, and live ─────
    core.dispatch("rune new world-in w1");
    core.dispatch("set w1 name world:height");
    core.dispatch("setjson w1 default 0.5");
    core.dispatch("link w1 out1 --relation " + vls::relation("world-in", "out", "output", "p:gain"));
    r = vls::compile_snapshot(core.export_state());
    CHECK(r.ok);
    if (!r.ok) std::printf("  compile: %s\n", r.error.c_str());
    CHECK(has(r.snapshot, "\"bindings\":[{\"node\":\"out1\",\"field\":\"gain\""));
    CHECK(has(r.snapshot, "\"op\":\"world\",\"name\":\"world:height\""));
    CHECK(has(r.snapshot, "\"controls\":[{\"name\":\"world:height\",\"default\":0.5"));
    CHECK(has(r.snapshot, "\"gain\":0.5"));   // the offline fold

    vls::Engine e(sr);
    vls::LoadReport rep = e.load("main", r.snapshot);
    CHECK(rep.ok && rep.bindings == 1);
    CHECK(e.control_id("world:height") >= 0);

    // ── an event-in becomes a trigger ────────────────────────────────────────
    core.dispatch("rune new event-in ev1");
    core.dispatch("set ev1 event land");
    core.dispatch("setjson ev1 pitch 72");
    core.dispatch("rune new osc osc2");
    core.dispatch("link ev1 osc2 --relation " + vls::relation("event-in", "notes", "osc", "notes"));
    core.dispatch("link osc2 out1 --relation " + vls::relation("osc", "out", "output", "in"));
    r = vls::compile_snapshot(core.export_state());
    CHECK(r.ok);
    if (!r.ok) std::printf("  compile: %s\n", r.error.c_str());
    CHECK(has(r.snapshot, "\"trigger\":{\"event\":\"land\",\"pitch\":72"));

    // ── a Loop is refused with a sentence, never guessed ─────────────────────
    core.dispatch("rune new loop lp1");
    r = vls::compile_snapshot(core.export_state());
    CHECK(!r.ok && has(r.error, "Loop"));

    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("compile smoke: all checks passed\n");
    return 0;
}
