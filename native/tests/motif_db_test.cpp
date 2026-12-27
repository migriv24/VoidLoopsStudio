/*
 * motif_db_test.cpp — the project database layer: motifs and soundscapes as
 * declared-glyph runes in a Void Core state document (the artifact Rancho
 * indexes), round-tripped through save/load and through the JSON the
 * `leitmotif.*` verbs speak.
 */
#include "glyphs.hpp"
#include "motif_db.hpp"

#include "voidmaiz/embed.hpp"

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

vls::DbMotif hero() {
    vls::DbMotif m;
    m.name = "hero";
    m.tonic = "C";
    m.mode = "major";
    m.bpm = 120;
    m.notes = {{60, 0, 1, 100}, {64, 1, 1, 100}, {67, 2, 1, 100}, {72, 3, 1, 100}};
    return m;
}

void test_motif_round_trip() {
    std::printf("motifs persist as declared-glyph runes and round-trip\n");
    maiz::Core core;
    vls::register_glyphs(core);
    core.dispatch("mantle new main");

    std::string err;
    CHECK(vls::save_motif(core, hero(), err), "save a base motif");
    CHECK(!vls::save_motif(core, vls::DbMotif{}, err), "an empty motif is refused");

    std::vector<vls::DbMotif> out;
    CHECK(vls::load_motifs(core, out, err), "load motifs");
    CHECK(out.size() == 1, "one motif loaded, got %zu", out.size());
    if (!out.empty()) {
        CHECK(out[0].name == "hero", "name round-trips");
        CHECK(out[0].key() == "C major", "key round-trips");
        CHECK(out[0].bpm == 120 && out[0].beats_per_bar == 4, "numbers round-trip");
        CHECK(out[0].notes.size() == 4 && out[0].notes[0].pitch == 60, "notes round-trip");
    }

    /* a variation stays linked to its base and keeps its provenance */
    vls::DbMotif up = hero();
    up.name = "hero-up";
    up.base = "hero";
    up.transforms = {"transpose:7"};
    for (vls::DbNote& n : up.notes) n.pitch += 7;
    CHECK(vls::save_motif(core, up, err), "save a variation");
    CHECK(vls::load_motifs(core, out, err) && out.size() == 2, "two motifs after the variation");
}

void test_soundscape_round_trip() {
    std::printf("soundscapes persist and round-trip\n");
    maiz::Core core;
    vls::register_glyphs(core);
    core.dispatch("mantle new main");

    vls::DbSoundscape sc;
    sc.name = "main";
    sc.motifs = {"hero", "hero-up"};
    sc.transitions = {{"hero", "hero-up"}};
    sc.states["hero"] = "dominant";
    sc.shared = true;
    std::string err;
    CHECK(vls::save_soundscape(core, sc, err), "save a soundscape");

    vls::DbSoundscape got;
    CHECK(vls::load_soundscape(core, got, err), "load the soundscape");
    CHECK(got.motifs.size() == 2 && got.motifs[0] == "hero", "motifs round-trip");
    CHECK(got.transitions.size() == 1 && got.transitions[0].first == "hero", "transitions round-trip");
    CHECK(got.states["hero"] == "dominant", "states round-trip");
    CHECK(got.shared, "the shared flag round-trips");
}

void test_json_agrees_with_the_verbs() {
    std::printf("the database JSON is the `leitmotif.*` shape\n");
    std::string err;
    vls::DbMotif m = hero();
    const std::string js = vls::motif_json(m);
    vls::DbMotif back;
    CHECK(vls::motif_from_json(js, back, err), "motif JSON round-trips");
    CHECK(back.key() == "C major" && back.notes.size() == 4, "the JSON matches the verb shape");
}

} // namespace

int main() {
    test_motif_round_trip();
    test_soundscape_round_trip();
    test_json_agrees_with_the_verbs();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
