/* theory.cpp — see vls/theory.hpp. */
#include "vls/theory.hpp"

#include "cJSON.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace vls::theory {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed) : s((seed ? seed : 1) * 2654435761u | 1u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    double unit() { return (next() & 0xFFFFFF) / (double)0x1000000; }   // [0, 1)
    int range(int n) { return n > 0 ? (int)(next() % (uint32_t)n) : 0; }
};

int floordiv(int a, int b) { return (a >= 0) ? a / b : -((-a + b - 1) / b); }

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool minorish(const std::string& mode) {
    static const char* m[] = {"minor", "aeolian", "harmonic-minor", "melodic-minor", "dorian", "phrygian",
                              "locrian", "minor-pentatonic", "blues"};
    for (const char* x : m) if (mode == x) return true;
    return false;
}

} // namespace

int parse_pitch_class(const std::string& s) {
    if (s.empty()) return -1;
    static const int base[] = {9, 11, 0, 2, 4, 5, 7};   // A B C D E F G
    const char c = (char)std::toupper((unsigned char)s[0]);
    if (c < 'A' || c > 'G') return -1;
    int pc = base[c - 'A'];
    for (size_t i = 1; i < s.size(); ++i) {
        if (s[i] == '#') ++pc;
        else if (s[i] == 'b') --pc;
        else return -1;
    }
    return ((pc % 12) + 12) % 12;
}

int parse_note(const std::string& s, int default_octave) {
    if (s.empty()) return -1;
    size_t i = 1;
    while (i < s.size() && (s[i] == '#' || s[i] == 'b')) ++i;
    const int pc = parse_pitch_class(s.substr(0, i));
    if (pc < 0) return -1;
    int octave = default_octave;
    if (i < s.size()) {
        char* end = nullptr;
        const long o = std::strtol(s.c_str() + i, &end, 10);
        if (!end || *end) return -1;
        octave = (int)o;
    }
    // the letter's octave, not the pitch class's: B#3 is C4, Cb4 is B3
    static const int base[] = {9, 11, 0, 2, 4, 5, 7};
    const int letter = base[std::toupper((unsigned char)s[0]) - 'A'];
    int acc = 0;
    for (size_t k = 1; k < i; ++k) acc += s[k] == '#' ? 1 : -1;
    (void)pc;
    return (octave + 1) * 12 + letter + acc;
}

