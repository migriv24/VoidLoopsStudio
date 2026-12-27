/* native/src/compile.cpp — see compile.hpp. Mirrors voidloops/render.py. */
#include "compile.hpp"

#include "glyphs.hpp"

#include "cJSON.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace vls {
namespace {

struct Fail : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const cJSON* get(const cJSON* o, const char* k) {
    return o && cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr;
}

std::string str_of(const cJSON* v) {
    if (!v) return "";
    if (cJSON_IsString(v) && v->valuestring) return v->valuestring;
    if (cJSON_IsNumber(v)) {
        char b[64];
        std::snprintf(b, sizeof b, "%g", v->valuedouble);
        return b;
    }
    return "";
}

/* render.py _float: a number, or 0 for anything that is not one */
double as_float(const cJSON* v) {
    if (!v) return 0;
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v) ? 1 : 0;
    if (cJSON_IsString(v) && v->valuestring) {
        char* e = nullptr;
        double d = std::strtod(v->valuestring, &e);
        if (e && e != v->valuestring && *e == '\0') return d;
    }
    return 0;
}
/* render.py _int: int(v), else 0 (int("2.5") fails in Python too) */
long as_int(const cJSON* v) {
    if (!v) return 0;
    if (cJSON_IsNumber(v)) return (long)v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring) {
        char* e = nullptr;
        long d = std::strtol(v->valuestring, &e, 10);
        if (e && e != v->valuestring && *e == '\0') return d;
    }
    return 0;
}
/* render.py _num_or: unset ("" / null) → default */
double num_or(const cJSON* v, double d) {
    if (!v || cJSON_IsNull(v)) return d;
    if (cJSON_IsString(v) && (!v->valuestring || !*v->valuestring)) return d;
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v)) {
        char* e = nullptr;
        double x = std::strtod(v->valuestring, &e);
        if (e != v->valuestring) return x;
    }
    return d;
}

struct Node {
    std::string name, kind;
    cJSON* content = nullptr;   // owned copy; params overwrite fields in it
    std::vector<std::string> tags;
};

struct Wire {
    std::string from, to, src_port, dst_port, signal;
};

struct NoteV {
    long pitch, start, length, velocity;
};

struct Compiler {
    std::map<std::string, Node> nodes;
    std::vector<Wire> wires;
    std::map<std::string, std::vector<NoteV>> notes;   // by holding node
    std::map<std::string, std::vector<std::string>> inflows;
    std::map<std::pair<std::string, std::string>, std::string> ctrl_in;
    long ppqn = 96, bpb = 4, unit = 4;
    double bpm = 120;
    std::string fx_rules;

    ~Compiler() {
        for (auto& [n, node] : nodes) cJSON_Delete(node.content);
    }

    double secs(long ticks) const { return (double)ticks / ppqn * 60.0 / bpm; }
    const cJSON* field(const std::string& node, const char* k) const { return get(nodes.at(node).content, k); }

