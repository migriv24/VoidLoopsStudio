/* motif_db.cpp — the project database layer (see motif_db.hpp). */
#include "motif_db.hpp"

#include "voidmaiz/embed.hpp"

#include "cJSON.h"

#include <cstdio>
#include <string>

namespace vls {
namespace {

std::string num(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.9g", v);
    return b;
}

/* One whitespace-free token: a string field's value via `set`. */
bool token_ok(const std::string& s) {
    return !s.empty() && s.find_first_of(" \t\r\n") == std::string::npos;
}

/* Complex fields (JSON arrays/objects with quotes and colons) are stored as a
 * HEX string — the dispatcher's `set` escapes `"` and `:`, so a compact JSON
 * blob never survives verbatim. Hex uses only 0-9a-f, which does. */
std::string hex_encode(const std::string& s) {
    static const char* h = "0123456789abcdef";
    std::string o;
    o.reserve(s.size() * 2);
    for (unsigned char c : s) {
        o += h[c >> 4];
        o += h[c & 15];
    }
    return o;
}
std::string hex_decode(const std::string& s, bool& ok) {
    ok = true;
    std::string o;
    if (s.size() % 2) { ok = false; return o; }
    auto v = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); i += 2) {
        const int hi = v(s[i]), lo = v(s[i + 1]);
        if (hi < 0 || lo < 0) { ok = false; return o; }
        o += (char)((hi << 4) | lo);
    }
    return o;
}

const cJSON* get(const cJSON* o, const char* k) {
    return o && cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr;
}
std::string sval(const cJSON* o, const char* k, const std::string& d = "") {
    const cJSON* v = get(o, k);
    return v && cJSON_IsString(v) && v->valuestring ? v->valuestring : d;
}
double nval(const cJSON* o, const char* k, double d) {
    const cJSON* v = get(o, k);
    return v && cJSON_IsNumber(v) ? v->valuedouble : d;
}

/* A stored complex field: a hex-encoded JSON string. Returns a parsed, owned
 * cJSON value (caller deletes), or null when the field is absent. */
cJSON* parse_field(const cJSON* c, const char* k) {
    const cJSON* v = get(c, k);
    if (!v || !cJSON_IsString(v) || !v->valuestring) return nullptr;
    bool ok = false;
    const std::string json = hex_decode(v->valuestring, ok);
    if (!ok) return nullptr;
    return cJSON_Parse(json.c_str());
}

std::string notes_json(const std::vector<DbNote>& ns) {
    cJSON* a = cJSON_CreateArray();
    for (const DbNote& n : ns) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "pitch", n.pitch);
        cJSON_AddNumberToObject(x, "start", n.start);
        cJSON_AddNumberToObject(x, "length", n.length);
        cJSON_AddNumberToObject(x, "velocity", n.velocity);
        cJSON_AddItemToArray(a, x);
    }
    char* t = cJSON_PrintUnformatted(a);
    std::string s = t ? t : "[]";
    cJSON_free(t);
    cJSON_Delete(a);
    return s;
}

std::vector<DbNote> parse_notes(const cJSON* c) {
    std::vector<DbNote> out;
    cJSON* arr = parse_field(c, "notes");
    if (arr && cJSON_IsArray(arr)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, arr) {
            DbNote n;
            n.pitch = (int)nval(x, "pitch", 60);
            n.start = nval(x, "start", 0);
            n.length = nval(x, "length", 1);
            n.velocity = (int)nval(x, "velocity", 100);
            out.push_back(n);
        }
    }
    if (arr) cJSON_Delete(arr);
    return out;
}

std::vector<std::string> parse_strings_field(const cJSON* c, const char* k) {
    std::vector<std::string> out;
    cJSON* arr = parse_field(c, k);
    if (arr && cJSON_IsArray(arr)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, arr) if (cJSON_IsString(x)) out.push_back(x->valuestring);
    }
    if (arr) cJSON_Delete(arr);
    return out;
}

std::vector<std::pair<std::string, std::string>> parse_transitions_field(const cJSON* c) {
    std::vector<std::pair<std::string, std::string>> out;
    cJSON* arr = parse_field(c, "transitions");
    if (arr && cJSON_IsArray(arr)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, arr) out.push_back({sval(x, "from"), sval(x, "to")});
    }
    if (arr) cJSON_Delete(arr);
    return out;
}

