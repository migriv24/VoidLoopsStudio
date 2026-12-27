/*
 * theory_test.cpp — music theory, music by mood, the world's rules, and the two
 * hearings (individual, communal). The theory is checked as a musician would:
 * the right notes in the key, chords that are the progression's, a sad mood that
 * is minor and slower than a happy one, a melody that comes home.
 */
#include "vls/engine.hpp"
#include "vls/music.hpp"
#include "vls/rules.hpp"
#include "vls/session.hpp"
#include "vls/theory.hpp"
#include "vls/world.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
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

using namespace vls;
using namespace vls::theory;

void test_notes_and_keys() {
    std::printf("notes, scales and keys\n");
    CHECK(parse_note("C4") == 60 && parse_note("A4") == 69 && parse_note("Bb3") == 58 && parse_note("F#2") == 42,
          "C4 60, A4 69, Bb3 58, F#2 42 (%d %d %d %d)", parse_note("C4"), parse_note("A4"), parse_note("Bb3"), parse_note("F#2"));
    CHECK(parse_note("B#3") == 60 && parse_note("Cb4") == 59, "the letter keeps its octave (B#3 %d, Cb4 %d)", parse_note("B#3"), parse_note("Cb4"));
    CHECK(parse_note("H4") == -1 && parse_note("C4x") == -1, "a word it cannot read is refused");
    CHECK(note_name(61) == "C#4" && note_name(21) == "A0", "names (%s %s)", note_name(61).c_str(), note_name(21).c_str());
    Key c, a;
    std::string err;
    CHECK(make_key("C", "major", c, err) && make_key("A", "minor", a, err), "keys");
    std::vector<int> cs, as;
    for (int d = 0; d < 7; ++d) { cs.push_back(c.pitch(d)); as.push_back(a.pitch(d, 3)); }
    CHECK((cs == std::vector<int>{60, 62, 64, 65, 67, 69, 71}), "C major");
    CHECK((as == std::vector<int>{57, 59, 60, 62, 64, 65, 67}), "A minor from A3");
    CHECK(c.pitch(7) == 72 && c.pitch(-1) == 59, "degrees wrap into octaves");
    CHECK(c.contains(64) && !c.contains(63), "E is in C, Eb is not");
    CHECK(c.degree_of(c.pitch(9)) == 9 && c.degree_of(c.pitch(-3)) == -3, "degree_of inverts pitch");
    CHECK(!make_key("C", "klingon", c, err), "an unknown mode is refused: %s", err.c_str());
}

void test_progressions() {
    std::printf("progressions: Roman numerals, diatonic\n");
    Key c;
    std::string err;
    make_key("C", "major", c, err);
    std::vector<Chord> p;
    CHECK(parse_progression("I V vi IV", p, err) && p.size() == 4, "%s", err.c_str());
    CHECK((p[0].tones(c) == std::vector<int>{60, 64, 67}), "I = C E G");
    CHECK((p[1].tones(c) == std::vector<int>{67, 71, 74}), "V = G B D");
    CHECK((p[2].tones(c) == std::vector<int>{69, 72, 76}), "vi = A C E");
    CHECK((p[3].tones(c) == std::vector<int>{65, 69, 72}), "IV = F A C");
    CHECK(parse_progression("ii7 V7 I", p, err) && p[0].size == 4 && (p[0].tones(c) == std::vector<int>{62, 65, 69, 72}),
          "ii7 = D F A C");
    CHECK(parse_progression("1 5 6 4", p, err) && p[2].degree == 5, "degrees too");
    CHECK(!parse_progression("I Q IV", p, err), "nonsense refused: %s", err.c_str());
}

void test_moods_mean_what_they_say() {
    std::printf("moods: sad is minor and slower; energy is tempo and density\n");
    Mood happy = mood(0.8, 0.6), sad = mood(-0.7, 0.25), calm = mood(0.4, 0.05), tense = mood(-0.5, 0.9);
    CHECK(happy.name == "happy" && sad.name == "sad", "the nearest names (%s, %s)", happy.name.c_str(), sad.name.c_str());
    CHECK(happy.mode == "major" && sad.mode == "minor", "happy major, sad minor (%s, %s)", happy.mode.c_str(), sad.mode.c_str());
    CHECK(sad.bpm < happy.bpm && calm.bpm < tense.bpm, "slower when sad, faster with energy (%.0f<%.0f, %.0f<%.0f)",
          sad.bpm, happy.bpm, calm.bpm, tense.bpm);
    CHECK(calm.density < tense.density, "denser with energy");
    Mood m;
    CHECK(named_mood("mysterious", m) && m.mode == "dorian", "named moods");
}

