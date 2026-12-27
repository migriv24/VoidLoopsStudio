/* leitmotif.cpp — the leitmotif system (see vls/leitmotif.hpp). */
#include "vls/leitmotif.hpp"

#include "cJSON.h"
#include "vls/engine.hpp"

#include <algorithm>
#include <cmath>
#include <queue>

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
cJSON* strings(const std::vector<std::string>& v) {
    cJSON* a = cJSON_CreateArray();
    for (const std::string& s : v) cJSON_AddItemToArray(a, cJSON_CreateString(s.c_str()));
    return a;
}
bool has(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

/* "C major" → Key; a bare tonic takes `major`. */
bool key_from(const std::string& text, theory::Key& k, std::string& err) {
    std::string t = text, m = "major";
    const size_t sp = text.find(' ');
    if (sp != std::string::npos) {
        t = text.substr(0, sp);
        m = text.substr(sp + 1);
        while (!m.empty() && (m.back() == ' ' || m.back() == '\t')) m.pop_back();
        const size_t f = m.find_first_not_of(" \t");
        m = f == std::string::npos ? "major" : m.substr(f);
    }
    if (t.empty()) t = "C";
    return theory::make_key(t, m, k, err);
}

bool key_major(const theory::Key& k) { return k.steps.size() > 2 && k.steps[2] == 4; }

std::vector<MotifNote> parse_notes(const cJSON* a, std::string& err) {
    std::vector<MotifNote> ns;
    const cJSON* x = nullptr;
    cJSON_ArrayForEach(x, a) {
        MotifNote n;
        const cJSON* p = get(x, "pitch");
        if (p && cJSON_IsNumber(p)) {
            n.pitch = p->valueint;
        } else {
            const std::string name = sarg(x, "name");
            n.pitch = theory::parse_note(name, 4);
            if (n.pitch < 0) { err = "note name '" + name + "' is not readable"; return {}; }
        }
        n.start = narg(x, "start", 0);
        n.length = narg(x, "length", 1);
        n.velocity = (int)narg(x, "velocity", 100);
        ns.push_back(n);
    }
    return ns;
}

cJSON* note_json(const MotifNote& n) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "pitch", n.pitch);
    cJSON_AddStringToObject(j, "name", theory::note_name(n.pitch).c_str());
    cJSON_AddNumberToObject(j, "start", n.start);
    cJSON_AddNumberToObject(j, "length", n.length);
    cJSON_AddNumberToObject(j, "velocity", n.velocity);
    return j;
}

cJSON* motif_json(const Motif& m) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", m.name.c_str());
    if (!m.base.empty()) cJSON_AddStringToObject(j, "base", m.base.c_str());
    cJSON_AddStringToObject(j, "kind", m.kind.c_str());
    cJSON_AddItemToObject(j, "transforms", strings(m.transforms));
    cJSON_AddStringToObject(j, "key", m.key.c_str());
    cJSON_AddNumberToObject(j, "bpm", m.bpm);
    cJSON_AddNumberToObject(j, "beats_per_bar", m.beats_per_bar);
    cJSON_AddStringToObject(j, "timbre", m.timbre.c_str());
    cJSON* ns = cJSON_AddArrayToObject(j, "notes");
    for (const MotifNote& n : m.notes) cJSON_AddItemToArray(ns, note_json(n));
    return j;
}

cJSON* statement_json(const MotifStatement& st) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "id", st.id.c_str());
    cJSON_AddStringToObject(j, "motif", st.motif.c_str());
    cJSON_AddNumberToObject(j, "at", st.at);
    if (!st.key.empty()) cJSON_AddStringToObject(j, "key", st.key.c_str());
    if (!st.timbre.empty()) cJSON_AddStringToObject(j, "timbre", st.timbre.c_str());
    if (st.bpm > 0) cJSON_AddNumberToObject(j, "bpm", st.bpm);
    cJSON_AddNumberToObject(j, "gain", st.gain);
    cJSON_AddBoolToObject(j, "started", st.started);
    cJSON_AddBoolToObject(j, "finished", st.finished);
    return j;
}