    // ── the control graph (render.py _eval_control / _control_expr) ────────
    double eval(const std::string& node, std::set<std::string> seen = {}) {
        if (seen.count(node)) throw Fail("control cycle through '" + node + "'");
        seen.insert(node);
        const Node& n = nodes.at(node);
        auto inlet = [&](const char* name, double dflt) {
            auto it = ctrl_in.find({node, name});
            return it == ctrl_in.end() ? dflt : eval(it->second, seen);
        };
        const cJSON* c = n.content;
        if (n.kind == "value") return as_float(get(c, "value"));
        if (n.kind == "world-in") return as_float(get(c, "default"));
        if (n.kind == "time-of-day") {
            const cJSON* ov = get(c, "override");
            if (ov && !str_of(ov).empty()) return as_float(ov);
            std::time_t t = std::time(nullptr);
            std::tm lt{};
#ifdef _WIN32
            localtime_s(&lt, &t);
#else
            localtime_r(&t, &lt);
#endif
            return lt.tm_hour + lt.tm_min / 60.0 + lt.tm_sec / 3600.0;
        }
        if (n.kind == "math") {
            const std::string op = str_of(get(c, "op")).empty() ? "add" : str_of(get(c, "op"));
            double a = inlet("a", as_float(get(c, "a"))), b = inlet("b", as_float(get(c, "b")));
            if (op == "sub") return a - b;
            if (op == "mul") return a * b;
            if (op == "div") return b != 0 ? a / b : 0.0;
            if (op == "min") return std::min(a, b);
            if (op == "max") return std::max(a, b);
            if (op == "pow") return std::pow(a, b);
            if (op == "mod") return b != 0 ? a - b * std::floor(a / b) : 0.0;
            return a + b;
        }
        if (n.kind == "compare") {
            const std::string op = str_of(get(c, "op")).empty() ? "gt" : str_of(get(c, "op"));
            double a = inlet("a", as_float(get(c, "a"))), b = inlet("b", as_float(get(c, "b")));
            bool r = op == "lt" ? a < b : op == "le" ? a <= b : op == "ge" ? a >= b
                   : op == "eq" ? a == b : op == "ne" ? a != b : a > b;
            return r ? 1.0 : 0.0;
        }
        if (n.kind == "map") {
            double x = inlet("in", 0.0);
            double i0 = as_float(get(c, "in_min")), i1 = as_float(get(c, "in_max"));
            double o0 = as_float(get(c, "out_min")), o1 = as_float(get(c, "out_max"));
            double t = i1 == i0 ? 0.0 : std::clamp((x - i0) / (i1 - i0), 0.0, 1.0);
            return o0 + t * (o1 - o0);
        }
        throw Fail("'" + node + "' (" + n.kind + ") is not a control source");
    }

    static std::string world_name(const std::string& node, const cJSON* c) {
        std::string s = str_of(get(c, "name"));
        return s.empty() ? node : s;
    }

    cJSON* expr(const std::string& node, bool& live, std::set<std::string> seen = {}) {
        if (seen.count(node)) throw Fail("control cycle through '" + node + "'");
        seen.insert(node);
        const Node& n = nodes.at(node);
        const cJSON* c = n.content;
        cJSON* e = cJSON_CreateObject();
        auto inlet = [&](const char* name, double dflt) -> cJSON* {
            auto it = ctrl_in.find({node, name});
            if (it != ctrl_in.end()) return expr(it->second, live, seen);
            cJSON* k = cJSON_CreateObject();
            cJSON_AddStringToObject(k, "op", "const");
            cJSON_AddNumberToObject(k, "value", dflt);
            return k;
        };
        if (n.kind == "value") {
            cJSON_AddStringToObject(e, "op", "const");
            cJSON_AddNumberToObject(e, "value", as_float(get(c, "value")));
        } else if (n.kind == "world-in") {
            live = true;
            cJSON_AddStringToObject(e, "op", "world");
            cJSON_AddStringToObject(e, "name", world_name(node, c).c_str());
            cJSON_AddNumberToObject(e, "default", as_float(get(c, "default")));
            cJSON_AddNumberToObject(e, "min", num_or(get(c, "min"), 0));
            cJSON_AddNumberToObject(e, "max", num_or(get(c, "max"), 1));
            cJSON_AddNumberToObject(e, "smooth", num_or(get(c, "smooth"), 0.05));
        } else if (n.kind == "time-of-day") {
            cJSON_AddStringToObject(e, "op", "time-of-day");
            const cJSON* ov = get(c, "override");
            if (ov && !str_of(ov).empty()) cJSON_AddNumberToObject(e, "override", as_float(ov));
            else { cJSON_AddNullToObject(e, "override"); live = true; }
        } else if (n.kind == "math" || n.kind == "compare") {
            cJSON_AddStringToObject(e, "op", n.kind.c_str());
            std::string fn = str_of(get(c, "op"));
            if (fn.empty()) fn = n.kind == "math" ? "add" : "gt";
            cJSON_AddStringToObject(e, "fn", fn.c_str());
            cJSON_AddItemToObject(e, "a", inlet("a", as_float(get(c, "a"))));
            cJSON_AddItemToObject(e, "b", inlet("b", as_float(get(c, "b"))));
        } else if (n.kind == "map") {
            cJSON_AddStringToObject(e, "op", "map");
            cJSON_AddItemToObject(e, "in", inlet("in", 0.0));
            for (const char* k : {"in_min", "in_max", "out_min", "out_max"})
                cJSON_AddNumberToObject(e, k, as_float(get(c, k)));
        } else {
            cJSON_Delete(e);
            throw Fail("'" + node + "' (" + n.kind + ") is not a control source");
        }
        return e;
    }