std::string note_name(int midi) {
    static const char* n[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int pc = ((midi % 12) + 12) % 12;
    return std::string(n[pc]) + std::to_string(floordiv(midi, 12) - 1);
}

const std::vector<std::pair<std::string, std::vector<int>>>& scales() {
    static const std::vector<std::pair<std::string, std::vector<int>>> s = {
        {"major", {0, 2, 4, 5, 7, 9, 11}},          {"ionian", {0, 2, 4, 5, 7, 9, 11}},
        {"dorian", {0, 2, 3, 5, 7, 9, 10}},         {"phrygian", {0, 1, 3, 5, 7, 8, 10}},
        {"lydian", {0, 2, 4, 6, 7, 9, 11}},         {"mixolydian", {0, 2, 4, 5, 7, 9, 10}},
        {"minor", {0, 2, 3, 5, 7, 8, 10}},          {"aeolian", {0, 2, 3, 5, 7, 8, 10}},
        {"locrian", {0, 1, 3, 5, 6, 8, 10}},        {"harmonic-minor", {0, 2, 3, 5, 7, 8, 11}},
        {"melodic-minor", {0, 2, 3, 5, 7, 9, 11}},  {"major-pentatonic", {0, 2, 4, 7, 9}},
        {"minor-pentatonic", {0, 3, 5, 7, 10}},     {"blues", {0, 3, 5, 6, 7, 10}},
        {"whole-tone", {0, 2, 4, 6, 8, 10}},        {"chromatic", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
    };
    return s;
}

bool find_scale(const std::string& name, std::vector<int>& steps) {
    const std::string n = lower(name);
    for (const auto& [k, v] : scales())
        if (k == n) { steps = v; return true; }
    return false;
}

int Key::pitch(int d, int octave) const {
    const int n = (int)steps.size();
    const int oct = floordiv(d, n);
    const int idx = d - oct * n;
    return (octave + 1) * 12 + tonic + steps[idx] + 12 * oct;
}

bool Key::contains(int midi) const {
    const int r = ((midi - tonic) % 12 + 12) % 12;
    return std::find(steps.begin(), steps.end(), r) != steps.end();
}

int Key::degree_of(int midi) const {
    const int n = (int)steps.size();
    const int r = midi - (5 * 12 + tonic);
    const int oct = floordiv(r, 12);
    const int within = r - 12 * oct;
    int idx = 0;
    for (int i = 0; i < n; ++i) if (steps[i] <= within) idx = i;
    return oct * n + idx;
}

bool make_key(const std::string& tonic, const std::string& mode, Key& out, std::string& err) {
    const int pc = parse_pitch_class(tonic.empty() ? "C" : tonic);
    if (pc < 0) { err = "'" + tonic + "' is not a key (C, F#, Bb ...)"; return false; }
    Key k;
    k.tonic = pc;
    k.mode = lower(mode.empty() ? "major" : mode);
    if (!find_scale(k.mode, k.steps)) { err = "no scale or mode named '" + mode + "'"; return false; }
    out = k;
    return true;
}

std::vector<int> Chord::tones(const Key& k, int octave) const {
    std::vector<int> t;
    for (int i = 0; i < size; ++i) t.push_back(k.pitch(degree + 2 * i, octave));
    return t;
}

bool parse_progression(const std::string& text, std::vector<Chord>& out, std::string& err) {
    out.clear();
    std::string s = text;
    for (char& c : s) if (c == ',' || c == '-' || c == '|') c = ' ';
    std::istringstream in(s);
    std::string tok;
    static const char* romans[] = {"vii", "iii", "vi", "iv", "ii", "v", "i"};   // longest first
    static const int degs[] = {6, 2, 5, 3, 1, 4, 0};
    while (in >> tok) {
        Chord c;
        c.label = tok;
        std::string t = lower(tok);
        while (!t.empty() && (t[0] == 'b' || t[0] == '#')) t.erase(0, 1);   // borrowed: read diatonically
        int deg = -1;
        size_t used = 0;
        if (!t.empty() && std::isdigit((unsigned char)t[0])) {
            deg = t[0] - '1';
            used = 1;
            if (deg < 0 || deg > 6) deg = -1;
        } else {
            for (int r = 0; r < 7; ++r) {
                const size_t L = std::char_traits<char>::length(romans[r]);
                if (t.compare(0, L, romans[r]) == 0) { deg = degs[r]; used = L; break; }
            }
        }
        if (deg < 0) { err = "'" + tok + "' is not a chord (I..VII, i..vii, or 1..7)"; return false; }
        const std::string rest = t.substr(used);
        if (rest.find('7') != std::string::npos) c.size = 4;
        for (char ch : rest)
            if (!(ch == '7' || ch == 'o' || ch == '+' || ch == 'm' || ch == 'a' || ch == 'j' || ch == 'd' ||
                  ch == 'i' || ch == '\xc2' || ch == '\xb0')) {
                err = "'" + tok + "': unread suffix '" + rest + "'";
                return false;
            }
        c.degree = deg;
        out.push_back(c);
    }
    if (out.empty()) { err = "an empty progression"; return false; }
    return true;
}

const std::vector<Mood>& moods() {
    static const std::vector<Mood> m = {
        // name, valence, energy, mode, progression, bpm, arp, contour, density, gate, octave, velocity
        {"happy", 0.8, 0.6, "major", "I V vi IV", 118, "up", "arch", 0.6, 0.8, 5, 100},
        {"sad", -0.7, 0.25, "minor", "i VI III VII", 70, "down", "fall", 0.35, 1.0, 4, 80},
        {"calm", 0.4, 0.1, "major", "I IV I V", 64, "updown", "wave", 0.25, 1.0, 4, 70},
        {"tense", -0.5, 0.85, "harmonic-minor", "i iv V i", 138, "broken", "rise", 0.8, 0.6, 4, 110},
        {"heroic", 0.6, 0.9, "major", "I IV V I", 130, "up", "rise", 0.7, 0.75, 5, 115},
        {"mysterious", -0.2, 0.35, "dorian", "i IV i VII", 82, "downup", "wave", 0.4, 0.95, 4, 82},
        {"playful", 0.7, 0.75, "mixolydian", "I VII IV I", 124, "alberti", "wave", 0.7, 0.55, 5, 100},
        {"dreamy", 0.3, 0.2, "lydian", "I II I II", 76, "updown", "arch", 0.3, 1.0, 5, 75},
    };
    return m;
}

bool named_mood(const std::string& name, Mood& out) {
    const std::string n = lower(name);
    for (const Mood& m : moods())
        if (m.name == n) { out = m; return true; }
    return false;
}

Mood mood(double valence, double energy) {
    valence = std::clamp(valence, -1.0, 1.0);
    energy = std::clamp(energy, 0.0, 1.0);
    const Mood* best = &moods()[0];
    double bd = 1e9;
    for (const Mood& m : moods()) {
        const double d = std::hypot(m.valence - valence, (m.energy - energy) * 1.5);
        if (d < bd) { bd = d; best = &m; }
    }
    Mood out = *best;
    out.valence = valence;
    out.energy = energy;
    // the continuous half: energy drives time and touch, valence nudges them
    out.bpm = std::round(60 + 85 * energy + 8 * valence);
    out.density = std::clamp(0.2 + 0.65 * energy, 0.0, 1.0);
    out.gate = std::clamp(1.0 - 0.45 * energy, 0.4, 1.0);
    out.velocity = (int)std::round(72 + 45 * energy);
    return out;
}

const Chord& Frame::chord_at(double beat) const {
    static const Chord none;
    if (chords.empty()) return none;
    const long i = (long)std::floor(beat / std::max(beats_per_chord, 1e-9));
    return chords[(size_t)(((i % (long)chords.size()) + (long)chords.size()) % (long)chords.size())];
}

std::vector<TNote> arpeggio(const Frame& f, const std::string& pattern, double rate, int octave, int octaves,
                            double gate, int velocity, uint32_t seed) {
    std::vector<TNote> out;
    Rng rng(seed);
    rate = std::max(rate, 0.25);
    const double step = 1.0 / rate;
    octaves = std::max(octaves, 1);
    const Chord* prev = nullptr;
    int k = 0;
    for (double t = 0; t < f.length() - 1e-9; t += step) {
        const Chord& c = f.chord_at(t);
        if (&c != prev || std::fmod(t, f.beats_per_chord) < 1e-9) { k = 0; prev = &c; }
        std::vector<int> tones;
        for (int o = 0; o < octaves; ++o)
            for (int p : c.tones(f.key, octave)) tones.push_back(p + 12 * o);
        const int n = (int)tones.size();
        int idx;
        if (pattern == "down") idx = n - 1 - k % n;
        else if (pattern == "updown" || pattern == "downup") {
            const int period = std::max(2 * n - 2, 1);
            const int j = k % period;
            idx = j < n ? j : period - j;
            if (pattern == "downup") idx = n - 1 - idx;
        } else if (pattern == "broken") idx = ((k / 2) + (k % 2) * 2) % n;
        else if (pattern == "alberti") { static const int a[] = {0, 2, 1, 2}; idx = a[k % 4] % n; }
        else if (pattern == "random") idx = rng.range(n);
        else idx = k % n;   // up
        out.push_back({tones[(size_t)idx], t, step * gate, std::clamp(velocity + (k == 0 ? 10 : 0), 1, 127)});
        ++k;
    }
    return out;
}

std::vector<TNote> melody(const Frame& f, const std::string& contour, double density, int octave, double gate,
                          int velocity, uint32_t seed) {
    Rng rng(seed);
    const int bpb = f.beats_per_bar;
    const double total = f.length();
    density = std::clamp(density, 0.0, 1.0);
    // onsets on an eighth-note grid: the downbeat always, beats often, off-beats with density
    std::vector<double> onsets;
    for (int b = 0; b < f.bars; ++b) {
        for (int q = 0; q < 2 * bpb; ++q) {
            const double t = b * bpb + q * 0.5;
            const bool last_bar = b == f.bars - 1;
            if (last_bar && q > 0) break;   // the last bar is the arrival
            if (q == 0) { onsets.push_back(t); continue; }
            const double p = (q % 2 == 0) ? 0.35 + 0.6 * density : 0.6 * density;
            if (rng.unit() < p) onsets.push_back(t);
        }
    }
    auto shape = [&](double u) {
        if (contour == "rise") return u;
        if (contour == "fall") return 1 - u;
        if (contour == "wave") return 0.5 + 0.5 * std::sin(4 * kPi * u);
        return std::sin(kPi * u);   // arch
    };
    const int n = (int)f.key.steps.size();
    std::vector<TNote> out;
    int prev = 0;
    for (size_t i = 0; i < onsets.size(); ++i) {
        const double t = onsets[i];
        const bool last = i + 1 == onsets.size();
        const double next = last ? total : onsets[i + 1];
        int d;
        if (last) {   // home: the tonic nearest where the line is
            d = std::abs(prev - n) < std::abs(prev) ? n : 0;
        } else {
            const double target = shape(t / total) * n;   // within an octave above the tonic
            const bool strong = std::fmod(t, 1.0) < 1e-9;
            if (strong) {   // a chord tone, near the contour and near the last note
                const Chord& c = f.chord_at(t);
                double best = 1e9;
                d = prev;
                for (int o = -1; o <= 2; ++o)
                    for (int s = 0; s < c.size; ++s) {
                        const int cand = c.degree + 2 * s + n * o;
                        const double cost = std::fabs(cand - target) + 0.5 * std::abs(cand - prev);
                        if (cost < best && cand >= -2 && cand <= n + 3) { best = cost; d = cand; }
                    }
            } else {   // a step toward the contour (a neighbour now and then)
                const int dir = target > prev + 0.5 ? 1 : target < prev - 0.5 ? -1 : (rng.unit() < 0.5 ? 1 : -1);
                d = prev + dir * (rng.unit() < 0.75 ? 1 : 2);
            }
        }
        d = std::clamp(d, -2, n + 3);
        const bool downbeat = std::fmod(t, (double)bpb) < 1e-9;
        const int vel = std::clamp(velocity + (downbeat ? 10 : std::fmod(t, 1.0) < 1e-9 ? 4 : -6) + rng.range(5) - 2, 1, 127);
        out.push_back({f.key.pitch(d, octave), t, (next - t) * (last ? 1.0 : gate), vel});
        prev = d;
    }
    return out;
}

std::vector<TNote> bassline(const Frame& f, double energy, int octave, int velocity) {
    std::vector<TNote> out;
    const double seg = f.beats_per_chord;
    for (double t = 0; t < f.length() - 1e-9; t += seg) {
        const Chord& c = f.chord_at(t);
        const int root = f.key.pitch(c.degree, octave), fifth = f.key.pitch(c.degree + 4, octave);
        const double len = std::min(seg, f.length() - t);
        if (energy < 0.4) {
            out.push_back({root, t, len * 0.95, velocity});
        } else if (energy < 0.75) {
            for (double u = 0; u < len - 1e-9; u += 2) out.push_back({root, t + u, std::min(2.0, len - u) * 0.9, velocity});
        } else {
            int k = 0;
            for (double u = 0; u < len - 1e-9; u += 0.5, ++k)
                out.push_back({k % 2 ? fifth : root, t + u, 0.45, velocity - (k % 2 ? 12 : 0)});
        }
    }
    return out;
}

std::vector<TNote> pad(const Frame& f, int octave, int velocity) {
    std::vector<TNote> out;
    for (double t = 0; t < f.length() - 1e-9; t += f.beats_per_chord) {
        const double len = std::min(f.beats_per_chord, f.length() - t);
        for (int p : f.chord_at(t).tones(f.key, octave)) out.push_back({p, t, len * 0.98, velocity});
    }
    return out;
}

const std::vector<std::string>& motif_names() {
    static const std::vector<std::string> n = {"chime", "fanfare", "sad-sting", "question", "answer", "rise", "fall"};
    return n;
}

bool motif(const Key& k, const std::string& name, std::vector<TNote>& out, int octave, int velocity) {
    out.clear();
    auto deg = [&](std::vector<int> ds, std::vector<double> lens) {
        double t = 0;
        for (size_t i = 0; i < ds.size(); ++i) {
            out.push_back({k.pitch(ds[i], octave), t, lens[i] * 0.95, velocity - (int)i * 3});
            t += lens[i];
        }
    };
    const int n = (int)k.steps.size();
    if (name == "chime") deg({0, 2, 4, n}, {0.25, 0.25, 0.25, 1.5});
    else if (name == "fanfare") deg({0, 0, 4, n}, {0.5, 0.25, 0.25, 1.5});
    else if (name == "question") deg({0, 1, 2, 4}, {0.5, 0.5, 0.5, 1.0});
    else if (name == "answer") deg({4, 3, 1, 0}, {0.5, 0.5, 0.5, 1.0});
    else if (name == "rise") { std::vector<int> d; std::vector<double> l; for (int i = 0; i <= n; ++i) { d.push_back(i); l.push_back(i == n ? 1.0 : 0.25); } deg(d, l); }
    else if (name == "fall") { std::vector<int> d; std::vector<double> l; for (int i = n; i >= 0; --i) { d.push_back(i); l.push_back(i == 0 ? 1.0 : 0.25); } deg(d, l); }
    else if (name == "sad-sting") {   // sad in any key: a minor descent onto the tonic
        const int base = (octave + 1) * 12 + k.tonic;
        const int st[] = {7, 3, 2, 0};
        const double ln[] = {0.75, 0.5, 0.25, 2.0};
        double t = 0;
        for (int i = 0; i < 4; ++i) { out.push_back({base + st[i], t, ln[i] * 0.95, velocity - i * 6}); t += ln[i]; }
    } else return false;
    return true;
}

bool compose(const ComposeSpec& spec, Piece& out, std::string& err) {
    Mood m;
    if (!spec.mood.empty()) {
        if (!named_mood(spec.mood, m)) { err = "no mood named '" + spec.mood + "'"; return false; }
    } else {
        m = mood(spec.valence, spec.energy);
    }
    const std::string mode = spec.mode.empty() ? m.mode : spec.mode;
    const std::string tonic = spec.key.empty() ? (minorish(mode) ? "A" : "C") : spec.key;
    Piece p;
    if (!make_key(tonic, mode, p.key, err)) return false;
    if (!parse_progression(spec.progression.empty() ? m.progression : spec.progression, p.chords, err)) return false;
    p.mood = m;
    p.bars = std::max(1, spec.bars);
    p.bpm = m.bpm;
    Frame f;
    f.key = p.key;
    f.chords = p.chords;
    f.bars = p.bars;
    f.beats_per_bar = p.beats_per_bar;
    f.beats_per_chord = p.beats_per_bar;
    const bool bright = m.valence > 0;
    for (const std::string& part : spec.parts) {
        Part pt;
        pt.name = part;
        if (part == "melody") {
            pt.notes = melody(f, m.contour, m.density, m.octave, m.gate, m.velocity, spec.seed);
            pt.wave = bright ? "triangle" : "sine";
            pt.gain = 0.7;
            pt.release = 0.2 + 0.3 * (1 - m.energy);
        } else if (part == "arpeggio") {
            const double rate = m.energy > 0.66 ? 4 : m.energy > 0.33 ? 3 : 2;
            pt.notes = arpeggio(f, m.arp, rate, m.octave - 1, 2, m.gate, m.velocity - 14, spec.seed + 7);
            pt.wave = bright ? "square" : "triangle";
            pt.gain = 0.35;
            pt.decay = 0.08;
            pt.sustain = 0.5;
            pt.release = 0.15;
            pt.pan = 0.35;
        } else if (part == "bass") {
            pt.notes = bassline(f, m.energy, 2, m.velocity);
            pt.wave = "triangle";
            pt.gain = 0.6;
            pt.sustain = 0.9;
            pt.release = 0.1;
        } else if (part == "pad") {
            pt.notes = pad(f, 3, 70);
            pt.wave = "saw";
            pt.gain = 0.18;
            pt.attack = 0.4;
            pt.decay = 0.2;
            pt.release = 0.8;
            pt.pan = -0.25;
        } else {
            err = "no part named '" + part + "' (melody, arpeggio, bass, pad)";
            return false;
        }
        p.parts.push_back(std::move(pt));
    }
    out = std::move(p);
    return true;
}

std::string snapshot(const Piece& p, double reverb) {
    const double spb = 60.0 / std::max(p.bpm, 1.0);
    const double beats = (double)p.bars * p.beats_per_bar;
    cJSON* s = cJSON_CreateObject();
    cJSON* meta = cJSON_AddObjectToObject(s, "meta");
    cJSON_AddNumberToObject(meta, "ppqn", 96);
    cJSON_AddNumberToObject(meta, "bpm", p.bpm);
    cJSON_AddNumberToObject(meta, "beats_per_bar", p.beats_per_bar);
    cJSON_AddNumberToObject(meta, "beat_unit", 4);
    cJSON_AddNumberToObject(meta, "duration_ticks", beats * 96);
    cJSON_AddNumberToObject(meta, "duration_s", beats * spb);
    cJSON_AddStringToObject(meta, "key", (note_name(60 + p.key.tonic).substr(0, note_name(60 + p.key.tonic).size() - 1) + " " + p.key.mode).c_str());
    cJSON_AddStringToObject(meta, "mood", p.mood.name.c_str());
    cJSON* voices = cJSON_AddArrayToObject(s, "voices");
    cJSON* graph = cJSON_AddObjectToObject(s, "graph");
    cJSON* nodes = cJSON_AddArrayToObject(graph, "nodes");
    cJSON* edges = cJSON_AddArrayToObject(graph, "edges");
    auto node = [&](const std::string& id, const char* kind, cJSON* params) {
        cJSON* n = cJSON_CreateObject();
        cJSON_AddStringToObject(n, "id", id.c_str());
        cJSON_AddStringToObject(n, "kind", kind);
        cJSON_AddItemToObject(n, "params", params ? params : cJSON_CreateObject());
        cJSON_AddItemToArray(nodes, n);
    };
    auto edge = [&](const std::string& a, const std::string& b) {
        cJSON* e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "from", a.c_str());
        cJSON_AddStringToObject(e, "to", b.c_str());
        cJSON_AddItemToArray(edges, e);
    };
    for (const Part& pt : p.parts) {
        cJSON* v = cJSON_CreateObject();
        cJSON_AddStringToObject(v, "generator", pt.name.c_str());
        cJSON_AddStringToObject(v, "kind", "osc");
        cJSON* c = cJSON_AddObjectToObject(v, "content");
        cJSON_AddStringToObject(c, "wave", pt.wave.c_str());
        cJSON_AddNumberToObject(c, "attack", pt.attack);
        cJSON_AddNumberToObject(c, "decay", pt.decay);
        cJSON_AddNumberToObject(c, "sustain", pt.sustain);
        cJSON_AddNumberToObject(c, "release", pt.release);
        cJSON_AddNumberToObject(c, "pan", pt.pan);
        cJSON* seq = cJSON_AddObjectToObject(v, "sequencer");
        cJSON_AddStringToObject(seq, "name", (pt.name + ":notes").c_str());
        cJSON* ns = cJSON_AddArrayToObject(v, "notes");
        for (const TNote& n : pt.notes) {
            cJSON* j = cJSON_CreateObject();
            cJSON_AddNumberToObject(j, "pitch", n.pitch);
            cJSON_AddNumberToObject(j, "velocity", n.velocity);
            cJSON_AddNumberToObject(j, "start", std::round(n.start * 96));
            cJSON_AddNumberToObject(j, "length", std::round(n.length * 96));
            cJSON_AddNumberToObject(j, "start_s", n.start * spb);
            cJSON_AddNumberToObject(j, "length_s", n.length * spb);
            cJSON_AddItemToArray(ns, j);
        }
        cJSON* route = cJSON_AddArrayToObject(v, "route");
        cJSON_AddItemToArray(route, cJSON_CreateString(pt.name.c_str()));
        cJSON_AddItemToArray(voices, v);
        node(pt.name, "osc", nullptr);
        cJSON* gp = cJSON_CreateObject();
        cJSON_AddNumberToObject(gp, "amount", pt.gain);
        node("gain:" + pt.name, "gain", gp);
        edge(pt.name, "gain:" + pt.name);
        edge("gain:" + pt.name, "mix");
    }
    node("mix", "mix", nullptr);
    cJSON* op = cJSON_CreateObject();
    cJSON_AddNumberToObject(op, "gain", 1);
    node("out", "output", op);
    if (reverb > 0) {
        cJSON* rp = cJSON_CreateObject();
        cJSON_AddNumberToObject(rp, "amount", reverb);
        node("room", "reverb", rp);
        edge("mix", "room");
        edge("room", "out");
    } else {
        edge("mix", "out");
    }
    cJSON* outs = cJSON_AddArrayToObject(s, "outputs");
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", "out");
    cJSON_AddNumberToObject(o, "gain", 1);
    cJSON_AddItemToArray(outs, o);
    char* t = cJSON_PrintUnformatted(s);
    std::string json = t ? t : "{}";
    cJSON_free(t);
    cJSON_Delete(s);
    return json;
}

} // namespace vls::theory