cJSON* transition_json(const TransitionInfo& t) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "from", t.from.c_str());
    cJSON_AddStringToObject(j, "to", t.to.c_str());
    cJSON_AddStringToObject(j, "generated", t.generated.c_str());
    cJSON* ct = cJSON_AddArrayToObject(j, "common_tones");
    for (int pc : t.common_tones) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "pc", pc);
        cJSON_AddStringToObject(x, "name", theory::note_name(60 + pc).substr(0, theory::note_name(60 + pc).size() - 1).c_str());
        cJSON_AddItemToArray(ct, x);
    }
    cJSON_AddNumberToObject(j, "common_tone_count", t.common_tone_count);
    cJSON_AddNumberToObject(j, "voice_leading_cost", t.voice_leading_cost);
    cJSON_AddNumberToObject(j, "harmonic_distance", t.harmonic_distance);
    cJSON_AddNumberToObject(j, "metric_alignment", t.metric_alignment);
    cJSON_AddNumberToObject(j, "quality", t.quality);
    return j;
}

/* Neo-Riemannian distance: shortest P/L/R path between two major/minor triads
 * on the Tonnetz (the 24-triad PLR group is connected). */
int plr_distance(int ra, bool ma, int rb, bool mb) {
    if (ra == rb && ma == mb) return 0;
    std::map<std::pair<int, bool>, int> dist;
    std::queue<std::pair<int, bool>> q;
    dist[{ra, ma}] = 0;
    q.push({ra, ma});
    while (!q.empty()) {
        const auto [r, maj] = q.front();
        q.pop();
        const int d = dist[{r, maj}];
        std::vector<std::pair<int, bool>> ns;
        ns.push_back({r, !maj});                                   // P: parallel
        if (maj) {
            ns.push_back({(r - 3 + 12) % 12, false});              // R: relative
            ns.push_back({(r + 4) % 12, false});                   // L: leading-tone exchange
        } else {
            ns.push_back({(r + 3) % 12, true});
            ns.push_back({(r - 4 + 12) % 12, true});
        }
        for (const auto& nx : ns) {
            if (nx.first == rb && nx.second == mb) return d + 1;
            if (!dist.count(nx)) {
                dist[nx] = d + 1;
                q.push(nx);
            }
        }
    }
    return 6;   // unreachable in practice: the graph is connected
}

double voice_leading_cost(const std::vector<int>& a, const std::vector<int>& b) {
    if (a.empty() || b.empty()) return 12.0;
    std::vector<int> x = a, y = b;
    std::sort(x.begin(), x.end());
    std::sort(y.begin(), y.end());
    const size_t n = std::min(x.size(), y.size());
    double sum = 0;
    for (size_t i = 0; i < n; ++i) sum += std::abs(x[i] - y[i]);
    const size_t extra = std::max(x.size(), y.size()) - n;
    return (sum + (double)extra * 12.0) / (double)std::max(x.size(), y.size());
}

std::vector<int> pitch_classes(const std::vector<MotifNote>& ns) {
    std::vector<int> out;
    for (const MotifNote& n : ns) {
        const int pc = ((n.pitch % 12) + 12) % 12;
        if (std::find(out.begin(), out.end(), pc) == out.end()) out.push_back(pc);
    }
    return out;
}

} // namespace

Leitmotif::Leitmotif(Engine& e) : e_(e) {}

bool Leitmotif::declare(const Motif& m, std::string& err) {
    if (m.name.empty()) { err = "a motif needs a `name`"; return false; }
    if (m.notes.empty()) { err = "a motif needs at least one note"; return false; }
    theory::Key k;
    if (!key_from(m.key, k, err)) return false;
    motifs_[m.name] = m;
    return true;
}

