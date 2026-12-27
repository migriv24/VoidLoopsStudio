/*
 * leitmotif_test.cpp — the leitmotif system, through the session verb table:
 * declare a base motif, derive variants (transpose, retrograde, inversion,
 * augmentation, timbre, modal change), attach them to songs and a soundscape,
 * define a transition between two motifs, and verify that overlapping,
 * key-changed statements render sound and describe correctly.
 */
#include "vls/engine.hpp"
#include "vls/session.hpp"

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

bool ok(const vls::Session::Reply& r) { return r.ok; }
bool has(const vls::Session::Reply& r, const char* s) {
    return r.json.find(s) != std::string::npos;
}

const char* kHeroNotes = "{\"pitch\":60,\"start\":0,\"length\":1,\"velocity\":100},"
                         "{\"pitch\":64,\"start\":1,\"length\":1,\"velocity\":100},"
                         "{\"pitch\":67,\"start\":2,\"length\":1,\"velocity\":100},"
                         "{\"pitch\":72,\"start\":3,\"length\":1,\"velocity\":100}";

std::string declare(const char* name, const char* key, const char* notes) {
    return "{\"name\":\"" + std::string(name) + "\",\"key\":\"" + key +
           "\",\"bpm\":120,\"notes\":[" + notes + "]}";
}

void test_declare_and_vary() {
    std::printf("declare a base motif and derive its variants\n");
    vls::Session s;
    s.stop_ticker();

    CHECK(ok(s.dispatch("leitmotif.declare", declare("hero", "C major", kHeroNotes))), "declare base");
    CHECK(!ok(s.dispatch("leitmotif.declare", "{\"name\":\"hero\"}")), "a motif needs notes or a name conflict is caught");

    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"transpose\",\"semitones\":7,\"as\":\"hero-up\"}")),
          "transpose +7");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"hero-up\"}"), "\"pitch\":67"), "transposed first note is 67");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"hero-up\"}"), "\"base\":\"hero\""), "derived links to its base");

    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"retrograde\",\"as\":\"hero-back\"}")), "retrograde");
    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"invert\",\"as\":\"hero-inv\"}")), "inversion");
    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"augment\",\"factor\":2,\"as\":\"hero-slow\"}")),
          "augmentation");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"hero-slow\"}"), "\"length\":2"), "augmented notes are twice as long");
    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"timbre\",\"timbre\":\"sine\",\"as\":\"hero-sine\"}")),
          "timbre substitution");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"hero-sine\"}"), "\"timbre\":\"sine\""), "timbre is substituted");
    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"modal\",\"mode\":\"minor\",\"as\":\"hero-minor\"}")),
          "modal change");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"hero-minor\"}"), "\"key\":\"C minor\""), "modal change keeps the tonic, changes the mode");
    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero\",\"op\":\"fragment\",\"take\":2,\"as\":\"hero-frag\"}")),
          "fragmentation");
    CHECK(has(s.dispatch("leitmotif.status", "{}"), "\"hero-frag\""), "the derived motif is in status");

    /* the reversible ones: applying the inverse returns the original notes */
    CHECK(ok(s.dispatch("leitmotif.vary", "{\"name\":\"hero-up\",\"op\":\"transpose\",\"semitones\":-7,\"as\":\"hero-up-down\"}")),
          "transpose is reversible");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"hero-up-down\"}"), "\"pitch\":60"), "transposed back to 60");
}

void test_attach_overlap_and_render() {
    std::printf("schedule overlapping, key-changed statements and render them\n");
    vls::Session s;
    s.stop_ticker();
    CHECK(ok(s.dispatch("leitmotif.declare", declare("hero", "C major", kHeroNotes))), "declare hero");

    /* two overlapping statements: one in the motif's key, one transposed to G major */
    CHECK(ok(s.dispatch("leitmotif.attach", "{\"motif\":\"hero\",\"key\":\"G major\"}")), "schedule a key-changed statement");
    CHECK(ok(s.dispatch("leitmotif.attach", "{\"motif\":\"hero\"}")), "schedule an overlapping statement");
    CHECK(has(s.dispatch("leitmotif.status", "{}"), "\"started\":false"), "statements wait for the tick");

    s.tick(0.05);   // now >= at for both
    CHECK(has(s.dispatch("leitmotif.status", "{}"), "\"started\":true"), "the tick started the statements");

    vls::Engine& e = s.engine();
    std::vector<float> buf((size_t)4800 * e.channels());
    e.process(buf.data(), 4800);
    double rms = 0;
    for (float x : buf) rms += (double)x * x;
    rms = std::sqrt(rms / (double)buf.size());
    CHECK(rms > 0.001, "overlapping key-changed statements render sound (rms %.4f)", rms);
}