std::map<std::string, std::string> parse_states_field(const cJSON* c) {
    std::map<std::string, std::string> out;
    cJSON* obj = parse_field(c, "states");
    if (obj && cJSON_IsObject(obj)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, obj) if (x->string && cJSON_IsString(x)) out[x->string] = x->valuestring;
    }
    if (obj) cJSON_Delete(obj);
    return out;
}

std::string json_of(cJSON* j) {
    char* t = cJSON_PrintUnformatted(j);
    std::string s = t ? t : "{}";
    cJSON_free(t);
    return s;
}

} // namespace

std::string motif_rune_name(const std::string& m) {
    std::string r;
    for (char c : m) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
            r += c;
        else
            r += '-';
    }
    return r.empty() ? "motif" : r;
}

std::string motif_json(const DbMotif& m) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", m.name.c_str());
    if (!m.base.empty()) cJSON_AddStringToObject(j, "base", m.base.c_str());
    cJSON_AddStringToObject(j, "kind", m.kind.c_str());
    cJSON_AddStringToObject(j, "key", m.key().c_str());
    cJSON_AddNumberToObject(j, "bpm", m.bpm);
    cJSON_AddNumberToObject(j, "beats_per_bar", m.beats_per_bar);
    cJSON_AddStringToObject(j, "timbre", m.timbre.c_str());
    cJSON* tr = cJSON_AddArrayToObject(j, "transforms");
    for (const std::string& t : m.transforms) cJSON_AddItemToArray(tr, cJSON_CreateString(t.c_str()));
    cJSON* ns = cJSON_AddArrayToObject(j, "notes");
    for (const DbNote& n : m.notes) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddNumberToObject(x, "pitch", n.pitch);
        cJSON_AddNumberToObject(x, "start", n.start);
        cJSON_AddNumberToObject(x, "length", n.length);
        cJSON_AddNumberToObject(x, "velocity", n.velocity);
        cJSON_AddItemToArray(ns, x);
    }
    char* t = cJSON_PrintUnformatted(j);
    std::string s = t ? t : "{}";
    cJSON_free(t);
    cJSON_Delete(j);
    return s;
}

bool motif_from_json(const std::string& text, DbMotif& out, std::string& err) {
    cJSON* j = cJSON_Parse(text.c_str());
    if (!j || !cJSON_IsObject(j)) {
        if (j) cJSON_Delete(j);
        err = "not a JSON object";
        return false;
    }
    out = DbMotif{};
    out.name = sval(j, "name");
    out.base = sval(j, "base");
    out.kind = sval(j, "kind", "melodic");
    const std::string key = sval(j, "key", "C major");
    const size_t sp = key.find(' ');
    out.tonic = sp == std::string::npos ? key : key.substr(0, sp);
    out.mode = sp == std::string::npos ? "major" : key.substr(sp + 1);
    out.bpm = nval(j, "bpm", 120);
    out.beats_per_bar = (int)nval(j, "beats_per_bar", 4);
    out.timbre = sval(j, "timbre", "triangle");
    const cJSON* tr = get(j, "transforms");
    if (tr && cJSON_IsArray(tr)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, tr) if (cJSON_IsString(x)) out.transforms.push_back(x->valuestring);
    }
    const cJSON* ns = get(j, "notes");
    if (ns && cJSON_IsArray(ns)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, ns) {
            DbNote n;
            n.pitch = (int)nval(x, "pitch", 60);
            n.start = nval(x, "start", 0);
            n.length = nval(x, "length", 1);
            n.velocity = (int)nval(x, "velocity", 100);
            out.notes.push_back(n);
        }
    }
    cJSON_Delete(j);
    if (out.name.empty()) { err = "a motif needs a `name`"; return false; }
    return true;
}