bool Leitmotif::apply(Motif& m, const std::string& op, const cJSON* a, std::string& err) {
    theory::Key k;
    if (!key_from(m.key, k, err)) return false;

    if (op == "transpose") {
        double semi = narg(a, "semitones", 0);
        const std::string target = sarg(a, "key");
        if (!target.empty()) {
            theory::Key tk;
            if (!key_from(target, tk, err)) return false;
            int d = ((tk.tonic - k.tonic) % 12 + 12) % 12;
            if (d > 6) d -= 12;
            semi = d;
            m.key = target;
        } else {
            const int pc = ((k.tonic + (int)std::lround(semi)) % 12 + 12) % 12;
            m.key = theory::note_name(60 + pc).substr(0, theory::note_name(60 + pc).size() - 1) + " " + k.mode;
        }
        for (MotifNote& n : m.notes) n.pitch += (int)std::lround(semi);
        m.transforms.push_back("transpose:" + std::to_string((int)std::lround(semi)));
        return true;
    }
    if (op == "modal") {
        const std::string mode = sarg(a, "mode", k.mode);
        theory::Key tk;
        if (!theory::make_key(theory::note_name(60 + k.tonic).substr(0, theory::note_name(60 + k.tonic).size() - 1), mode, tk, err))
            return false;
        for (MotifNote& n : m.notes) {
            int best = n.pitch, bd = 99;
            for (int c = n.pitch - 12; c <= n.pitch + 12; ++c)
                if (tk.contains(c)) { const int d = std::abs(c - n.pitch); if (d < bd) { bd = d; best = c; } }
            n.pitch = best;
        }
        m.key = theory::note_name(60 + tk.tonic).substr(0, theory::note_name(60 + tk.tonic).size() - 1) + " " + mode;
        m.transforms.push_back("modal:" + mode);
        return true;
    }
    if (op == "invert") {
        if (m.notes.empty()) { err = "cannot invert an empty motif"; return false; }
        double axis = narg(a, "axis", m.notes.front().pitch);
        for (MotifNote& n : m.notes) n.pitch = (int)std::lround(2 * axis - n.pitch);
        m.transforms.push_back("invert");
        return true;
    }
    if (op == "retrograde") {
        double total = 0;
        for (const MotifNote& n : m.notes) total = std::max(total, n.start + n.length);
        std::reverse(m.notes.begin(), m.notes.end());
        for (MotifNote& n : m.notes) n.start = total - (n.start + n.length);
        m.transforms.push_back("retrograde");
        return true;
    }
    if (op == "augment" || op == "diminish") {
        const double factor = op == "augment" ? narg(a, "factor", 2.0) : narg(a, "factor", 0.5);
        if (factor <= 0) { err = op + " needs a positive `factor`"; return false; }
        for (MotifNote& n : m.notes) { n.start *= factor; n.length *= factor; }
        m.transforms.push_back(op + ":" + std::to_string(factor));
        return true;
    }
    if (op == "displace") {
        const double beats = narg(a, "beats", 1);
        for (MotifNote& n : m.notes) n.start += beats;
        m.transforms.push_back("displace:" + std::to_string(beats));
        return true;
    }
    if (op == "fragment") {
        const int take = (int)narg(a, "take", 0), every = (int)narg(a, "every", 0);
        std::vector<MotifNote> keep;
        if (every > 0) {
            for (size_t i = 0; i < m.notes.size(); ++i)
                if ((i % every) == 0) keep.push_back(m.notes[i]);
        } else {
            const size_t n = take > 0 ? (size_t)take : 1;
            for (size_t i = 0; i < std::min(n, m.notes.size()); ++i) keep.push_back(m.notes[i]);
        }
        m.notes = keep;
        m.transforms.push_back("fragment:" + (every > 0 ? "every " + std::to_string(every) : "take " + std::to_string(take)));
        return true;
    }
    if (op == "reharmonize") {
        const std::string prog = sarg(a, "progression", "I");
        std::vector<theory::Chord> chords;
        if (!theory::parse_progression(prog, chords, err)) return false;
        for (MotifNote& n : m.notes) {
            const int idx = ((int)std::floor(n.start / 4.0)) % std::max<size_t>(chords.size(), 1);
            const std::vector<int> tones = chords[idx].tones(k, n.pitch / 12);
            int best = n.pitch, bd = 99;
            for (int t : tones) { const int d = std::abs(t - n.pitch); if (d < bd) { bd = d; best = t; } }
            n.pitch = best;
        }
        m.transforms.push_back("reharmonize:" + prog);
        return true;
    }
    if (op == "timbre") {
        const std::string t = sarg(a, "timbre");
        if (t.empty()) { err = "timbre needs a `timbre`"; return false; }
        m.timbre = t;
        m.transforms.push_back("timbre:" + t);
        return true;
    }
    err = "unknown motif op '" + op + "'";
    return false;
}

