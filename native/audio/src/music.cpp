/* music.cpp — the `music.*` and `theory.*` verbs (see vls/music.hpp, vls/theory.hpp). */
#include "vls/music.hpp"

#include "cJSON.h"
#include "vls/engine.hpp"

#include <algorithm>
#include <cmath>

namespace vls {
namespace {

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

std::string pc_name(int pc) {
    static const char* n[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return n[((pc % 12) + 12) % 12];
}

cJSON* notes_json(const std::vector<theory::TNote>& ns) {
    cJSON* a = cJSON_CreateArray();
    for (const theory::TNote& n : ns) {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "pitch", n.pitch);
        cJSON_AddStringToObject(j, "name", theory::note_name(n.pitch).c_str());
        cJSON_AddNumberToObject(j, "start", n.start);
        cJSON_AddNumberToObject(j, "length", n.length);
        cJSON_AddNumberToObject(j, "velocity", n.velocity);
        cJSON_AddItemToArray(a, j);
    }
    return a;
}

cJSON* mood_json(const theory::Mood& m) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", m.name.c_str());
    cJSON_AddNumberToObject(j, "valence", m.valence);
    cJSON_AddNumberToObject(j, "energy", m.energy);
    cJSON_AddStringToObject(j, "mode", m.mode.c_str());
    cJSON_AddStringToObject(j, "progression", m.progression.c_str());
    cJSON_AddNumberToObject(j, "bpm", m.bpm);
    cJSON_AddStringToObject(j, "arpeggio", m.arp.c_str());
    cJSON_AddStringToObject(j, "contour", m.contour.c_str());
    cJSON_AddNumberToObject(j, "density", m.density);
    return j;
}

/* compose arguments, shared by theory.compose, theory.patch and music.mood */
theory::ComposeSpec compose_spec(const cJSON* a) {
    theory::ComposeSpec s;
    s.valence = narg(a, "valence", 0);
    s.energy = narg(a, "energy", 0.5);
    s.mood = sarg(a, "mood");
    s.key = sarg(a, "key");
    s.mode = sarg(a, "mode");
    s.progression = sarg(a, "progression");
    s.bars = (int)narg(a, "bars", 8);
    s.seed = (uint32_t)narg(a, "seed", 1);
    const cJSON* parts = get(a, "parts");
    if (parts && cJSON_IsArray(parts)) {
        s.parts.clear();
        const cJSON* p = nullptr;
        cJSON_ArrayForEach(p, parts) if (cJSON_IsString(p)) s.parts.push_back(p->valuestring);
    }
    return s;
}

/* "D minor" -> tonic "D", mode "minor"; a bare tonic takes "major". */
void split_key(const std::string& text, std::string& tonic, std::string& mode) {
    tonic = text;
    mode = "major";
    const size_t sp = text.find(' ');
    if (sp == std::string::npos) return;
    tonic = text.substr(0, sp);
    const std::string m = text.substr(sp + 1);
    const size_t f = m.find_first_not_of(" \t");
    if (f == std::string::npos) return;
    const size_t l = m.find_last_not_of(" \t");
    mode = m.substr(f, l - f + 1);
}

/* [{pitch|name, start, length, velocity}] -> theory::TNote in beats. */
bool parse_tnotes(const cJSON* a, std::vector<theory::TNote>& out, std::string& err) {
    const cJSON* x = nullptr;
    cJSON_ArrayForEach(x, a) {
        theory::TNote n;
        const cJSON* p = get(x, "pitch");
        if (p && cJSON_IsNumber(p)) {
            n.pitch = p->valueint;
        } else {
            const std::string name = sarg(x, "name");
            n.pitch = theory::parse_note(name, 4);
            if (n.pitch < 0) { err = "note name '" + name + "' is not readable"; return false; }
        }
        n.start = narg(x, "start", 0);
        n.length = narg(x, "length", 1);
        n.velocity = (int)narg(x, "velocity", 100);
        out.push_back(n);
    }
    return true;
}

Quantize at_arg(const cJSON* a, Quantize d) {
    Quantize q = d;
    const std::string s = sarg(a, "at");
    if (!s.empty()) parse_quantize(s, q);
    return q;
}

} // namespace