    // ── events (render.py _expand_sequence / _resolve_events) ──────────────
    std::vector<NoteV> expand(std::vector<NoteV> ns, const cJSON* c, long window) {
        if (ns.empty()) return ns;
        long length = as_int(get(c, "length"));
        if (!length)
            for (const NoteV& n : ns) length = std::max(length, n.start + std::max(n.length, 0L));
        long offset = as_int(get(c, "offset"));
        long repeat = as_int(get(c, "repeat"));
        if (repeat <= 0) {
            if (window && length) {
                long need = window - offset;
                repeat = std::max((need + length - 1) / length, 1L);   // Python's -(-a // b)
                if (need <= 0) repeat = 1;
            } else {
                repeat = 1;
            }
        }
        std::vector<NoteV> out;
        for (long k = 0; k < repeat; ++k) {
            long base = offset + k * length;
            for (const NoteV& n : ns) {
                NoteV m = n;
                m.start = n.start + base;
                if (window && m.start >= window) continue;
                out.push_back(m);
            }
        }
        return out;
    }

    bool is_event_kind(const std::string& k) const {
        return k == "sequencer" || k == "sequence" || k == "midi" || k == "midi-in" || k == "event-in";
    }

    std::vector<NoteV> events(const std::string& node, long window, std::set<std::string> seen = {}) {
        if (seen.count(node)) throw Fail("event cycle through '" + node + "'");
        seen.insert(node);
        const Node& n = nodes.at(node);
        if (n.kind == "midi-in")
            throw Fail("'" + node + "' is a midi-in: the native compile has no MIDI-file reader yet "
                       "(the Python reference plays it)");
        auto own = notes.count(node) ? notes[node] : std::vector<NoteV>{};
        if (n.kind == "sequencer") return expand(own, n.content, window);
        if (n.kind == "sequence" || n.kind == "midi") {
            for (const std::string& src : inflows[node])
                if (is_event_kind(nodes.at(src).kind)) {
                    auto sub = events(src, 0, seen);
                    own.insert(own.end(), sub.begin(), sub.end());
                }
            std::stable_sort(own.begin(), own.end(), [](const NoteV& a, const NoteV& b) {
                return a.start != b.start ? a.start < b.start : a.pitch < b.pitch;
            });
            own = expand(own, n.content, window);
            long t = as_int(get(n.content, "transpose"));
            if (t)
                for (NoteV& x : own) x.pitch += t;
            return own;
        }
        return {};
    }

    void pull(const std::string& sink, std::vector<std::string> route,
              std::vector<std::pair<std::string, std::vector<std::string>>>& found) {
        route.insert(route.begin(), sink);
        for (const std::string& src : inflows[sink]) {
            const std::string& kind = nodes.at(src).kind;
            const std::string cat = glyph_category(kind);
            if (cat == "generator" || (cat == "input" && (kind == "sample-in" || kind == "bus-in"))) {
                std::vector<std::string> r = route;
                r.insert(r.begin(), src);
                found.push_back({src, r});
            } else if (cat == "combine" || cat == "transform") {
                pull(src, route, found);
            }
        }
    }