bool Leitmotif::vary(const std::string& name, const std::string& op, const cJSON* args,
                     const std::string& as, Motif& out, std::string& err) {
    auto it = motifs_.find(name);
    if (it == motifs_.end()) { err = "no motif named '" + name + "'"; return false; }
    Motif m = it->second;
    if (!apply(m, op, args, err)) return false;
    m.name = as.empty() ? name + ":" + op + ":" + std::to_string(++counter_) : as;
    m.base = name;
    motifs_[m.name] = m;
    out = m;
    return true;
}

bool Leitmotif::transition(const std::string& from, const std::string& to, double length_beats,
                           TransitionInfo& out, std::string& err) {
    auto a = motifs_.find(from), b = motifs_.find(to);
    if (a == motifs_.end() || b == motifs_.end()) { err = "transition needs two existing motifs"; return false; }
    theory::Key ka, kb;
    if (!key_from(a->second.key, ka, err) || !key_from(b->second.key, kb, err)) return false;

    const std::vector<int> pca = pitch_classes(a->second.notes), pcb = pitch_classes(b->second.notes);
    out.from = from;
    out.to = to;
    out.common_tones.clear();
    for (int pc : pca) if (std::find(pcb.begin(), pcb.end(), pc) != pcb.end()) out.common_tones.push_back(pc);
    out.common_tone_count = (int)out.common_tones.size();

    std::vector<int> pa, pb;
    for (const MotifNote& n : a->second.notes) pa.push_back(n.pitch);
    for (const MotifNote& n : b->second.notes) pb.push_back(n.pitch);
    out.voice_leading_cost = voice_leading_cost(pa, pb);
    out.harmonic_distance = (double)plr_distance(ka.tonic, key_major(ka), kb.tonic, key_major(kb));

    if (a->second.beats_per_bar == b->second.beats_per_bar) {
        const double ratio = std::min(a->second.bpm, b->second.bpm) / std::max(a->second.bpm, b->second.bpm);
        out.metric_alignment = 0.5 + 0.5 * ratio;
    } else if (a->second.beats_per_bar % b->second.beats_per_bar == 0 || b->second.beats_per_bar % a->second.beats_per_bar == 0) {
        out.metric_alignment = 0.5;
    } else {
        out.metric_alignment = 0.25;
    }

    const double common = out.common_tone_count / (double)std::max<size_t>(1, std::min(pca.size(), pcb.size()));
    const double voice = 1.0 / (1.0 + out.voice_leading_cost / 12.0);
    const double harmonic = 1.0 / (1.0 + out.harmonic_distance);
    out.quality = 0.4 * voice + 0.3 * common + 0.2 * harmonic + 0.1 * out.metric_alignment;

    /* Generate the transition motif: a short connective passage. If the two
     * motifs share a pitch class, pedal it; else walk chromatically from the
     * from-key's tonic to the to-key's tonic. */
    Motif t;
    t.name = "transition:" + from + "->" + to;
    t.kind = "transition";
    t.key = a->second.key;
    t.bpm = a->second.bpm;
    t.beats_per_bar = a->second.beats_per_bar;
    t.timbre = a->second.timbre;
    const double lb = length_beats > 0 ? length_beats : 2.0;
    if (!out.common_tones.empty()) {
        const int pc = out.common_tones.front();
        MotifNote n;
        n.pitch = 60 + pc;
        n.start = 0;
        n.length = lb;
        n.velocity = 90;
        t.notes.push_back(n);
    } else {
        int cur = ka.tonic;
        const int target = kb.tonic;
        int step = ((target - cur) % 12 + 12) % 12;
        int dir = step <= 6 ? 1 : -1;
        const int dist = step <= 6 ? step : 12 - step;
        const double dur = lb / std::max(1, dist + 1);
        double tt = 0;
        int pc = cur;
        for (int i = 0; i <= dist; ++i) {
            MotifNote n;
            n.pitch = 60 + pc;
            n.start = tt;
            n.length = dur;
            n.velocity = 90;
            t.notes.push_back(n);
            tt += dur;
            if (i < dist) pc = (pc + dir + 12) % 12;
        }
    }
    motifs_[t.name] = t;
    out.generated = t.name;
    transitions_[from + "|" + to] = out;
    return true;
}