Music::Music(Engine& e) : e_(e) {
    std::string err;
    theory::make_key("C", "major", key_, err);
    mood_ = theory::mood(0, 0.5);
}

bool Music::set_key(const std::string& tonic, const std::string& mode, std::string& err) {
    theory::Key k;
    if (!theory::make_key(tonic, mode, k, err)) return false;
    key_ = k;
    key_fixed_ = true;
    return true;
}

bool Music::mood(const theory::ComposeSpec& spec_in, Quantize at, std::string& err, std::string* summary) {
    theory::ComposeSpec spec = spec_in;
    if (spec.key.empty() && key_fixed_) spec.key = pc_name(key_.tonic);   // a fixed key keeps its tonic; the mood picks the mode
    theory::Piece p;
    if (!theory::compose(spec, p, err)) return false;
    const std::string name = "music:mood:" + std::to_string(++counter_);
    LoadReport rep = e_.define(name, theory::snapshot(p, 0.25));
    if (!rep.ok) { err = rep.error; return false; }
    SpawnOptions o;
    o.clock = Clock::Transport;
    o.autostart = false;
    o.group = "music";
    rep = e_.spawn(name, name, o);
    if (!rep.ok) { err = rep.error; return false; }
    if (!current_.empty()) {   // the old piece ends on the same boundary, its tail rings
        e_.cue(current_, false, at);
        const double bar_s = 60.0 / std::max(mood_.bpm, 1.0) * 4;
        despawn_at_.push_back({now_ + 2 * bar_s + 4, current_});
    }
    e_.cue(name, true, at, p.bpm, p.beats_per_bar);
    current_ = name;
    key_ = p.key;
    mood_ = p.mood;
    if (summary) *summary = p.mood.name + " in " + pc_name(p.key.tonic) + " " + p.key.mode + ", " +
                            std::to_string((int)p.bpm) + " BPM";
    return true;
}

bool Music::motif(const std::string& name, Quantize at, float velocity, std::string& err) {
    std::vector<theory::TNote> notes;
    const int vel = velocity >= 0 ? std::clamp((int)std::lround(velocity * 127), 1, 127) : 110;
    if (!theory::motif(key_, name, notes, 5, vel)) {
        err = "no motif named '" + name + "'";
        return false;
    }
    const bool music_running = e_.status().playing;
    theory::Piece p;
    p.key = key_;
    p.mood = mood_;
    p.bpm = music_running ? mood_.bpm : 110;
    double end = 0;
    for (const auto& n : notes) end = std::max(end, n.start + n.length);
    p.bars = std::max(1, (int)std::ceil(end / 4));
    theory::Part part;
    part.name = "motif";
    part.notes = notes;
    part.wave = "triangle";
    part.attack = 0.004;
    part.decay = 0.25;
    part.sustain = 0.35;
    part.release = 0.6;
    part.gain = 0.8;
    p.parts.push_back(part);
    const std::string inst = "music:motif:" + std::to_string(++counter_);
    LoadReport rep = e_.define(inst, theory::snapshot(p, 0.3));
    if (!rep.ok) { err = rep.error; return false; }
    SpawnOptions o;
    o.once = true;
    o.group = "motif";
    if (music_running) {   // in time with the music
        o.clock = Clock::Transport;
        o.autostart = false;
        rep = e_.spawn(inst, inst, o);
        if (rep.ok) e_.cue(inst, true, at);
    } else {               // no music: now
        o.clock = Clock::Free;
        rep = e_.spawn(inst, inst, o);
    }
    if (!rep.ok) { err = rep.error; return false; }
    despawn_at_.push_back({now_ + p.bars * 4 * 60.0 / p.bpm + 3, inst});
    return true;
}