    cJSON* note_json(const NoteV& n) const {
        cJSON* j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "pitch", (double)n.pitch);
        cJSON_AddNumberToObject(j, "start", (double)n.start);
        cJSON_AddNumberToObject(j, "length", (double)n.length);
        cJSON_AddNumberToObject(j, "velocity", (double)n.velocity);
        cJSON_AddNumberToObject(j, "start_s", secs(n.start));
        cJSON_AddNumberToObject(j, "length_s", secs(n.length));
        return j;
    }

    cJSON* with_name(const std::string& node) const {   // {"name": node, **content}
        cJSON* j = cJSON_Duplicate(nodes.at(node).content, 1);
        cJSON_DeleteItemFromObjectCaseSensitive(j, "name");
        cJSON_AddStringToObject(j, "name", node.c_str());
        return j;
    }

    /* The processor graph — render.py `_graph`, the same rules: every route node
     * once, every hop once; tag rules inserted after the tagged node (before it,
     * for an output). */
    cJSON* graph(const std::vector<std::vector<std::string>>& routes, const cJSON* rules) {
        std::map<std::string, cJSON*> gnodes;
        std::vector<std::tuple<std::string, std::string, std::string>> edges;
        auto add_node = [&](const std::string& name) {
            if (gnodes.count(name)) return;
            const Node& n = nodes.at(name);
            cJSON* j = cJSON_CreateObject();
            cJSON_AddStringToObject(j, "id", name.c_str());
            cJSON* params = cJSON_Duplicate(n.content, 1);
            cJSON_DeleteItemFromObjectCaseSensitive(params, "pos");
            std::string kind = n.kind;
            const std::string cat = glyph_category(n.kind);
            if (cat == "generator" || n.kind == "sample-in") {
                cJSON_Delete(params);
                params = cJSON_CreateObject();
            } else if (n.kind == "bus-in") {
                kind = "input";
                cJSON_Delete(params);
                params = cJSON_CreateObject();
            } else if (n.kind == "effect") {
                kind = str_of(get(n.content, "type"));
                if (kind.empty()) kind = "gain";
            } else if (n.kind == "mix" || n.kind == "output") {
                cJSON* g = cJSON_CreateObject();
                const cJSON* gv = get(n.content, "gain");
                cJSON_AddItemToObject(g, "gain", gv ? cJSON_Duplicate(gv, 1) : cJSON_CreateNull());
                cJSON_Delete(params);
                params = g;
            }
            cJSON_AddStringToObject(j, "kind", kind.c_str());
            cJSON_AddItemToObject(j, "params", params);
            gnodes[name] = j;
        };
        auto has_edge = [&](const std::string& a, const std::string& b, const std::string& port) {
            for (auto& e : edges)
                if (std::get<0>(e) == a && std::get<1>(e) == b && std::get<2>(e) == port) return true;
            return false;
        };
        auto edge = [&](const std::string& a, const std::string& b, const std::string& port = "in") {
            if (!has_edge(a, b, port)) edges.emplace_back(a, b, port);
        };
        for (const auto& route : routes) {
            for (const std::string& r : route) add_node(r);
            for (size_t i = 1; i < route.size(); ++i) edge(route[i - 1], route[i]);
        }
        std::vector<std::string> names;
        for (const auto& [n, j] : gnodes) names.push_back(n);
        for (const std::string& name : names) {
            std::vector<std::string> chain;
            for (const std::string& t : nodes.at(name).tags) {
                int k = 0;
                const cJSON* rule = nullptr;
                cJSON_ArrayForEach(rule, rules) {
                    if (str_of(get(rule, "tag")) != t) continue;
                    const std::string rid = "fx:" + t + ":" + std::to_string(k++) + "@" + name;
                    cJSON* j = cJSON_CreateObject();
                    cJSON_AddStringToObject(j, "id", rid.c_str());
                    std::string type = str_of(get(rule, "type"));
                    cJSON_AddStringToObject(j, "kind", type.empty() ? "gain" : type.c_str());
                    cJSON* params = cJSON_Duplicate(rule, 1);
                    cJSON_DeleteItemFromObjectCaseSensitive(params, "tag");
                    cJSON_AddItemToObject(j, "params", params);
                    gnodes[rid] = j;
                    chain.push_back(rid);
                }
            }
            if (chain.empty()) continue;
            const bool before = nodes.at(name).kind == "output";
            std::vector<std::tuple<std::string, std::string, std::string>> ends, keep;
            for (auto& e : edges) ((before ? std::get<1>(e) : std::get<0>(e)) == name ? ends : keep).push_back(e);
            edges = keep;
            for (size_t i = 1; i < chain.size(); ++i) edge(chain[i - 1], chain[i]);
            if (before) {
                for (auto& e : ends) edge(std::get<0>(e), chain.front());
                edge(chain.back(), name);
            } else {
                edge(name, chain.front());
                for (auto& e : ends) edge(chain.back(), std::get<1>(e), std::get<2>(e));
            }
        }
        std::sort(edges.begin(), edges.end());
        cJSON* g = cJSON_CreateObject();
        cJSON* ns = cJSON_AddArrayToObject(g, "nodes");
        for (auto& [n, j] : gnodes) cJSON_AddItemToArray(ns, j);
        cJSON* es = cJSON_AddArrayToObject(g, "edges");
        for (auto& [a, b, port] : edges) {
            cJSON* e = cJSON_CreateObject();
            cJSON_AddStringToObject(e, "from", a.c_str());
            cJSON_AddStringToObject(e, "to", b.c_str());
            if (port != "in") cJSON_AddStringToObject(e, "port", port.c_str());
            cJSON_AddItemToArray(es, e);
        }
        return g;
    }

    std::string build() {
        // Python's `_apply_params` happens after the live bindings are taken
        cJSON* bindings = cJSON_CreateArray();
        for (const auto& [key, src] : ctrl_in) {
            const auto& [dst, port] = key;
            if (port.rfind("p:", 0) != 0) continue;
            bool live = false;
            cJSON* e = expr(src, live);
            if (!live) { cJSON_Delete(e); continue; }
            cJSON* b = cJSON_CreateObject();
            cJSON_AddStringToObject(b, "node", dst.c_str());
            cJSON_AddStringToObject(b, "field", port.substr(2).c_str());
            cJSON_AddItemToObject(b, "expr", e);
            cJSON_AddItemToArray(bindings, b);
        }
        cJSON* controls = cJSON_CreateArray();
        std::set<std::string> seen_ctl;
        for (const auto& [name, n] : nodes) {
            if (n.kind != "world-in") continue;
            const std::string cn = world_name(name, n.content);
            if (!seen_ctl.insert(cn).second) continue;
            cJSON* c = cJSON_CreateObject();
            cJSON_AddStringToObject(c, "name", cn.c_str());
            cJSON_AddNumberToObject(c, "default", as_float(get(n.content, "default")));
            cJSON_AddNumberToObject(c, "min", num_or(get(n.content, "min"), 0));
            cJSON_AddNumberToObject(c, "max", num_or(get(n.content, "max"), 1));
            cJSON_AddNumberToObject(c, "smooth", num_or(get(n.content, "smooth"), 0.05));
            cJSON_AddItemToArray(controls, c);
        }
        // apply params: each p:<field> wire overrides that field with the folded graph
        std::vector<std::tuple<std::string, std::string, double>> sets;
        for (const auto& [key, src] : ctrl_in)
            if (key.second.rfind("p:", 0) == 0) sets.emplace_back(key.first, key.second.substr(2), eval(src));
        for (auto& [dst, f, v] : sets) {
            cJSON* c = nodes.at(dst).content;
            cJSON_DeleteItemFromObjectCaseSensitive(c, f.c_str());
            cJSON_AddNumberToObject(c, f.c_str(), v);
        }

        std::vector<std::string> outputs;
        for (const auto& [name, n] : nodes)
            if (n.kind == "output") outputs.push_back(name);
        long duration = 0;
        for (const std::string& o : outputs) duration = std::max(duration, as_int(field(o, "duration")));

        cJSON* rules = fx_rules.empty() ? nullptr : cJSON_Parse(fx_rules.c_str());
        cJSON* voices = cJSON_CreateArray();
        std::vector<std::pair<std::string, cJSON*>> sorted;
        std::vector<std::vector<std::string>> routes;
        for (const std::string& out : outputs) {
            std::vector<std::pair<std::string, std::vector<std::string>>> found;
            pull(out, {}, found);
            for (auto& [gen, route] : found) {
                if (nodes.at(gen).kind == "bus-in") {   // a bus's entry: in the graph, not a voice
                    routes.push_back(route);
                    continue;
                }
                std::string seq, clk, sample;
                for (const std::string& s : inflows[gen])
                    if (is_event_kind(nodes.at(s).kind)) { seq = s; break; }
                if (!seq.empty())
                    for (const std::string& c : inflows[seq])
                        if (nodes.at(c).kind == "clock") { clk = c; break; }
                for (const std::string& s : inflows[gen])
                    if (nodes.at(s).kind == "sample-in") { sample = s; break; }
                if (sample.empty() && nodes.at(gen).kind == "sample-in") sample = gen;

                cJSON* v = cJSON_CreateObject();
                cJSON_AddStringToObject(v, "generator", gen.c_str());
                cJSON_AddStringToObject(v, "kind", nodes.at(gen).kind.c_str());
                cJSON_AddItemToObject(v, "content", cJSON_Duplicate(nodes.at(gen).content, 1));
                cJSON_AddItemToObject(v, "sequencer", seq.empty() ? cJSON_CreateNull() : with_name(seq));
                cJSON_AddItemToObject(v, "clock", clk.empty() ? cJSON_CreateNull() : with_name(clk));
                cJSON_AddItemToObject(v, "sample", sample.empty() ? cJSON_CreateNull() : with_name(sample));

                cJSON* fx = cJSON_AddArrayToObject(v, "effects");
                for (const std::string& r : route) {
                    const std::string& k = nodes.at(r).kind;
                    if (glyph_category(k) == "transform") {
                        cJSON* e = cJSON_Duplicate(nodes.at(r).content, 1);
                        cJSON_DeleteItemFromObjectCaseSensitive(e, "name");
                        cJSON_DeleteItemFromObjectCaseSensitive(e, "kind");
                        cJSON_AddStringToObject(e, "name", r.c_str());
                        cJSON_AddStringToObject(e, "kind", k.c_str());
                        cJSON_AddItemToArray(fx, e);
                    } else if (k == "mix") {
                        cJSON* e = cJSON_CreateObject();
                        cJSON_AddStringToObject(e, "name", r.c_str());
                        cJSON_AddStringToObject(e, "kind", "mix");
                        cJSON_AddStringToObject(e, "type", "gain");
                        const cJSON* g = field(r, "gain");
                        cJSON_AddItemToObject(e, "amount", g ? cJSON_Duplicate(g, 1) : cJSON_CreateNull());
                        cJSON_AddItemToArray(fx, e);
                    }
                }
                // tag-routed FX: a rule lands on every voice whose generator or route carries the tag
                std::set<std::string> vtags;
                for (const std::string& r : route)
                    for (const std::string& t : nodes.at(r).tags) vtags.insert(t);
                const cJSON* rule = nullptr;
                cJSON_ArrayForEach(rule, rules) {
                    const std::string tag = str_of(get(rule, "tag"));
                    if (tag.empty() || !vtags.count(tag)) continue;
                    cJSON* e = cJSON_Duplicate(rule, 1);
                    cJSON_DeleteItemFromObjectCaseSensitive(e, "tag");
                    cJSON_AddStringToObject(e, "name", ("fx:" + tag).c_str());
                    cJSON_AddStringToObject(e, "kind", "effect");
                    cJSON_AddItemToArray(fx, e);
                }

                cJSON* ns = cJSON_AddArrayToObject(v, "notes");
                if (!seq.empty())
                    for (const NoteV& n : events(seq, duration)) cJSON_AddItemToArray(ns, note_json(n));
                cJSON* rj = cJSON_AddArrayToObject(v, "route");
                for (const std::string& r : route) cJSON_AddItemToArray(rj, cJSON_CreateString(r.c_str()));

                if (!seq.empty() && nodes.at(seq).kind == "event-in") {
                    const cJSON* c = nodes.at(seq).content;
                    long ln = as_int(get(c, "length"));
                    if (!ln) ln = ppqn;
                    std::string ev = str_of(get(c, "event"));
                    std::string q = str_of(get(c, "quantize"));
                    cJSON* t = cJSON_AddObjectToObject(v, "trigger");
                    cJSON_AddStringToObject(t, "event", (ev.empty() ? seq : ev).c_str());
                    cJSON_AddNumberToObject(t, "pitch", num_or(get(c, "pitch"), 60));
                    cJSON_AddNumberToObject(t, "length_s", secs(ln));
                    cJSON_AddNumberToObject(t, "velocity", num_or(get(c, "velocity"), 100));
                    cJSON_AddStringToObject(t, "quantize", (q.empty() ? "now" : q).c_str());
                }
                sorted.push_back({gen, v});
                routes.push_back(route);
            }
        }
        cJSON* graph_json = graph(routes, rules);
        cJSON_Delete(rules);
        std::stable_sort(sorted.begin(), sorted.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        for (auto& [g, v] : sorted) cJSON_AddItemToArray(voices, v);

        cJSON* snap = cJSON_CreateObject();
        cJSON* meta = cJSON_AddObjectToObject(snap, "meta");
        cJSON_AddNumberToObject(meta, "ppqn", (double)ppqn);
        cJSON_AddNumberToObject(meta, "bpm", bpm);
        cJSON_AddNumberToObject(meta, "beats_per_bar", (double)bpb);
        cJSON_AddNumberToObject(meta, "beat_unit", (double)unit);
        cJSON_AddNumberToObject(meta, "duration_ticks", (double)duration);
        cJSON_AddNumberToObject(meta, "duration_s", duration ? secs(duration) : 0.0);
        cJSON_AddItemToObject(snap, "voices", voices);
        cJSON* outs = cJSON_AddArrayToObject(snap, "outputs");
        for (const std::string& o : outputs) cJSON_AddItemToArray(outs, with_name(o));
        cJSON_AddItemToObject(snap, "controls", controls);
        cJSON_AddItemToObject(snap, "bindings", bindings);
        cJSON_AddItemToObject(snap, "graph", graph_json);
        char* t = cJSON_PrintUnformatted(snap);
        std::string s = t ? t : "{}";
        cJSON_free(t);
        cJSON_Delete(snap);
        return s;
    }
};

} // namespace