void test_melody_comes_home() {
    std::printf("melody: in the key, chord tones on the beats, home at the end, the same for the same seed\n");
    Piece p;
    std::string err;
    ComposeSpec s;
    s.mood = "sad";
    s.bars = 8;
    s.seed = 7;
    CHECK(compose(s, p, err), "%s", err.c_str());
    const Part* mel = nullptr;
    for (const Part& pt : p.parts) if (pt.name == "melody") mel = &pt;
    CHECK(mel && mel->notes.size() >= 8, "a melody (%zu notes)", mel ? mel->notes.size() : 0);
    if (!mel) return;
    bool in_key = true;
    for (const TNote& n : mel->notes) in_key &= p.key.contains(n.pitch);
    CHECK(in_key, "every note in %s minor", "A");
    const TNote& last = mel->notes.back();
    CHECK((last.pitch - p.key.tonic) % 12 == 0, "it ends on the tonic (%s)", note_name(last.pitch).c_str());
    CHECK(std::fabs(last.start + last.length - p.bars * 4) < 1e-6, "and holds to the end");
    int strong = 0, chordal = 0;
    Frame f;
    f.key = p.key;
    f.chords = p.chords;
    f.bars = p.bars;
    for (const TNote& n : mel->notes) {
        if (std::fmod(n.start, 1.0) > 1e-9 || &n == &last) continue;
        ++strong;
        for (int t : f.chord_at(n.start).tones(p.key, 0)) chordal += (n.pitch - t) % 12 == 0;
    }
    CHECK(strong > 0 && chordal == strong, "chord tones on every beat (%d of %d)", chordal, strong);
    int leaps = 0;
    for (size_t i = 1; i < mel->notes.size(); ++i) leaps += std::abs(mel->notes[i].pitch - mel->notes[i - 1].pitch) > 9;
    CHECK(leaps <= 1, "singable: almost no leaps past a sixth (%d)", leaps);
    Piece again, other;
    compose(s, again, err);
    s.seed = 8;
    compose(s, other, err);
    CHECK(again.parts[0].notes.size() == p.parts[0].notes.size() && again.parts[0].notes[3].pitch == p.parts[0].notes[3].pitch,
          "the same seed, the same melody");
    bool differs = other.parts[0].notes.size() != p.parts[0].notes.size();
    for (size_t i = 0; !differs && i < p.parts[0].notes.size(); ++i) differs = other.parts[0].notes[i].pitch != p.parts[0].notes[i].pitch;
    CHECK(differs, "another seed, another melody");
}

void test_arpeggio_and_motifs() {
    std::printf("arpeggios are their chords; motifs are their shapes\n");
    Frame f;
    std::string err;
    make_key("D", "major", f.key, err);
    parse_progression("I IV", f.chords, err);
    f.bars = 2;
    auto up = arpeggio(f, "up", 4, 4, 1, 0.9, 100);
    CHECK(up.size() == 32, "4 a beat over 2 bars (%zu)", up.size());
    CHECK(up[0].pitch == 62 && up[1].pitch == 66 && up[2].pitch == 69 && up[3].pitch == 62, "D F# A, up");
    CHECK(up[16].pitch == 67, "bar 2 is IV: G (%s)", note_name(up[16].pitch).c_str());
    auto down = arpeggio(f, "down", 4, 4, 1, 0.9, 100);
    CHECK(down[0].pitch == 69, "down starts at the top");
    std::vector<TNote> m;
    Key c;
    make_key("C", "major", c, err);
    CHECK(motif(c, "chime", m) && m.size() == 4 && m[0].pitch == 72 && m[3].pitch == 84, "chime: C E G C, up an octave");
    CHECK(motif(c, "sad-sting", m) && (m.back().pitch % 12) == 0 && m[0].pitch > m.back().pitch, "the sting falls home");
    CHECK(motif(c, "question", m) && (m.back().pitch - 60) % 12 == 7, "a question ends on the fifth, unresolved");
    CHECK(!motif(c, "kazoo", m), "an unknown motif is refused");
}

void test_a_composed_piece_plays() {
    std::printf("a piece from a mood is a patch the engine plays\n");
    Piece p;
    std::string err;
    ComposeSpec s;
    s.valence = 0.8;
    s.energy = 0.6;
    s.bars = 2;
    CHECK(compose(s, p, err), "%s", err.c_str());
    std::vector<float> st;
    CHECK(Engine::render_offline({{"happy", snapshot(p)}}, "", 44100, false, 0, st, err), "%s", err.c_str());
    float pk = 0;
    for (float x : st) pk = std::max(pk, std::fabs(x));
    CHECK(pk > 0.1 && pk <= 1.0, "it sounds, within full scale (%.3f)", pk);
    CHECK(st.size() / 2 >= (size_t)(2 * 4 * 60.0 / p.bpm * 44100), "two bars long at its tempo");
}