bool Leitmotif::attach(const std::string& motif, const cJSON* args, MotifStatement& out, std::string& err) {
    if (!motifs_.count(motif)) { err = "no motif named '" + motif + "'"; return false; }
    const std::string song = sarg(args, "song");
    if (!song.empty()) {
        if (!has(song_motifs_[song], motif)) song_motifs_[song].push_back(motif);
        out.id = "song:" + song;
        out.motif = motif;
        return true;
    }
    MotifStatement st;
    st.id = "stmt:" + motif + ":" + std::to_string(++counter_);
    st.motif = motif;
    st.at = now_ + narg(args, "at", 0);
    st.key = sarg(args, "key");
    st.timbre = sarg(args, "timbre");
    st.bpm = narg(args, "bpm", 0);
    st.gain = (float)narg(args, "gain", 1);
    statements_.push_back(st);
    out = st;
    return true;
}

void Leitmotif::add_to_soundscape(const std::string& motif) {
    if (!has(soundscape_motifs_, motif)) soundscape_motifs_.push_back(motif);
}

void Leitmotif::set_state(const std::string& motif, const std::string& state) {
    states_[motif] = state;
}

void Leitmotif::render(MotifStatement& st) {
    auto it = motifs_.find(st.motif);
    if (it == motifs_.end()) { st.finished = true; return; }
    const Motif& m = it->second;
    theory::Key mk, sk;
    std::string err;
    if (!key_from(m.key, mk, err) || !key_from(st.key.empty() ? m.key : st.key, sk, err)) { st.finished = true; return; }

    std::vector<MotifNote> notes = m.notes;
    int delta = ((sk.tonic - mk.tonic) % 12 + 12) % 12;
    if (delta > 6) delta -= 12;
    for (MotifNote& n : notes) {
        n.pitch += delta;
        int best = n.pitch, bd = 99;
        for (int c = n.pitch - 12; c <= n.pitch + 12; ++c)
            if (sk.contains(c)) { const int d = std::abs(c - n.pitch); if (d < bd) { bd = d; best = c; } }
        n.pitch = best;
    }
    const double bpm = st.bpm > 0 ? st.bpm : m.bpm;
    double end = 0;
    for (const MotifNote& n : notes) end = std::max(end, n.start + n.length);

    theory::Piece p;
    p.key = sk;
    p.mood = theory::mood(0, 0.5);
    p.bpm = bpm;
    p.beats_per_bar = m.beats_per_bar;
    p.bars = std::max(1, (int)std::ceil(end / m.beats_per_bar));
    theory::Part part;
    part.name = "motif";
    part.notes = notes;
    part.wave = st.timbre.empty() ? m.timbre : st.timbre;
    part.attack = 0.004;
    part.decay = 0.25;
    part.sustain = 0.35;
    part.release = 0.6;
    part.gain = 0.8;
    p.parts.push_back(part);

    const std::string patch = "leitmotif:" + st.motif + ":" + st.id;
    LoadReport rep = e_.define(patch, theory::snapshot(p, 0.2));
    if (!rep.ok) { st.finished = true; return; }
    SpawnOptions o;
    o.clock = Clock::Free;
    o.once = true;
    o.autostart = true;
    o.gain = st.gain;
    o.group = "motif";   // as music.motif's statements are: a host's music volume and ducking reach them
    rep = e_.spawn(patch, patch, o);
    if (!rep.ok) { st.finished = true; return; }
    st.instance = patch;
    st.end = now_ + p.bars * p.beats_per_bar * 60.0 / bpm + 3.0;
}