CompileResult compile_snapshot(const std::string& state_json, const std::string& patch) {
    CompileResult res;
    cJSON* doc = cJSON_Parse(state_json.c_str());
    if (!doc) {
        res.error = "the state document is not JSON";
        return res;
    }
    try {
        Compiler c;
        const cJSON* cfg = get(doc, "config");
        auto cfg_num = [&](const char* k, double d) { return num_or(get(cfg, k), d); };
        c.ppqn = std::max(1L, (long)cfg_num("ppqn", 96));
        c.bpm = cfg_num("bpm", 120);
        if (c.bpm <= 0) c.bpm = 120;
        c.bpb = std::max(1L, (long)cfg_num("beats_per_bar", 4));
        c.unit = std::max(1L, (long)cfg_num("beat_unit", 4));
        c.fx_rules = str_of(get(cfg, "fx_rules"));

        std::string want = patch;
        if (want.empty()) want = str_of(get(get(doc, "active"), "mantle"));
        const cJSON* mantle = nullptr;
        const cJSON* m = nullptr;
        cJSON_ArrayForEach(m, get(doc, "mantles"))
            if (str_of(get(m, "name")) == want) mantle = m;
        if (!mantle) throw Fail(want.empty() ? "no patch is active" : "no patch named '" + want + "'");
        res.patch = want;

        const cJSON* r = nullptr;
        cJSON_ArrayForEach(r, get(mantle, "runes")) {
            const std::string name = str_of(get(get(r, "spirit"), "name"));
            const std::string glyph = str_of(get(r, "glyph"));
            std::vector<std::string> tags;
            const cJSON* t = nullptr;
            cJSON_ArrayForEach(t, get(r, "tags")) if (cJSON_IsString(t)) tags.push_back(t->valuestring);
            const cJSON* content = get(r, "content");
            if (glyph == "note") {
                for (const std::string& tag : tags)
                    if (tag.rfind("node:", 0) == 0)
                        c.notes[tag.substr(5)].push_back({as_int(get(content, "pitch")), as_int(get(content, "start")),
                                                          as_int(get(content, "length")),
                                                          get(content, "velocity") ? as_int(get(content, "velocity")) : 100});
                continue;
            }
            const std::string cat = glyph_category(glyph);
            if (cat.empty() || cat == "content") continue;
            if (glyph == "loop")
                throw Fail("'" + name + "' is a Loop: Loop expansion compiles in the Python reference "
                           "until native milestone 3 grows it");
            Node n;
            n.name = name;
            n.kind = glyph;
            n.content = content && cJSON_IsObject(content) ? cJSON_Duplicate(content, 1) : cJSON_CreateObject();
            n.tags = tags;
            c.nodes.emplace(name, std::move(n));
        }
        for (auto& [k, ns] : c.notes)
            std::stable_sort(ns.begin(), ns.end(), [](const NoteV& a, const NoteV& b) {
                return a.start != b.start ? a.start < b.start : a.pitch < b.pitch;
            });

        const cJSON* e = nullptr;
        cJSON_ArrayForEach(e, get(get(mantle, "layout"), "edges")) {
            std::string a = str_of(get(e, "from")), b = str_of(get(e, "to"));
            const std::string rel = str_of(get(e, "relation"));
            if (!c.nodes.count(a) || !c.nodes.count(b)) continue;   // a note's own edges, say
            const size_t colon = rel.find(':');
            if (colon == std::string::npos) continue;
            int i = std::atoi(rel.substr(0, colon).c_str()), j = std::atoi(rel.substr(colon + 1).c_str());
            PortInfo pa, pb;
            if (!port_at(c.nodes[a].kind, i, pa) || !port_at(c.nodes[b].kind, j, pb)) continue;
            if (!pa.outlet && pb.outlet) { std::swap(a, b); std::swap(pa, pb); }   // direction from the port side
            Wire w{a, b, pa.name, pb.name, pa.signal.empty() ? pb.signal : pa.signal};
            c.inflows[b].push_back(a);
            if (w.signal == "control") c.ctrl_in[{b, pb.name}] = a;
            c.wires.push_back(w);
        }
        for (auto& [k, v] : c.inflows) std::sort(v.begin(), v.end());
        res.snapshot = c.build();
        res.ok = true;
    } catch (const std::exception& ex) {
        res.error = ex.what();
    }
    cJSON_Delete(doc);
    return res;
}

} // namespace vls