std::string soundscape_json(const DbSoundscape& s) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", s.name.c_str());
    cJSON* ms = cJSON_AddArrayToObject(j, "motifs");
    for (const std::string& m : s.motifs) cJSON_AddItemToArray(ms, cJSON_CreateString(m.c_str()));
    cJSON* ts = cJSON_AddArrayToObject(j, "transitions");
    for (const auto& [from, to] : s.transitions) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "from", from.c_str());
        cJSON_AddStringToObject(x, "to", to.c_str());
        cJSON_AddItemToArray(ts, x);
    }
    cJSON* st = cJSON_AddObjectToObject(j, "states");
    for (const auto& [m, stt] : s.states) cJSON_AddStringToObject(st, m.c_str(), stt.c_str());
    cJSON* rs = cJSON_AddArrayToObject(j, "rules");
    for (const std::string& r : s.rules) cJSON_AddItemToArray(rs, cJSON_CreateString(r.c_str()));
    cJSON_AddBoolToObject(j, "shared", s.shared);
    char* t = cJSON_PrintUnformatted(j);
    std::string out = t ? t : "{}";
    cJSON_free(t);
    cJSON_Delete(j);
    return out;
}

bool soundscape_from_json(const std::string& text, DbSoundscape& out, std::string& err) {
    cJSON* j = cJSON_Parse(text.c_str());
    if (!j || !cJSON_IsObject(j)) {
        if (j) cJSON_Delete(j);
        err = "not a JSON object";
        return false;
    }
    out = DbSoundscape{};
    out.name = sval(j, "name", "main");
    const cJSON* ms = get(j, "motifs");
    if (ms && cJSON_IsArray(ms)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, ms) if (cJSON_IsString(x)) out.motifs.push_back(x->valuestring);
    }
    const cJSON* ts = get(j, "transitions");
    if (ts && cJSON_IsArray(ts)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, ts) out.transitions.push_back({sval(x, "from"), sval(x, "to")});
    }
    const cJSON* st = get(j, "states");
    if (st && cJSON_IsObject(st)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, st) if (x->string && cJSON_IsString(x)) out.states[x->string] = x->valuestring;
    }
    const cJSON* rs = get(j, "rules");
    if (rs && cJSON_IsArray(rs)) {
        const cJSON* x = nullptr;
        cJSON_ArrayForEach(x, rs) if (cJSON_IsString(x)) out.rules.push_back(x->valuestring);
    }
    const cJSON* sh = get(j, "shared");
    out.shared = sh && (cJSON_IsTrue(sh) || (cJSON_IsNumber(sh) && sh->valuedouble != 0) ||
                        (cJSON_IsString(sh) && sh->valuestring && std::string(sh->valuestring) == "true"));
    cJSON_Delete(j);
    return true;
}

bool save_motif(maiz::Core& core, const DbMotif& m, std::string& err) {
    if (m.name.empty() || !token_ok(m.name)) { err = "a motif needs a name without spaces"; return false; }
    if (m.notes.empty()) { err = "a motif needs at least one note"; return false; }
    const std::string rn = motif_rune_name(m.name);
    core.dispatch("rm " + rn);   // replace in place when it exists
    if (!core.dispatch("rune new motif " + rn).ok) { err = "cannot create the motif rune '" + rn + "'"; return false; }
    auto set = [&](const std::string& cmd) { core.dispatch(cmd); };
    set("set " + rn + " name " + m.name);
    if (!m.base.empty() && token_ok(m.base)) set("set " + rn + " base " + m.base);
    set("set " + rn + " kind " + m.kind);
    set("set " + rn + " tonic " + m.tonic);
    set("set " + rn + " mode " + m.mode);
    set("set " + rn + " timbre " + m.timbre);
    set("setjson " + rn + " bpm " + num(m.bpm));
    set("setjson " + rn + " beats_per_bar " + std::to_string(m.beats_per_bar));
    set("set " + rn + " notes " + hex_encode(notes_json(m.notes)));
    cJSON* tr = cJSON_CreateArray();
    for (const std::string& t : m.transforms) cJSON_AddItemToArray(tr, cJSON_CreateString(t.c_str()));
    set("set " + rn + " transforms " + hex_encode(json_of(tr)));
    cJSON_Delete(tr);
    set("tag " + rn + " +motif +kind:" + m.kind);
    return true;
}