// ── music by mood, through the session ───────────────────────────────────────

std::vector<float> pull(Engine& e, int frames) {
    std::vector<float> b((size_t)frames * e.channels());
    e.process(b.data(), frames);
    return b;
}

void test_mood_music_changes_on_the_bar() {
    std::printf("music.mood: a happy piece, then a sad one on the next bar, at its own tempo\n");
    Session s(48000);
    s.stop_ticker();
    Engine& e = s.engine();
    auto r = s.dispatch("music.mood", "{\"mood\":\"happy\",\"bars\":4}");
    CHECK(r.ok, "%s", r.json.c_str());
    pull(e, 4800);
    Status st = e.status();
    CHECK(st.playing && std::fabs(st.bpm - 118) < 1, "the transport runs at the piece's tempo (%.0f)", st.bpm);
    r = s.dispatch("music.mood", "{\"mood\":\"sad\",\"bars\":4}");
    CHECK(r.ok && r.json.find("sad in A minor") != std::string::npos, "%s", r.json.c_str());
    // the next bar of happy (118 BPM): 4 beats = 2.03 s; pull past it
    for (int i = 0; i < 25; ++i) pull(e, 4800);
    st = e.status();
    int running = 0;
    for (auto& x : st.slots) if (x.name.rfind("music:mood:", 0) == 0 && x.running) ++running;
    CHECK(running == 1, "one piece at a time after the bar (%d running)", running);
    CHECK(std::fabs(st.bpm - 70) < 1, "the transport took the sad tempo (%.0f)", st.bpm);
    s.tick(20);   // long after: the old piece is cleaned up
    st = e.status();
    int pieces = 0;
    for (auto& x : st.slots) pieces += x.name.rfind("music:mood:", 0) == 0;
    CHECK(pieces == 1, "the old piece is gone (%d left)", pieces);
}

void test_motif_in_key_on_the_beat() {
    std::printf("music.motif: a chime in the music's key, on the beat; at once without music\n");
    Session s(48000);
    s.stop_ticker();
    Engine& e = s.engine();
    CHECK(s.dispatch("music.motif", "{\"motif\":\"chime\"}").ok, "a chime with no music");
    pull(e, 2400);
    Status st = e.status();
    float pk = 0;
    for (auto& x : st.slots) if (x.name.rfind("music:motif:", 0) == 0) pk = std::max(pk, x.peak_l);
    CHECK(pk > 0.05, "heard at once (%.3f)", pk);
    CHECK(!s.dispatch("music.motif", "{\"motif\":\"kazoo\"}").ok, "an unknown motif is refused");
    auto k = s.dispatch("music.key", "{\"key\":\"E\",\"mode\":\"major\"}");
    auto stt = s.dispatch("music.status", "{}");
    CHECK(k.ok && stt.json.find("\"E major\"") != std::string::npos, "the key is E major: %s", stt.json.c_str());
    // the motif must not loop: past its length it is silent
    for (int i = 0; i < 30; ++i) pull(e, 4800);
    e.status();
    pull(e, 4800);
    st = e.status();
    pk = 0;
    for (auto& x : st.slots) if (x.name.rfind("music:motif:", 0) == 0) pk = std::max(pk, x.peak_l);
    CHECK(pk < 1e-4, "it played once (%.5f)", pk);
}

// ── rules ────────────────────────────────────────────────────────────────────

void test_default_rules() {
    std::printf("default rules: mood music from world:mood; a chime from an event\n");
    Session s(48000);
    s.stop_ticker();
    auto list = s.dispatch("rules.list", "{}");
    CHECK(list.json.find("\"mood-music\"") != std::string::npos && list.json.find("\"source\":\"default\"") != std::string::npos,
          "the defaults are there");
    s.tick(0.02);   // the first look only records
    s.dispatch("declare", "{\"control\":\"world:mood\",\"default\":0,\"min\":-1,\"max\":1}");
    s.dispatch("set", "{\"control\":\"world:mood\",\"value\":-0.8}");
    s.tick(0.02);
    s.tick(2.0);    // past the cooldown: the burst settles, the rule fires once
    auto ms = s.dispatch("music.status", "{}");
    CHECK(ms.json.find("music:mood:") != std::string::npos && ms.json.find("\"sad\"") != std::string::npos,
          "world:mood -0.8 brought sad music: %s", ms.json.c_str());
    auto ev = s.dispatch("event", "{\"name\":\"chime\",\"velocity\":0.6}");
    CHECK(ev.ok, "an event nobody's patch listens for is still the world's: the chime rule heard it (%s)", ev.json.c_str());
    int motifs = 0;
    for (auto& x : s.engine().status().slots) motifs += x.name.rfind("music:motif:", 0) == 0;
    CHECK(motifs == 1, "a chime instance (%d)", motifs);
}