bool Music::biome_define(const cJSON* a, std::string& err) {
    const cJSON* tracks = get(a, "tracks");
    if (!tracks || !cJSON_IsArray(tracks)) { err = "music.biome_define needs a `tracks` array"; return false; }
    biomes_.clear();
    biome_instances_.clear();
    const cJSON* t = nullptr;
    cJSON_ArrayForEach(t, tracks) {
        BiomeSpec b;
        b.biome = sarg(t, "biome");
        if (b.biome.empty()) { err = "each biome track needs a `biome`"; return false; }
        split_key(sarg(t, "key", "C major"), b.tonic, b.mode);
        b.bpm = narg(t, "bpm", 120);
        b.progression = sarg(t, "progression");
        b.timbre = sarg(t, "timbre", "triangle");
        b.bars = (int)narg(t, "bars", 8);
        b.seed = (uint32_t)narg(t, "seed", 1);
        const cJSON* notes = get(t, "notes");
        if (notes && cJSON_IsArray(notes) && !parse_tnotes(notes, b.notes, err)) return false;
        biomes_.push_back(std::move(b));
    }
    return true;
}

bool Music::biome(const std::vector<float>& weights, float gain, std::string& err, bool shared) {
    if (biomes_.empty()) return true;   // nothing declared: silent, not an error
    if (biome_instances_.empty()) {
        for (const BiomeSpec& b : biomes_) {
            double end = 0;
            for (const theory::TNote& n : b.notes) end = std::max(end, n.start + n.length);
            theory::ComposeSpec cs;
            cs.key = b.tonic;
            cs.mode = b.mode;
            cs.progression = b.progression;
            cs.bars = std::max(b.bars, std::max(1, (int)std::ceil(end / 4.0)));
            cs.energy = std::clamp((b.bpm - 60.0) / 120.0, 0.0, 1.0);
            cs.seed = b.seed;
            cs.parts = {"arpeggio", "bass", "pad"};
            theory::Piece p;
            if (!theory::compose(cs, p, err)) return false;
            p.bpm = b.bpm;
            // the extracted motif rides on top, its exact contour kept
            theory::Part mot;
            mot.name = "motif";
            mot.notes = b.notes;
            mot.wave = b.timbre;
            mot.attack = 0.004;
            mot.decay = 0.25;
            mot.sustain = 0.35;
            mot.release = 0.6;
            mot.gain = 0.7;
            p.parts.insert(p.parts.begin(), std::move(mot));
            const std::string inst = "music:biome:" + b.biome;
            LoadReport rep = e_.define(inst, theory::snapshot(p, 0.25));
            if (!rep.ok) { err = rep.error; return false; }
            SpawnOptions o;
            o.clock = Clock::Free;
            o.autostart = true;
            o.gain = 0;
            o.group = "music";
            o.shared_phase = shared;
            rep = e_.spawn(inst, inst, o);
            if (!rep.ok) { err = rep.error; return false; }
            biome_instances_.push_back(inst);
        }
    }
    for (size_t i = 0; i < biome_instances_.size(); ++i) {
        const float w = i < weights.size() ? weights[i] : 0.0f;
        e_.set_gain(biome_instances_[i], w * gain);
    }
    return true;
}

void Music::stop(Quantize at) {
    if (current_.empty()) return;
    e_.cue(current_, false, at);
    despawn_at_.push_back({now_ + 8, current_});
    current_.clear();
}

void Music::tick(double dt) {
    now_ += dt;
    for (size_t i = 0; i < despawn_at_.size();) {
        if (despawn_at_[i].first <= now_) {
            e_.despawn(despawn_at_[i].second);
            e_.forget(despawn_at_[i].second);
            despawn_at_.erase(despawn_at_.begin() + (long)i);
        } else {
            ++i;
        }
    }
}