bool load_motifs(maiz::Core& core, std::vector<DbMotif>& out, std::string& err) {
    out.clear();
    cJSON* root = cJSON_Parse(core.export_state().c_str());
    if (!root) { err = "cannot parse the project state"; return false; }
    const cJSON* mantles = get(root, "mantles");
    if (mantles && cJSON_IsArray(mantles)) {
        const cJSON* m = nullptr;
        cJSON_ArrayForEach(m, mantles) {
            const cJSON* runes = get(m, "runes");
            if (!runes || !cJSON_IsArray(runes)) continue;
            const cJSON* r = nullptr;
            cJSON_ArrayForEach(r, runes) {
                if (sval(r, "glyph") != "motif") continue;
                const cJSON* c = get(r, "content");
                const cJSON* spirit = get(r, "spirit");
                DbMotif d;
                d.name = sval(c, "name", sval(spirit, "name"));
                d.base = sval(c, "base");
                d.kind = sval(c, "kind", "melodic");
                d.tonic = sval(c, "tonic", "C");
                d.mode = sval(c, "mode", "major");
                d.bpm = nval(c, "bpm", 120);
                d.beats_per_bar = (int)nval(c, "beats_per_bar", 4);
                d.timbre = sval(c, "timbre", "triangle");
                d.transforms = parse_strings_field(c, "transforms");
                d.notes = parse_notes(c);
                out.push_back(d);
            }
        }
    }
    cJSON_Delete(root);
    return true;
}

bool save_soundscape(maiz::Core& core, const DbSoundscape& s, std::string& err) {
    const std::string rn = "soundscape_" + motif_rune_name(s.name);
    core.dispatch("rm " + rn);
    if (!core.dispatch("rune new soundscape " + rn).ok) { err = "cannot create the soundscape rune"; return false; }
    auto set = [&](const std::string& cmd) { core.dispatch(cmd); };
    set("set " + rn + " name " + (token_ok(s.name) ? s.name : "main"));
    cJSON* ms = cJSON_CreateArray();
    for (const std::string& m : s.motifs) cJSON_AddItemToArray(ms, cJSON_CreateString(m.c_str()));
    set("set " + rn + " motifs " + hex_encode(json_of(ms)));
    cJSON_Delete(ms);
    cJSON* ts = cJSON_CreateArray();
    for (const auto& [from, to] : s.transitions) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "from", from.c_str());
        cJSON_AddStringToObject(x, "to", to.c_str());
        cJSON_AddItemToArray(ts, x);
    }
    set("set " + rn + " transitions " + hex_encode(json_of(ts)));
    cJSON_Delete(ts);
    cJSON* st = cJSON_CreateObject();
    for (const auto& [m, stt] : s.states) cJSON_AddStringToObject(st, m.c_str(), stt.c_str());
    set("set " + rn + " states " + hex_encode(json_of(st)));
    cJSON_Delete(st);
    cJSON* rs = cJSON_CreateArray();
    for (const std::string& r : s.rules) cJSON_AddItemToArray(rs, cJSON_CreateString(r.c_str()));
    set("set " + rn + " rules " + hex_encode(json_of(rs)));
    cJSON_Delete(rs);
    set("set " + rn + " shared " + (s.shared ? "true" : "false"));
    set("tag " + rn + " +soundscape");
    return true;
}

bool load_soundscape(maiz::Core& core, DbSoundscape& out, std::string& err) {
    cJSON* root = cJSON_Parse(core.export_state().c_str());
    if (!root) { err = "cannot parse the project state"; return false; }
    out = DbSoundscape{};
    const cJSON* mantles = get(root, "mantles");
    if (mantles && cJSON_IsArray(mantles)) {
        const cJSON* m = nullptr;
        cJSON_ArrayForEach(m, mantles) {
            const cJSON* runes = get(m, "runes");
            if (!runes || !cJSON_IsArray(runes)) continue;
            const cJSON* r = nullptr;
            cJSON_ArrayForEach(r, runes) {
                if (sval(r, "glyph") != "soundscape") continue;
                const cJSON* c = get(r, "content");
                out.name = sval(c, "name", "main");
                out.motifs = parse_strings_field(c, "motifs");
                out.transitions = parse_transitions_field(c);
                out.states = parse_states_field(c);
                out.rules = parse_strings_field(c, "rules");
                out.shared = sval(c, "shared") == "true";
                cJSON_Delete(root);
                return true;
            }
        }
    }
    cJSON_Delete(root);
    return true;   // no soundscape yet: the default
}

} // namespace vls