void Leitmotif::tick(double dt) {
    now_ += dt;
    for (MotifStatement& st : statements_) {
        if (!st.started && now_ >= st.at) {
            render(st);
            st.started = true;
        }
        if (st.started && !st.finished && now_ >= st.end) {
            if (!st.instance.empty()) {
                e_.despawn(st.instance);
                e_.forget(st.instance);
            }
            st.finished = true;
        }
    }
}

bool Leitmotif::dispatch(const std::string& verb_in, const cJSON* a, cJSON*& data,
                         std::string& err, std::vector<std::string>& warnings) {
    (void)warnings;   // the leitmotif verbs do not warn yet
    std::string verb = verb_in;
    if (verb == "soundscape.addMotif") verb = "soundscape.add_motif";
    else if (verb == "soundscape.setMotifTransition") verb = "soundscape.set_motif_transition";
    else if (verb == "soundscape.setMotifState") verb = "soundscape.set_motif_state";

    if (verb == "leitmotif.declare") {
        const std::string name = sarg(a, "name");
        if (name.empty()) { err = "leitmotif.declare needs a `name`"; return false; }
        Motif m;
        m.name = name;
        m.kind = sarg(a, "kind", "melodic");
        m.key = sarg(a, "key", "C major");
        const std::string mode = sarg(a, "mode");
        if (!mode.empty() && m.key.find(' ') == std::string::npos) m.key += " " + mode;
        m.bpm = narg(a, "bpm", 120);
        m.beats_per_bar = (int)narg(a, "beats_per_bar", 4);
        m.timbre = sarg(a, "timbre", "triangle");
        const cJSON* notes = get(a, "notes");
        if (notes && cJSON_IsArray(notes)) {
            m.notes = parse_notes(notes, err);
            if (!err.empty()) return false;
        }
        if (!declare(m, err)) return false;
        data = motif_json(m);
        return true;
    }
    if (verb == "leitmotif.vary" || verb == "leitmotif.transform") {
        const std::string name = sarg(a, "name"), op = sarg(a, "op"), as = sarg(a, "as");
        if (name.empty() || op.empty()) { err = verb + " needs a `name` and an `op`"; return false; }
        Motif out;
        if (!vary(name, op, a, as, out, err)) return false;
        data = motif_json(out);
        return true;
    }
    if (verb == "leitmotif.attach") {
        const std::string motif = sarg(a, "motif");
        if (motif.empty()) { err = "leitmotif.attach needs a `motif`"; return false; }
        MotifStatement st;
        if (!attach(motif, a, st, err)) return false;
        data = statement_json(st);
        return true;
    }
    if (verb == "leitmotif.transition") {
        const std::string from = sarg(a, "from"), to = sarg(a, "to");
        if (from.empty() || to.empty()) { err = "leitmotif.transition needs `from` and `to`"; return false; }
        TransitionInfo t;
        if (!transition(from, to, narg(a, "length", 0), t, err)) return false;
        data = transition_json(t);
        return true;
    }
    if (verb == "leitmotif.list") {
        const std::string name = sarg(a, "motif");
        if (!name.empty()) {
            auto it = motifs_.find(name);
            if (it == motifs_.end()) { err = "no motif named '" + name + "'"; return false; }
            data = motif_json(it->second);
            return true;
        }
        cJSON* arr = cJSON_CreateArray();
        for (const auto& [n, m] : motifs_) cJSON_AddItemToArray(arr, motif_json(m));
        data = arr;
        return true;
    }
    if (verb == "leitmotif.status") {
        data = cJSON_CreateObject();
        cJSON* ms = cJSON_AddArrayToObject(data, "motifs");
        for (const auto& [n, m] : motifs_) cJSON_AddItemToArray(ms, motif_json(m));
        cJSON* ss = cJSON_AddArrayToObject(data, "statements");
        for (const MotifStatement& st : statements_) cJSON_AddItemToArray(ss, statement_json(st));
        cJSON* ts = cJSON_AddArrayToObject(data, "transitions");
        for (const auto& [k, t] : transitions_) cJSON_AddItemToArray(ts, transition_json(t));
        cJSON_AddItemToObject(data, "soundscape_motifs", strings(soundscape_motifs_));
        cJSON* sts = cJSON_AddObjectToObject(data, "states");
        for (const auto& [n, s] : states_) cJSON_AddStringToObject(sts, n.c_str(), s.c_str());
        cJSON* sms = cJSON_AddObjectToObject(data, "song_motifs");
        for (const auto& [song, ms2] : song_motifs_) cJSON_AddItemToObject(sms, song.c_str(), strings(ms2));
        return true;
    }
    if (verb == "soundscape.add_motif") {
        const std::string motif = sarg(a, "motif");
        if (motif.empty()) { err = "soundscape.add_motif needs a `motif`"; return false; }
        if (!motifs_.count(motif)) { err = "no motif named '" + motif + "'"; return false; }
        add_to_soundscape(motif);
        data = strings(soundscape_motifs_);
        return true;
    }
    if (verb == "soundscape.set_motif_transition") {
        const std::string from = sarg(a, "from"), to = sarg(a, "to");
        if (from.empty() || to.empty()) { err = "soundscape.set_motif_transition needs `from` and `to`"; return false; }
        TransitionInfo t;
        if (!transition(from, to, narg(a, "length", 0), t, err)) return false;
        data = transition_json(t);
        return true;
    }
    if (verb == "soundscape.set_motif_state") {
        const std::string motif = sarg(a, "motif"), state = sarg(a, "state");
        if (motif.empty() || state.empty()) { err = "soundscape.set_motif_state needs a `motif` and a `state`"; return false; }
        if (!motifs_.count(motif)) { err = "no motif named '" + motif + "'"; return false; }
        set_state(motif, state);
        data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "motif", motif.c_str());
        cJSON_AddStringToObject(data, "state", state.c_str());
        return true;
    }
    err = "unknown leitmotif verb '" + verb_in + "'";
    return false;
}