const std::vector<Music::VerbInfo>& Music::verbs() {
    static const std::vector<VerbInfo> v = {
        {"music.key", "{key, mode?}", "the key motifs play in (mood music keeps its tonic and takes its mood's mode)"},
        {"music.mood", "{valence?: -1..1, energy?: 0..1, mood?: happy|sad|calm|tense|heroic|mysterious|playful|dreamy, key?, mode?, progression?, bars?, seed?, at?: bar}",
         "compose music in a mood and bring it in on the bar (the old piece stops there)"},
        {"music.motif", "{motif: chime|fanfare|sad-sting|question|answer|rise|fall, at?: beat, velocity?: 0..1}",
         "a short phrase in the current key, on the beat (at once when no music runs)"},
        {"music.stop", "{at?: bar}", "stop the mood music on a boundary"},
        {"music.biome_define", "{tracks: [{biome, key, bpm, progression, timbre, notes: [{pitch|name, start, length, velocity}]}]}",
         "declare the album-track biome soundtrack beds (one per biome), each voicing that track's extracted motif"},
        {"music.biome", "{weights: [7], gain?, shared?}", "set the world's biome blend weights; the beds crossfade live (shared: on the transport's phase)"},
        {"music.status", "{}", "the key, the mood, what is playing"},
        {"theory.scale", "{key?, mode?}", "a scale's pitches"},
        {"theory.progression", "{progression, key?, mode?}", "a progression's chords (Roman numerals or degrees), diatonic to the key"},
        {"theory.mood", "{valence?, energy? | name?}", "a mood's musical parameters"},
        {"theory.moods", "{}", "the named moods and the scales/modes and motifs it knows"},
        {"theory.compose", "{valence?, energy?, mood?, key?, mode?, progression?, bars?, seed?, parts?: [melody, arpeggio, bass, pad]}",
         "a piece's notes (beats), part by part"},
        {"theory.motif", "{motif, key?, mode?}", "a motif's notes"},
        {"theory.patch", "{…as compose, reverb?}", "a playable render snapshot of a composed piece (define it, spawn it)"},
    };
    return v;
}