void test_client_overrides_a_default() {
    std::printf("a client's rule of the same name overrides a default; removing it brings the default back\n");
    Session s(48000);
    s.stop_ticker();
    auto r = s.dispatch("rules.define",
                        "{\"name\":\"chime\",\"on\":\"event\",\"event\":\"chime\",\"do\":[{\"verb\":\"music.motif\",\"args\":{\"motif\":\"fanfare\"}}]}");
    CHECK(r.ok, "%s", r.json.c_str());
    auto list = s.dispatch("rules.list", "{}");
    CHECK(list.json.find("client (overrides a default)") != std::string::npos && list.json.find("fanfare") != std::string::npos,
          "overridden");
    CHECK(s.dispatch("rules.remove", "{\"name\":\"chime\"}").ok, "removed");
    list = s.dispatch("rules.list", "{}");
    CHECK(list.json.find("client (overrides") == std::string::npos, "the default is back");
    CHECK(!s.dispatch("rules.remove", "{\"name\":\"chime\"}").ok, "a default is disabled, never removed");
    CHECK(s.dispatch("rules.enable", "{\"name\":\"chime\",\"value\":false}").ok, "disabled");
    auto ev = s.dispatch("event", "{\"name\":\"chime\"}");
    CHECK(!ev.ok, "disabled: nobody hears the chime now");
}

void test_an_edge_rule_with_undo_and_templates() {
    std::printf("an edge rule: do on rise, undo on fall; $value in its args\n");
    Session s(48000);
    s.stop_ticker();
    s.dispatch("declare", "{\"control\":\"crowd\",\"default\":0,\"min\":0,\"max\":1}");
    auto r = s.dispatch("rules.define",
                        "{\"name\":\"crowd-roar\",\"on\":\"edge\","
                        "\"when\":{\"op\":\"compare\",\"fn\":\"gt\",\"a\":{\"op\":\"world\",\"name\":\"crowd\"},\"b\":{\"op\":\"const\",\"value\":0.5}},"
                        "\"do\":[{\"verb\":\"group\",\"args\":{\"name\":\"music\",\"gain\":0.25}},"
                        "{\"verb\":\"declare\",\"args\":{\"control\":\"seen\",\"default\":\"$crowd\",\"min\":0,\"max\":1}}],"
                        "\"undo\":[{\"verb\":\"group\",\"args\":{\"name\":\"music\",\"gain\":1}}]}");
    CHECK(r.ok, "%s", r.json.c_str());
    s.tick(0.02);
    auto gain = [&]() { for (auto& g : s.engine().groups()) if (g.name == "music") return g.gain; return -1.0f; };
    s.dispatch("set", "{\"control\":\"crowd\",\"value\":0.9}");
    s.tick(0.02);
    CHECK(std::fabs(gain() - 0.25f) < 1e-6, "on the rise: music down (%.2f)", gain());
    float seen = -1;
    for (auto& c : s.engine().controls()) if (c.name == "seen") seen = c.value;
    CHECK(std::fabs(seen - 0.9f) < 1e-4, "$crowd in an action's args became its value (%.3f)", seen);
    s.dispatch("set", "{\"control\":\"crowd\",\"value\":0.1}");
    s.tick(0.02);
    CHECK(std::fabs(gain() - 1.0f) < 1e-6, "on the fall: undone (%.2f)", gain());
    CHECK(!s.dispatch("rules.define", "{\"name\":\"bad\",\"on\":\"sometimes\",\"do\":[{\"verb\":\"play\"}]}").ok, "a bad trigger is refused");
    CHECK(!s.dispatch("rules.define", "{\"name\":\"bad\",\"on\":\"rise\",\"when\":{\"op\":\"vibes\"},\"do\":[{\"verb\":\"play\"}]}").ok,
          "an unknown condition op is refused");
}

void test_a_rule_that_triggers_itself_stops() {
    std::printf("a rule whose action sends its own event stops, with a sentence\n");
    Session s(48000);
    s.stop_ticker();
    s.dispatch("rules.define", "{\"name\":\"echo\",\"on\":\"event\",\"event\":\"ping\",\"do\":[{\"verb\":\"event\",\"args\":{\"name\":\"ping\"}}]}");
    s.dispatch("event", "{\"name\":\"ping\"}");
    auto list = s.dispatch("rules.list", "{}");
    CHECK(list.json.find("nested deeper than 4") != std::string::npos, "it says why");
}

