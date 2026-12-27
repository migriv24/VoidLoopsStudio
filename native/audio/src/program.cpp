/*
 * program.cpp — snapshot JSON → Program (see program.hpp).
 *
 * Field defaults follow voidloops/backend.py exactly (the reference is the
 * spec): unset means the default and a set 0 is 0; a note of zero or negative
 * length is legal in the model and silent here (a tier-3 boundary policy).
 *
 * The graph comes from the snapshot's `graph` (since 2026-11-22). A snapshot
 * without one (written before) gets a graph derived from its voices' chains —
 * exact for every patch the old format could describe, except that a
 * tag-routed rule becomes a per-voice insert before the output.
 */
#include "program.hpp"

#include "cJSON.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>

namespace vls {
namespace {

struct Json {
    cJSON* p = nullptr;
    explicit Json(const std::string& s) : p(cJSON_Parse(s.c_str())) {}
    ~Json() { cJSON_Delete(p); }
};

const cJSON* get(const cJSON* o, const char* k) {
    return o && cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr;
}

double num(const cJSON* o, const char* k, double dflt, bool* was_set = nullptr) {
    const cJSON* v = get(o, k);
    if (was_set) *was_set = false;
    if (!v) return dflt;
    if (cJSON_IsNumber(v)) { if (was_set) *was_set = true; return v->valuedouble; }
    if (cJSON_IsBool(v)) { if (was_set) *was_set = true; return cJSON_IsTrue(v) ? 1 : 0; }
    if (cJSON_IsString(v) && v->valuestring && *v->valuestring) {
        char* end = nullptr;
        double d = std::strtod(v->valuestring, &end);
        if (end && end != v->valuestring) { if (was_set) *was_set = true; return d; }
    }
    return dflt;
}

std::string str(const cJSON* o, const char* k, const std::string& dflt = "") {
    const cJSON* v = get(o, k);
    if (v && cJSON_IsString(v) && v->valuestring && *v->valuestring) return v->valuestring;
    return dflt;
}

/* A JSON object's fields as Params: numbers (and numeric strings) and words. */
Params params_of(const cJSON* o) {
    Params p;
    const cJSON* f = nullptr;
    cJSON_ArrayForEach(f, o) {
        if (!f->string) continue;
        if (cJSON_IsNumber(f)) p.numbers[f->string] = f->valuedouble;
        else if (cJSON_IsBool(f)) p.numbers[f->string] = cJSON_IsTrue(f) ? 1 : 0;
        else if (cJSON_IsString(f) && f->valuestring && *f->valuestring) {
            char* end = nullptr;
            double d = std::strtod(f->valuestring, &end);
            if (end && end != f->valuestring && *end == '\0') p.numbers[f->string] = d;
            else p.words[f->string] = f->valuestring;
        }
    }
    return p;
}

dsp::Wave parse_wave(const std::string& w) {
    if (w == "sine") return dsp::Wave::Sine;
    if (w == "square") return dsp::Wave::Square;
    if (w == "triangle") return dsp::Wave::Triangle;
    if (w == "noise") return dsp::Wave::Noise;
    return dsp::Wave::Saw;
}

dsp::EnvSpec parse_env(const cJSON* content) {
    dsp::EnvSpec e;
    bool sa, sd, ss, sr;
    double a = num(content, "attack", dsp::kDeclickS, &sa);
    double d = num(content, "decay", 0, &sd);
    double s = num(content, "sustain", 1, &ss);
    double r = num(content, "release", dsp::kDeclickS, &sr);
    if (sa || sd || ss || sr) {
        e.legacy = false;
        e.a = std::max(a, 0.0);
        e.d = std::max(d, 0.0);
        e.s = std::clamp(s, 0.0, 1.0);
        e.r = std::max(r, 0.0);
    }
    return e;
}

bool is_generator_kind(const std::string& k) {
    return k == "osc" || k == "sampler" || k == "sample-in" || k == "vst-instrument";
}

int name_index(Program& p, const std::string& name) {
    for (size_t i = 0; i < p.control_names.size(); ++i)
        if (p.control_names[i] == name) return (int)i;
    p.control_names.push_back(name);
    return (int)p.control_names.size() - 1;
}

int parse_expr(const cJSON* j, Program& p, std::string& err, int depth = 0) {
    if (!j || !cJSON_IsObject(j)) { err = "a binding's expression is not an object"; return -1; }
    if (depth > 64) { err = "a binding's expression nests deeper than 64"; return -1; }
    Expr e;
    const std::string op = str(j, "op");
    if (op == "const") {
        e.op = Expr::Const;
        e.v = num(j, "value", 0);
    } else if (op == "world") {
        e.op = Expr::World;
        const std::string n = str(j, "name");
        if (n.empty()) { err = "a world-in expression names no control"; return -1; }
        e.name = name_index(p, n);
        bool known = false;
        for (const ControlDecl& d : p.controls) known |= d.name == n;
        if (!known) {
            ControlDecl d;
            d.name = n;
            d.initial = num(j, "default", 0);
            d.min = num(j, "min", 0);
            d.max = num(j, "max", 1);
            d.smooth_s = num(j, "smooth", 0.05);
            p.controls.push_back(d);
        }
    } else if (op == "time-of-day") {
        e.op = Expr::TimeOfDay;
        bool set = false;
        e.v = num(j, "override", 0, &set);
        if (!set) e.v = std::numeric_limits<double>::quiet_NaN();
    } else if (op == "math" || op == "compare") {
        e.op = op == "math" ? Expr::Math : Expr::Compare;
        e.fn = str(j, "fn", op == "math" ? "add" : "gt");
        static const char* kMath[] = {"add", "sub", "mul", "div", "min", "max", "pow", "mod"};
        static const char* kCmp[] = {"lt", "le", "gt", "ge", "eq", "ne"};
        e.code = op == "math" ? 0 : 2;
        if (op == "math") { for (int i = 0; i < 8; ++i) if (e.fn == kMath[i]) e.code = i; }
        else { for (int i = 0; i < 6; ++i) if (e.fn == kCmp[i]) e.code = i; }
        e.a = parse_expr(get(j, "a"), p, err, depth + 1);
        if (e.a < 0) return -1;
        e.b = parse_expr(get(j, "b"), p, err, depth + 1);
        if (e.b < 0) return -1;
    } else if (op == "map") {
        e.op = Expr::Map;
        e.a = parse_expr(get(j, "in"), p, err, depth + 1);
        if (e.a < 0) return -1;
        e.in_min = num(j, "in_min", 0);
        e.in_max = num(j, "in_max", 0);
        e.out_min = num(j, "out_min", 0);
        e.out_max = num(j, "out_max", 0);
    } else {
        err = "unknown expression op '" + op + "'";
        return -1;
    }
    p.exprs.push_back(std::move(e));
    return (int)p.exprs.size() - 1;
}

/* The graph as written, or derived from v1 voice chains. */
struct RawGraph {
    struct N { std::string id, kind; Params params; };
    std::vector<N> nodes;
    struct E { std::string from, to, port; };
    std::vector<E> edges;
};

/* v1 effect entry → (kind, params) */
std::pair<std::string, Params> v1_kind(const cJSON* fx) {
    Params p = params_of(fx);
    const std::string kind = str(fx, "kind", "effect");
    if (kind == "vst-effect") return {"vst-effect", p};
    if (kind == "mix") {
        Params m;
        if (p.numbers.count("amount")) m.numbers["gain"] = p.numbers["amount"];
        return {"mix", m};
    }
    return {str(fx, "type", "gain"), p};
}

RawGraph derive_v1(const cJSON* doc) {
    RawGraph g;
    std::set<std::string> have;
    std::set<std::tuple<std::string, std::string, std::string>> edges;
    auto node = [&](const std::string& id, const std::string& kind, Params p) {
        if (have.insert(id).second) g.nodes.push_back({id, kind, std::move(p)});
    };
    const cJSON* it = nullptr;
    cJSON_ArrayForEach(it, get(doc, "outputs")) {
        Params p;
        p.numbers["gain"] = num(it, "gain", 1);
        node(str(it, "name", "output"), "output", p);
    }
    cJSON_ArrayForEach(it, get(doc, "voices")) {
        const std::string gen = str(it, "generator");
        node(gen, str(it, "kind", "osc"), {});
        std::vector<std::string> chain{gen};
        const cJSON* fx = nullptr;
        cJSON_ArrayForEach(fx, get(it, "effects")) {
            std::string id = str(fx, "name");
            if (id.rfind("fx:", 0) == 0) id += "@" + gen;   // a v1 tag rule: per-voice insert
            auto [kind, p] = v1_kind(fx);
            node(id, kind, p);
            chain.push_back(id);
        }
        const cJSON* route = get(it, "route");
        const int rn = cJSON_GetArraySize(route);
        std::string out = "output";
        if (rn > 0 && cJSON_IsString(cJSON_GetArrayItem(route, rn - 1))) out = cJSON_GetArrayItem(route, rn - 1)->valuestring;
        if (!have.count(out)) { Params p; node(out, "output", p); }
        chain.push_back(out);
        for (size_t i = 1; i < chain.size(); ++i)
            if (edges.insert({chain[i - 1], chain[i], "in"}).second) g.edges.push_back({chain[i - 1], chain[i], "in"});
    }
    return g;
}

RawGraph read_graph(const cJSON* graph) {
    RawGraph g;
    const cJSON* n = nullptr;
    cJSON_ArrayForEach(n, get(graph, "nodes")) {
        g.nodes.push_back({str(n, "id"), str(n, "kind"), params_of(get(n, "params"))});
    }
    const cJSON* e = nullptr;
    cJSON_ArrayForEach(e, get(graph, "edges")) {
        g.edges.push_back({str(e, "from"), str(e, "to"), str(e, "port", "in")});
    }
    return g;
}

} // namespace

bool parse_quantize(const std::string& s, Quantize& out) {
    if (s == "now" || s == "") out = Quantize::Now;
    else if (s == "1/16" || s == "sixteenth") out = Quantize::Sixteenth;
    else if (s == "1/8" || s == "eighth") out = Quantize::Eighth;
    else if (s == "1/4" || s == "beat") out = Quantize::Beat;
    else if (s == "bar" || s == "1/1") out = Quantize::Bar;
    else return false;
    return true;
}

const char* quantize_name(Quantize q) {
    switch (q) {
    case Quantize::Sixteenth: return "1/16";
    case Quantize::Eighth: return "1/8";
    case Quantize::Beat: return "beat";
    case Quantize::Bar: return "bar";
    default: return "now";
    }
}

std::shared_ptr<const Program> build_program(const std::string& snapshot_json, double sr,
                                             const Resolvers& r, std::string& error) {
    Json doc(snapshot_json);
    if (!doc.p || !cJSON_IsObject(doc.p)) {
        error = "the snapshot is not a JSON object";
        return nullptr;
    }
    auto p = std::make_shared<Program>();
    p->sr = sr;
    const cJSON* meta = get(doc.p, "meta");
    p->bpm = num(meta, "bpm", 120);
    if (p->bpm <= 0) p->bpm = 120;
    p->ppqn = (int)num(meta, "ppqn", 96);
    p->beats_per_bar = std::max(1, (int)num(meta, "beats_per_bar", 4));
    const double duration_s = num(meta, "duration_s", 0);

    const cJSON* it = nullptr;
    cJSON_ArrayForEach(it, get(doc.p, "controls")) {
        ControlDecl d;
        d.name = str(it, "name");
        if (d.name.empty()) continue;
        d.initial = num(it, "default", 0);
        d.min = num(it, "min", 0);
        d.max = num(it, "max", 1);
        d.smooth_s = num(it, "smooth", 0.05);
        p->controls.push_back(d);
        name_index(*p, d.name);
    }

    // ── generators (the voices) ────────────────────────────────────────────
    double notes_end = 0;
    bool vst_tail = false;
    std::map<std::string, int> source_of;   // generator id → source
    cJSON_ArrayForEach(it, get(doc.p, "voices")) {
        SourceSpec s;
        const std::string kind = str(it, "kind", "osc");
        const cJSON* content = get(it, "content");
        s.generator = str(it, "generator", kind);
        if (source_of.count(s.generator)) continue;   // a v1 fan-out duplicate: the graph sums, render once
        const cJSON* seqj = get(it, "sequencer");
        s.sequencer = str(seqj, "name");
        s.seq_transpose = num(seqj, "transpose", 0);
        s.tuning = num(content, "tuning", 0);
        s.pan = std::clamp(num(content, "pan", 0), -1.0, 1.0);
        s.env = parse_env(content);
        s.wave = parse_wave(str(content, "wave", "saw"));
        s.root = num(content, "root", 60);

        if (kind == "osc") s.kind = SourceSpec::Osc;
        else if (kind == "sampler") s.kind = SourceSpec::Sampler;
        else if (kind == "sample-in") s.kind = SourceSpec::SampleIn;
        else {
            s.kind = SourceSpec::Silent;
            if (kind == "vst-instrument") {
                vst_tail = true;
                p->warnings.push_back("voice '" + s.generator + "' is a VST instrument: VST "
                                      "hosting is native milestone 5, so it is silent here");
            } else {
                p->warnings.push_back("voice '" + s.generator + "' has kind '" + kind +
                                      "', which this engine does not play: silent");
            }
        }
        if (s.kind == SourceSpec::Sampler || s.kind == SourceSpec::SampleIn) {
            const cJSON* sm = get(it, "sample");
            s.sample_node = str(sm, "name");
            s.sgain = num(sm, "gain", 1);
            const std::string path = str(sm, "path");
            if (path.empty()) {
                s.kind = SourceSpec::Silent;   // unwired sample = silence, not death
            } else if (r.sample) {
                std::string serr;
                s.sample = r.sample(path, serr);
                if (!s.sample) {
                    p->warnings.push_back("voice '" + s.generator + "': " + serr + ": silent");
                    s.kind = SourceSpec::Silent;
                }
            }
        }
        const cJSON* n = nullptr;
        cJSON_ArrayForEach(n, get(it, "notes")) {
            double st = num(n, "start_s", 0), ln = num(n, "length_s", 0);
            if (ln <= 0) continue;
            notes_end = std::max(notes_end, st + ln + (s.env.legacy ? 0.0 : s.env.r));
            NoteEv e;
            e.start = (int64_t)std::llround(st * sr);
            e.len = (int64_t)std::llround(ln * sr);
            e.pitch = (float)num(n, "pitch", 60);
            e.vel = (float)num(n, "velocity", 100);
            if (e.start < 0) continue;
            s.notes.push_back(e);
        }
        std::stable_sort(s.notes.begin(), s.notes.end(),
                         [](const NoteEv& a, const NoteEv& b) { return a.start < b.start; });
        if (s.kind == SourceSpec::SampleIn && s.sample && s.sample->rate > 0)
            notes_end = std::max(notes_end, (double)s.sample->data.size() / s.sample->rate);

        const cJSON* trig = get(it, "trigger");
        if (trig && cJSON_IsObject(trig)) {
            const std::string ev = str(trig, "event");
            if (!ev.empty()) {
                s.trigger_event = r.event ? r.event(ev) : -1;
                if (std::find(p->events.begin(), p->events.end(), ev) == p->events.end()) p->events.push_back(ev);
                if (!parse_quantize(str(trig, "quantize"), s.trigger_q))
                    p->warnings.push_back("voice '" + s.generator + "': quantize '" + str(trig, "quantize") +
                                          "' unknown, playing now");
                s.trigger_pitch = num(trig, "pitch", 60);
                s.trigger_len = (int64_t)std::llround(std::max(num(trig, "length_s", 0.25), 0.001) * sr);
                s.trigger_vel = (float)num(trig, "velocity", 100);
            }
        }
        source_of[s.generator] = (int)p->sources.size();
        p->sources.push_back(std::move(s));
    }

    // ── the graph ──────────────────────────────────────────────────────────
    const cJSON* graph = get(doc.p, "graph");
    RawGraph g = graph ? read_graph(graph) : derive_v1(doc.p);
    std::map<std::string, int> index;
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        if (g.nodes[i].id.empty()) { error = "a graph node has no id"; return nullptr; }
        if (!index.emplace(g.nodes[i].id, (int)i).second) { error = "graph node '" + g.nodes[i].id + "' appears twice"; return nullptr; }
    }
    std::vector<NodeSpec> raw(g.nodes.size());
    bool has_tail = vst_tail, has_reverb = false;
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        NodeSpec& n = raw[i];
        n.id = g.nodes[i].id;
        n.kind = g.nodes[i].kind;
        n.params = g.nodes[i].params;
        if (n.kind == "input") {   // a bus's entry: the sum of what is sent to the instance
            n.input = true;
            p->has_input = true;
            continue;
        }
        if (is_generator_kind(n.kind)) {
            auto s = source_of.find(n.id);
            if (s == source_of.end()) {
                p->warnings.push_back("generator node '" + n.id + "' has no voice in the snapshot: silent");
            } else {
                n.source = s->second;
            }
            continue;
        }
        n.info = find_processor(n.kind);
        if (!n.info) {
            error = "graph node '" + n.id + "': no processor kind '" + n.kind + "' (`describe` lists them)";
            return nullptr;
        }
        if (n.info->rings) has_tail = true;
        if (n.kind == "reverb") has_reverb = true;
        if (n.kind == "vst-effect")
            p->warnings.push_back("effect '" + n.id + "' is a VST: passed through dry (VST hosting is native milestone 5)");
    }
    std::vector<std::vector<int>> succ(raw.size());
    std::vector<int> indeg(raw.size(), 0);
    for (const RawGraph::E& e : g.edges) {
        auto a = index.find(e.from), b = index.find(e.to);
        if (a == index.end() || b == index.end()) {
            error = "graph edge " + e.from + " → " + e.to + " names a node that is not in the graph";
            return nullptr;
        }
        NodeSpec& to = raw[b->second];
        if (to.source >= 0 || is_generator_kind(to.kind) || to.input) {
            error = "graph edge " + e.from + " → " + e.to + ": " + (to.input ? "an input" : "a generator") +
                    " takes no edges (what reaches an input is sent, from other instances)";
            return nullptr;
        }
        int port = 0;
        if (to.info) {
            port = -1;
            for (size_t k = 0; k < to.info->ports.size(); ++k)
                if (to.info->ports[k] == e.port) port = (int)k;
            if (port < 0) {
                error = "graph edge into '" + e.to + "': " + to.kind + " has no port '" + e.port + "'";
                return nullptr;
            }
        }
        (port == 0 ? to.in_main : to.in_side).push_back(a->second);
        succ[a->second].push_back(b->second);
        ++indeg[b->second];
    }
    // topological order (Kahn), stable by declaration order
    std::vector<int> order, ready;
    for (size_t i = 0; i < raw.size(); ++i) if (indeg[i] == 0) ready.push_back((int)i);
    while (!ready.empty()) {
        std::sort(ready.begin(), ready.end(), std::greater<int>());
        int v = ready.back();
        ready.pop_back();
        order.push_back(v);
        for (int w : succ[v]) if (--indeg[w] == 0) ready.push_back(w);
    }
    if (order.size() != raw.size()) {
        error = "the graph has a cycle (feedback between processors is research, okf/concepts/loops-and-feedback.md)";
        return nullptr;
    }
    std::vector<int> pos(raw.size());
    for (size_t k = 0; k < order.size(); ++k) pos[order[k]] = (int)k;
    for (int v : order) {
        NodeSpec n = raw[v];
        for (int& x : n.in_main) x = pos[x];
        for (int& x : n.in_side) x = pos[x];
        if (n.source >= 0) p->sources[n.source].node = (int)p->nodes.size();
        if (n.kind == "output") p->outputs.push_back((int)p->nodes.size());
        p->nodes.push_back(std::move(n));
    }
    for (const SourceSpec& s : p->sources)
        if (s.node < 0)
            p->warnings.push_back("voice '" + s.generator + "' reaches no graph node: unheard");

    // the reference's window: the output's duration, else the last note's end
    // (or a raw sample's), plus 1.2 s of tail when anything rings, plus the reverb's room
    double end_s = duration_s > 0 ? duration_s : notes_end;
    p->cycle = (int64_t)std::llround(end_s * sr);
    double win = end_s;
    if (has_tail && end_s > 0) win += 1.2;
    p->window = (int64_t)std::llround(win * sr) + (has_reverb ? (int64_t)std::llround(1.2 * sr) : 0);

    cJSON_ArrayForEach(it, get(doc.p, "bindings")) {
        BindingSpec b;
        b.node = str(it, "node");
        b.field = str(it, "field");
        std::string eerr;
        b.expr = parse_expr(get(it, "expr"), *p, eerr);
        if (b.expr < 0) {
            error = "binding " + b.node + "." + b.field + ": " + eerr;
            return nullptr;
        }
        p->bindings.push_back(std::move(b));
    }
    return p;
}

} // namespace vls