bool Music::dispatch(const std::string& verb, const cJSON* a, cJSON*& data, std::string& err) {
    // ── music.* : stateful, it plays ──
    if (verb == "music.key") {
        return set_key(sarg(a, "key", "C"), sarg(a, "mode", "major"), err);
    }
    if (verb == "music.mood") {
        std::string summary;
        if (!mood(compose_spec(a), at_arg(a, Quantize::Bar), err, &summary)) return false;
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "instance", current_.c_str());
        cJSON_AddStringToObject(data, "playing", summary.c_str());
        return true;
    }
    if (verb == "music.motif") {
        return motif(sarg(a, "motif", "chime"), at_arg(a, Quantize::Beat), (float)narg(a, "velocity", -1), err);
    }
    if (verb == "music.stop") {
        stop(at_arg(a, Quantize::Bar));
        return true;
    }
    if (verb == "music.biome_define") {
        if (!biome_define(a, err)) return false;
        data = cJSON_CreateObject();
        cJSON* arr = cJSON_AddArrayToObject(data, "biomes");
        for (const auto& b : biomes_) cJSON_AddItemToArray(arr, cJSON_CreateString(b.biome.c_str()));
        return true;
    }
    if (verb == "music.biome") {
        std::vector<float> weights;
        const cJSON* w = get(a, "weights");
        const cJSON* x = nullptr;
        if (w && cJSON_IsArray(w)) cJSON_ArrayForEach(x, w) if (cJSON_IsNumber(x)) weights.push_back((float)x->valuedouble);
        const cJSON* sh = get(a, "shared");
        if (!biome(weights, (float)narg(a, "gain", 1), err, sh && cJSON_IsTrue(sh))) return false;
        data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "biomes", (double)biomes_.size());
        cJSON_AddNumberToObject(data, "beds", (double)biome_instances_.size());
        return true;
    }
    if (verb == "music.status") {
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "key", (pc_name(key_.tonic) + " " + key_.mode).c_str());
        cJSON_AddItemToObject(data, "mood", mood_json(mood_));
        cJSON_AddStringToObject(data, "instance", current_.c_str());
        return true;
    }
    // ── theory.* : pure ──
    auto key_arg = [&](theory::Key& k) {
        const std::string tonic = sarg(a, "key");
        const std::string mode = sarg(a, "mode");
        if (tonic.empty() && mode.empty()) { k = key_; return true; }
        return theory::make_key(tonic.empty() ? pc_name(key_.tonic) : tonic, mode.empty() ? "major" : mode, k, err);
    };
    if (verb == "theory.scale") {
        theory::Key k;
        if (!key_arg(k)) return false;
        data = cJSON_CreateObject();
        std::vector<theory::TNote> ns;
        for (int d = 0; d <= (int)k.steps.size(); ++d) ns.push_back({k.pitch(d, 4), (double)d, 1, 100});
        cJSON_AddItemToObject(data, "notes", notes_json(ns));
        return true;
    }
    if (verb == "theory.progression") {
        theory::Key k;
        if (!key_arg(k)) return false;
        std::vector<theory::Chord> cs;
        if (!theory::parse_progression(sarg(a, "progression", "I IV V I"), cs, err)) return false;
        data = cJSON_CreateArray();
        for (const theory::Chord& c : cs) {
            cJSON* j = cJSON_CreateObject();
            cJSON_AddStringToObject(j, "chord", c.label.c_str());
            cJSON* t = cJSON_AddArrayToObject(j, "pitches");
            cJSON* nm = cJSON_AddArrayToObject(j, "names");
            for (int p : c.tones(k, 4)) {
                cJSON_AddItemToArray(t, cJSON_CreateNumber(p));
                cJSON_AddItemToArray(nm, cJSON_CreateString(theory::note_name(p).c_str()));
            }
            cJSON_AddItemToArray(data, j);
        }
        return true;
    }
    if (verb == "theory.mood") {
        theory::Mood m;
        const std::string name = sarg(a, "name");
        if (!name.empty()) {
            if (!theory::named_mood(name, m)) { err = "no mood named '" + name + "'"; return false; }
        } else {
            m = theory::mood(narg(a, "valence", 0), narg(a, "energy", 0.5));
        }
        data = mood_json(m);
        return true;
    }
    if (verb == "theory.moods") {
        data = cJSON_CreateObject();
        cJSON* ms = cJSON_AddArrayToObject(data, "moods");
        for (const theory::Mood& m : theory::moods()) cJSON_AddItemToArray(ms, mood_json(m));
        cJSON* sc = cJSON_AddArrayToObject(data, "scales");
        for (const auto& [n, s] : theory::scales()) cJSON_AddItemToArray(sc, cJSON_CreateString(n.c_str()));
        cJSON* mo = cJSON_AddArrayToObject(data, "motifs");
        for (const std::string& n : theory::motif_names()) cJSON_AddItemToArray(mo, cJSON_CreateString(n.c_str()));
        return true;
    }
    if (verb == "theory.compose" || verb == "theory.patch") {
        theory::Piece p;
        if (!theory::compose(compose_spec(a), p, err)) return false;
        if (verb == "theory.patch") {
            data = cJSON_Parse(theory::snapshot(p, narg(a, "reverb", 0.25)).c_str());
            return true;
        }
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "key", (pc_name(p.key.tonic) + " " + p.key.mode).c_str());
        cJSON_AddItemToObject(data, "mood", mood_json(p.mood));
        cJSON_AddNumberToObject(data, "bpm", p.bpm);
        cJSON_AddNumberToObject(data, "bars", p.bars);
        cJSON* parts = cJSON_AddObjectToObject(data, "parts");
        for (const theory::Part& pt : p.parts) cJSON_AddItemToObject(parts, pt.name.c_str(), notes_json(pt.notes));
        return true;
    }
    if (verb == "theory.motif") {
        theory::Key k;
        if (!key_arg(k)) return false;
        std::vector<theory::TNote> ns;
        if (!theory::motif(k, sarg(a, "motif", "chime"), ns)) { err = "no motif named '" + sarg(a, "motif") + "'"; return false; }
        data = cJSON_CreateObject();
        cJSON_AddItemToObject(data, "notes", notes_json(ns));
        return true;
    }
    err = "unknown verb '" + verb + "'";
    return false;
}

} // namespace vls