void test_transition_quality() {
    std::printf("measure and generate a transition between two motifs\n");
    vls::Session s;
    s.stop_ticker();
    CHECK(ok(s.dispatch("leitmotif.declare", declare("hero", "C major", kHeroNotes))), "declare hero");
    const char* villain = "{\"pitch\":64,\"start\":0,\"length\":1,\"velocity\":100},"
                          "{\"pitch\":67,\"start\":1,\"length\":1,\"velocity\":100},"
                          "{\"pitch\":71,\"start\":2,\"length\":1,\"velocity\":100},"
                          "{\"pitch\":76,\"start\":3,\"length\":1,\"velocity\":100}";
    CHECK(ok(s.dispatch("leitmotif.declare", declare("villain", "E minor", villain))), "declare villain");

    CHECK(ok(s.dispatch("leitmotif.transition", "{\"from\":\"hero\",\"to\":\"villain\"}")), "transition between hero and villain");
    const vls::Session::Reply t = s.dispatch("leitmotif.transition", "{\"from\":\"hero\",\"to\":\"villain\"}");
    CHECK(has(t, "\"quality\":"), "transition reports a quality");
    CHECK(has(t, "\"harmonic_distance\":"), "transition reports neo-Riemannian distance");
    CHECK(has(t, "\"generated\":\"transition:hero->villain\""), "a transition motif is generated");
    CHECK(has(s.dispatch("leitmotif.list", "{\"motif\":\"transition:hero->villain\"}"), "\"kind\":\"transition\""),
          "the transition motif is registered");
}

void test_soundscape_motifs_and_states() {
    std::printf("a soundscape holds several motifs, transitions and states\n");
    vls::Session s;
    s.stop_ticker();
    CHECK(ok(s.dispatch("leitmotif.declare", declare("hero", "C major", kHeroNotes))), "declare hero");
    CHECK(ok(s.dispatch("leitmotif.declare", declare("villain", "E minor",
        "{\"pitch\":64,\"start\":0,\"length\":1,\"velocity\":100},{\"pitch\":67,\"start\":1,\"length\":1,\"velocity\":100}"))),
        "declare villain");

    CHECK(ok(s.dispatch("soundscape.add_motif", "{\"motif\":\"hero\"}")), "add hero to the soundscape");
    CHECK(ok(s.dispatch("soundscape.add_motif", "{\"motif\":\"villain\"}")), "add villain to the soundscape");
    CHECK(ok(s.dispatch("soundscape.set_motif_state", "{\"motif\":\"hero\",\"state\":\"dominant\"}")), "set hero's state");
    CHECK(ok(s.dispatch("soundscape.set_motif_transition", "{\"from\":\"hero\",\"to\":\"villain\"}")), "set the transition");
    CHECK(ok(s.dispatch("leitmotif.attach", "{\"motif\":\"hero\",\"song\":\"verse\"}")), "attach hero to a song");

    const vls::Session::Reply st = s.dispatch("leitmotif.status", "{}");
    CHECK(has(st, "\"hero\""), "the soundscape's motifs are in status");
    CHECK(has(st, "\"dominant\""), "the motif state is in status");
    CHECK(has(st, "\"verse\""), "the song attachment is in status");
    CHECK(has(s.dispatch("describe", "{}"), "leitmotif.declare"), "describe lists the leitmotif verbs");
}

} // namespace

int main() {
    test_declare_and_vary();
    test_attach_overlap_and_render();
    test_transition_quality();
    test_soundscape_motifs_and_states();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