const std::vector<Leitmotif::VerbInfo>& Leitmotif::verbs() {
    static const std::vector<VerbInfo> v = {
        {"leitmotif.declare", "{name, notes: [{pitch|name, start, length, velocity}], key?, mode?, bpm?, beats_per_bar?, timbre?, kind?}",
         "declare (or redefine) a base motif: a reusable musical identity"},
        {"leitmotif.vary", "{name, op, as?, ...}", "make a derived motif: transpose (semitones|key), modal (mode), invert (axis?), retrograde, augment (factor), diminish (factor), displace (beats), fragment (take|every), reharmonize (progression), timbre (timbre)"},
        {"leitmotif.transform", "{name, op, as?, ...}", "synonym for leitmotif.vary"},
        {"leitmotif.attach", "{motif, song? | at?, key?, bpm?, timbre?, gain?}", "attach a motif to a song, or schedule a statement (at = seconds from now)"},
        {"leitmotif.transition", "{from, to, length?}", "measure two motifs' closeness and generate a transition motif (common tones, voice-leading, neo-Riemannian distance, metric alignment)"},
        {"leitmotif.list", "{motif?}", "one motif, or every motif, with notes and provenance"},
        {"leitmotif.status", "{}", "motifs, statements, transitions, the soundscape's motifs, states and song attachments"},
        {"soundscape.add_motif", "{motif}", "add a motif to the soundscape (the listener moves among them)"},
        {"soundscape.set_motif_transition", "{from, to, length?}", "define the transition between two motifs of the soundscape"},
        {"soundscape.set_motif_state", "{motif, state}", "a motif's state in the soundscape (e.g. dominant | latent | active)"},
    };
    return v;
}

} // namespace vls