// ── hearing ──────────────────────────────────────────────────────────────────

std::string hum() {
    return "{\"meta\":{\"bpm\":120,\"duration_s\":30},\"voices\":[{\"generator\":\"o\",\"kind\":\"osc\",\"content\":{\"wave\":\"saw\"},"
           "\"notes\":[{\"pitch\":45,\"velocity\":127,\"start_s\":0,\"length_s\":30}],\"route\":[\"o\"]}],"
           "\"graph\":{\"nodes\":[{\"id\":\"o\",\"kind\":\"osc\",\"params\":{}},{\"id\":\"out\",\"kind\":\"output\",\"params\":{}}],"
           "\"edges\":[{\"from\":\"o\",\"to\":\"out\"}]}}";
}

int lag_of(const std::vector<float>& x, int max_lag) {   // the lag of R behind L, by cross-correlation
    int best = 0;
    double bv = -1e30;
    const size_t n = x.size() / 2;
    for (int lag = -max_lag; lag <= max_lag; ++lag) {
        double acc = 0;
        for (size_t i = (size_t)max_lag; i + max_lag < n; ++i) acc += (double)x[2 * i] * x[2 * (i + lag) + 1];
        if (acc > bv) { bv = acc; best = lag; }
    }
    return best;
}

void test_individual_hearing_has_ear_cues() {
    std::printf("individual hearing: the far ear hears later and darker\n");
    Engine e(48000);
    World w(e, false);
    e.define("hum", hum());
    w.set_listener("you", {});   // individual, binaural, by default
    EmitterSpec s;
    s.patch = "hum";
    s.pos = {-6, 0, 0.5};        // almost straight left
    w.add_emitter("bee", s);
    w.update(0.02);
    pull(e, 4096);
    auto x = pull(e, 9600);
    const int lag = lag_of(x, 60);
    // Woodworth at ~85 degrees: about 0.64 ms = 31 samples at 48 kHz
    CHECK(lag >= 27 && lag <= 35, "the right (far) ear is ~0.64 ms late (%d samples)", lag);
    double hl = 0, hr = 0;
    for (size_t i = 2; i < x.size() / 2; ++i) {
        hl += std::pow(x[2 * i] - x[2 * (i - 1)], 2);
        hr += std::pow(x[2 * i + 1] - x[2 * (i - 1) + 1], 2);
    }
    CHECK(hr < hl * 0.05, "and darker, behind the head (%.3g vs %.3g)", hr, hl);
}

void test_communal_hearing_never_pans_hard() {
    std::printf("communal hearing: a crowd's pair is never panned hard, and fakes no ears\n");
    Session s(48000);
    s.stop_ticker();
    s.dispatch("define", "{\"patch\":\"hum\",\"snapshot\":" + hum() + "}");
    auto r = s.dispatch("world.listener", "{\"id\":\"stage\",\"hearing\":\"communal\",\"layout\":\"stereo\"}");
    CHECK(r.ok, "%s", r.json.c_str());
    s.dispatch("world.emitter", "{\"id\":\"band\",\"patch\":\"hum\",\"pos\":[-6,0,0]}");
    s.tick(0.02);
    pull(s.engine(), 4096);
    auto x = pull(s.engine(), 9600);
    double l = 0, rr = 0;
    for (size_t i = 0; i < x.size() / 2; ++i) { l += x[2 * i] * x[2 * i]; rr += x[2 * i + 1] * x[2 * i + 1]; }
    CHECK(rr > 0.05 * l && rr < l, "hard left in the world, but the right side still carries it (R/L power %.3f)", rr / l);
    CHECK(std::abs(lag_of(x, 60)) <= 1, "no interaural delay for a crowd (%d)", lag_of(x, 60));
    auto st = s.dispatch("world.status", "{}");
    CHECK(st.json.find("\"communal\"") != std::string::npos, "status says communal");
}

} // namespace

int main() {
    test_notes_and_keys();
    test_progressions();
    test_moods_mean_what_they_say();
    test_melody_comes_home();
    test_arpeggio_and_motifs();
    test_a_composed_piece_plays();
    test_mood_music_changes_on_the_bar();
    test_motif_in_key_on_the_beat();
    test_default_rules();
    test_client_overrides_a_default();
    test_an_edge_rule_with_undo_and_templates();
    test_a_rule_that_triggers_itself_stops();
    test_individual_hearing_has_ear_cues();
    test_communal_hearing_never_pans_hard();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
