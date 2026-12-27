/* rules.cpp — see vls/rules.hpp. */
#include "vls/rules.hpp"

#include "cJSON.h"
#include "vls/session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>
#include <map>

namespace vls {
namespace {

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
std::string print(const cJSON* j) {
    char* t = cJSON_PrintUnformatted(j);
    std::string s = t ? t : "null";
    cJSON_free(t);
    return s;
}

struct Ctx {
    std::map<std::string, double> controls, groups;
    double hours = 0;
    std::string event;
    double velocity = -1, pitch = 0;
};

double eval(const cJSON* e, const Ctx& c) {
    if (!e) return 1.0;   // no condition: true
    const std::string op = sval(e, "op");
    auto sub = [&](const char* k) { return eval(get(e, k), c); };
    if (op == "const") return nval(e, "value", 0);
    if (op == "world") {
        auto it = c.controls.find(sval(e, "name"));
        return it == c.controls.end() ? 0.0 : it->second;
    }
    if (op == "group") {
        auto it = c.groups.find(sval(e, "name"));
        return it == c.groups.end() ? 0.0 : it->second;
    }
    if (op == "time-of-day") return get(e, "override") && cJSON_IsNumber(get(e, "override")) ? nval(e, "override", 0) : c.hours;
    if (op == "and") return sub("a") > 0.5 && sub("b") > 0.5 ? 1.0 : 0.0;
    if (op == "or") return sub("a") > 0.5 || sub("b") > 0.5 ? 1.0 : 0.0;
    if (op == "not") return sub("a") > 0.5 ? 0.0 : 1.0;
    if (op == "math") {
        const std::string fn = sval(e, "fn", "add");
        const double a = sub("a"), b = sub("b");
        if (fn == "sub") return a - b;
        if (fn == "mul") return a * b;
        if (fn == "div") return b != 0 ? a / b : 0.0;
        if (fn == "min") return std::min(a, b);
        if (fn == "max") return std::max(a, b);
        if (fn == "pow") return std::pow(a, b);
        if (fn == "mod") return b != 0 ? a - b * std::floor(a / b) : 0.0;
        return a + b;
    }
    if (op == "compare") {
        const std::string fn = sval(e, "fn", "gt");
        const double a = sub("a"), b = sub("b");
        const bool r = fn == "lt" ? a < b : fn == "le" ? a <= b : fn == "ge" ? a >= b : fn == "eq" ? a == b
                     : fn == "ne" ? a != b : a > b;
        return r ? 1.0 : 0.0;
    }
    if (op == "map") {
        const double x = sub("in"), i0 = nval(e, "in_min", 0), i1 = nval(e, "in_max", 1);
        const double o0 = nval(e, "out_min", 0), o1 = nval(e, "out_max", 1);
        const double t = i1 == i0 ? 0.0 : std::clamp((x - i0) / (i1 - i0), 0.0, 1.0);
        return o0 + t * (o1 - o0);
    }
    return 0.0;
}

bool known_op(const cJSON* e, std::string& err) {
    if (!e) return true;
    static const char* ops[] = {"const", "world", "group", "time-of-day", "and", "or", "not", "math", "compare", "map"};
    const std::string op = sval(e, "op");
    bool ok = false;
    for (const char* o : ops) ok |= op == o;
    if (!ok) { err = "unknown condition op '" + op + "'"; return false; }
    for (const char* k : {"a", "b", "in"})
        if (get(e, k) && !known_op(get(e, k), err)) return false;
    return true;
}

/* "$value", "$event.*", "$<control>" → their values, everywhere in `j` */
void fill(cJSON* j, const Ctx& c, double value) {
    cJSON* it = nullptr;
    cJSON_ArrayForEach(it, j) {
        if (cJSON_IsString(it) && it->valuestring && it->valuestring[0] == '$') {
            const std::string k = it->valuestring + 1;
            cJSON* rep = nullptr;
            if (k == "value") rep = cJSON_CreateNumber(value);
            else if (k == "event.name") rep = cJSON_CreateString(c.event.c_str());
            else if (k == "event.velocity") rep = cJSON_CreateNumber(c.velocity);
            else if (k == "event.pitch") rep = cJSON_CreateNumber(c.pitch);
            else if (auto f = c.controls.find(k); f != c.controls.end()) rep = cJSON_CreateNumber(f->second);
            if (rep) {
                if (it->string) cJSON_ReplaceItemInObjectCaseSensitive(j, it->string, rep);
                else {
                    int idx = 0;
                    for (cJSON* x = j->child; x && x != it; x = x->next) ++idx;
                    cJSON_ReplaceItemInArray(j, idx, rep);
                }
                // `it` is gone; restart the walk (cheap: action args are small)
                fill(j, c, value);
                return;
            }
        } else if (cJSON_IsObject(it) || cJSON_IsArray(it)) {
            fill(it, c, value);
        }
    }
}

RuleSpec make(const char* name, const char* summary, const char* on, const char* when,
              std::vector<RuleSpec::Action> act, std::vector<RuleSpec::Action> undo = {},
              std::vector<std::string> watch = {}, const char* event = "", double cooldown = 0) {
    RuleSpec r;
    r.name = name;
    r.summary = summary;
    r.on = on;
    r.when = when;
    r.act = std::move(act);
    r.undo = std::move(undo);
    r.watch = std::move(watch);
    r.event = event;
    r.cooldown = cooldown;
    return r;
}

} // namespace

struct Rules::Impl {
    Session& s;
    struct Entry {
        RuleSpec spec;
        std::string source = "client";
        int fired = 0;
        bool state = false;
        std::map<std::string, double> watched;
        double since = 1e9;
        bool pending = false;
        std::string last_error;
    };
    std::vector<Entry> rules;
    int depth = 0;
    explicit Impl(Session& x) : s(x) {}

    Entry* find(const std::string& n) {
        for (Entry& e : rules) if (e.spec.name == n) return &e;
        return nullptr;
    }
    static const RuleSpec* default_of(const std::string& n) {
        for (const RuleSpec& r : Rules::defaults()) if (r.name == n) return &r;
        return nullptr;
    }

    Ctx context() {
        Ctx c;
        for (const ControlInfo& ci : s.engine().controls()) c.controls[ci.name] = ci.value;
        for (const GroupStatus& g : s.engine().groups()) c.groups[g.name] = g.level;
        c.hours = s.engine().hours();   // the engine's: the host's day when it set one, else this machine's clock
        return c;
    }

    void run(Entry& e, const std::vector<RuleSpec::Action>& acts, const Ctx& c, double value) {
        if (depth > 4) {   // a rule whose action sets off rules that set it off again
            e.last_error = "rules nested deeper than 4: a rule that triggers itself?";
            return;
        }
        ++depth;
        ++e.fired;
        e.since = 0;
        e.last_error.clear();
        for (const RuleSpec::Action& a : acts) {
            cJSON* args = cJSON_Parse(a.args.empty() ? "{}" : a.args.c_str());
            if (!args) { e.last_error = a.verb + ": its args are not JSON"; continue; }
            fill(args, c, value);
            const std::string json = print(args);
            cJSON_Delete(args);
            Session::Reply r = s.dispatch(a.verb, json);
            if (!r.ok) e.last_error = a.verb + " " + r.json;
        }
        --depth;
    }
};

Rules::Rules(Session& session) : impl_(new Impl(session)) {
    for (const RuleSpec& r : defaults()) {
        Impl::Entry e;
        e.spec = r;
        e.source = "default";
        impl_->rules.push_back(e);
    }
}

Rules::~Rules() { delete impl_; }

const std::vector<RuleSpec>& Rules::defaults() {
    static const std::vector<RuleSpec> d = {
        make("mood-music",
             "the world's mood is music: when world:mood (valence, -1 sad .. 1 happy) or world:energy (0 calm .. 1 urgent) "
             "changes, compose music in that mood and bring it in on the next bar",
             "change", "", {{"music.mood", "{\"valence\":\"$world:mood\",\"energy\":\"$world:energy\"}"}}, {},
             {"world:mood", "world:energy"}, "", 1.5),
        make("chime", "an event `chime` plays a chime in the music's key, on the beat", "event", "",
             {{"music.motif", "{\"motif\":\"chime\",\"velocity\":\"$event.velocity\"}"}}, {}, {}, "chime"),
        make("success", "an event `success` plays a fanfare in the music's key", "event", "",
             {{"music.motif", "{\"motif\":\"fanfare\"}"}}, {}, {}, "success"),
        make("failure", "an event `failure` plays a sad sting", "event", "",
             {{"music.motif", "{\"motif\":\"sad-sting\"}"}}, {}, {}, "failure"),
        make("tension-presses-ambience",
             "while world:tension is above 0.7, the ambience group goes down to 40%; it comes back when the tension falls",
             "edge",
             "{\"op\":\"compare\",\"fn\":\"gt\",\"a\":{\"op\":\"world\",\"name\":\"world:tension\"},\"b\":{\"op\":\"const\",\"value\":0.7}}",
             {{"world.group", "{\"name\":\"ambience\",\"gain\":0.4}"}}, {{"world.group", "{\"name\":\"ambience\",\"gain\":1}"}}),
    };
    return d;
}

bool Rules::from_json(const cJSON* j, RuleSpec& r, std::string& err) {
    if (!j || !cJSON_IsObject(j)) { err = "a rule is a JSON object"; return false; }
    r = RuleSpec{};
    r.name = sval(j, "name");
    if (r.name.empty()) { err = "a rule needs a `name`"; return false; }
    r.summary = sval(j, "summary");
    r.on = sval(j, "on", "rise");
    static const char* ons[] = {"rise", "fall", "edge", "change", "while", "event"};
    bool ok = false;
    for (const char* o : ons) ok |= r.on == o;
    if (!ok) { err = "`on` is rise, fall, edge, change, while or event"; return false; }
    const cJSON* when = get(j, "when");
    if (when && cJSON_IsObject(when)) {
        if (!known_op(when, err)) return false;
        r.when = print(when);
    } else if (when && cJSON_IsString(when) && when->valuestring && *when->valuestring) {
        cJSON* p = cJSON_Parse(when->valuestring);
        if (!p) { err = "`when` is not a JSON expression"; return false; }
        const bool good = known_op(p, err);
        r.when = print(p);
        cJSON_Delete(p);
        if (!good) return false;
    }
    const cJSON* w = nullptr;
    cJSON_ArrayForEach(w, get(j, "watch")) if (cJSON_IsString(w)) r.watch.push_back(w->valuestring);
    r.event = sval(j, "event");
    r.cooldown = nval(j, "cooldown", 0);
    const cJSON* en = get(j, "enabled");
    if (en && cJSON_IsBool(en)) r.enabled = cJSON_IsTrue(en);
    auto actions = [&](const char* k, std::vector<RuleSpec::Action>& out) {
        const cJSON* a = nullptr;
        cJSON_ArrayForEach(a, get(j, k)) {
            RuleSpec::Action x;
            x.verb = sval(a, "verb");
            const cJSON* args = get(a, "args");
            x.args = args ? print(args) : "{}";
            if (x.verb.empty()) { err = std::string("an action in `") + k + "` has no `verb`"; return false; }
            out.push_back(x);
        }
        return true;
    };
    if (!actions("do", r.act) || !actions("undo", r.undo)) return false;
    if (r.on == "change" && r.watch.empty()) { err = "a `change` rule needs `watch`: the controls it listens to"; return false; }
    if (r.on == "event" && r.event.empty()) { err = "an `event` rule needs `event`: the event's name"; return false; }
    if (r.act.empty() && r.undo.empty()) { err = "a rule needs `do`: the verbs it runs"; return false; }
    return true;
}

cJSON* Rules::to_json(const RuleSpec& r) {
    cJSON* j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", r.name.c_str());
    if (!r.summary.empty()) cJSON_AddStringToObject(j, "summary", r.summary.c_str());
    cJSON_AddStringToObject(j, "on", r.on.c_str());
    if (!r.when.empty()) cJSON_AddItemToObject(j, "when", cJSON_Parse(r.when.c_str()));
    if (!r.watch.empty()) {
        cJSON* w = cJSON_AddArrayToObject(j, "watch");
        for (const std::string& x : r.watch) cJSON_AddItemToArray(w, cJSON_CreateString(x.c_str()));
    }
    if (!r.event.empty()) cJSON_AddStringToObject(j, "event", r.event.c_str());
    if (r.cooldown > 0) cJSON_AddNumberToObject(j, "cooldown", r.cooldown);
    cJSON_AddBoolToObject(j, "enabled", r.enabled);
    auto acts = [&](const char* k, const std::vector<RuleSpec::Action>& v) {
        if (v.empty()) return;
        cJSON* a = cJSON_AddArrayToObject(j, k);
        for (const auto& x : v) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "verb", x.verb.c_str());
            cJSON_AddItemToObject(o, "args", cJSON_Parse(x.args.c_str()));
            cJSON_AddItemToArray(a, o);
        }
    };
    acts("do", r.act);
    acts("undo", r.undo);
    return j;
}

bool Rules::define(const RuleSpec& rule, std::string& err) {
    if (rule.name.empty()) { err = "a rule needs a name"; return false; }
    Impl::Entry* e = impl_->find(rule.name);
    if (!e) {
        impl_->rules.push_back({});
        e = &impl_->rules.back();
    }
    e->spec = rule;
    e->source = Impl::default_of(rule.name) ? "client (overrides a default)" : "client";
    e->state = false;
    e->watched.clear();
    e->pending = false;
    e->since = 1e9;
    return true;
}

bool Rules::remove(const std::string& name) {
    Impl::Entry* e = impl_->find(name);
    if (!e) return false;
    if (e->source == "default") return false;   // a default is disabled, never removed
    if (Impl::default_of(name)) return reset(name);
    for (size_t i = 0; i < impl_->rules.size(); ++i)
        if (impl_->rules[i].spec.name == name) { impl_->rules.erase(impl_->rules.begin() + (long)i); break; }
    return true;
}

bool Rules::reset(const std::string& name) {
    const RuleSpec* d = Impl::default_of(name);
    Impl::Entry* e = impl_->find(name);
    if (!d || !e) return false;
    *e = Impl::Entry{};
    e->spec = *d;
    e->source = "default";
    return true;
}

bool Rules::enable(const std::string& name, bool on) {
    Impl::Entry* e = impl_->find(name);
    if (!e) return false;
    e->spec.enabled = on;
    return true;
}

bool Rules::fire(const std::string& name, std::string& err) {
    Impl::Entry* e = impl_->find(name);
    if (!e) { err = "no rule named '" + name + "'"; return false; }
    Ctx c = impl_->context();
    cJSON* when = e->spec.when.empty() ? nullptr : cJSON_Parse(e->spec.when.c_str());
    const double v = eval(when, c);
    cJSON_Delete(when);
    impl_->run(*e, e->spec.act, c, v);
    if (!e->last_error.empty()) { err = e->last_error; return false; }
    return true;
}

int Rules::on_event(const std::string& name, float velocity, float pitch) {
    int n = 0;
    Ctx c;
    bool have = false;
    for (Impl::Entry& e : impl_->rules) {
        if (!e.spec.enabled || e.spec.on != "event" || e.spec.event != name) continue;
        if (e.since < e.spec.cooldown) continue;
        if (!have) { c = impl_->context(); have = true; }
        c.event = name;
        c.velocity = velocity;
        c.pitch = pitch;
        cJSON* when = e.spec.when.empty() ? nullptr : cJSON_Parse(e.spec.when.c_str());
        const double v = eval(when, c);
        cJSON_Delete(when);
        if (v <= 0.5) continue;
        impl_->run(e, e.spec.act, c, v);
        ++n;
    }
    return n;
}

void Rules::tick(double dt) {
    bool any = false;
    for (const Impl::Entry& e : impl_->rules) any |= e.spec.enabled && e.spec.on != "event";
    for (Impl::Entry& e : impl_->rules) e.since += dt;
    if (!any) return;
    const Ctx c = impl_->context();
    for (size_t i = 0; i < impl_->rules.size(); ++i) {
        Impl::Entry& e = impl_->rules[i];
        if (!e.spec.enabled || e.spec.on == "event") continue;
        if (e.spec.on == "change") {
            for (const std::string& w : e.spec.watch) {
                auto it = c.controls.find(w);
                const double cur = it == c.controls.end() ? std::numeric_limits<double>::quiet_NaN() : it->second;
                auto seen = e.watched.find(w);
                if (seen == e.watched.end()) { e.watched[w] = cur; continue; }   // the first look only records
                const double prev = seen->second;
                const bool changed = std::isnan(prev) != std::isnan(cur) || (!std::isnan(cur) && std::fabs(cur - prev) > 1e-6);
                if (changed) e.pending = true;
                seen->second = cur;
            }
            if (e.pending && e.since >= e.spec.cooldown) {   // coalesced: a burst of changes fires once, when it settles
                e.pending = false;
                impl_->run(e, e.spec.act, c, 0);
            }
            continue;
        }
        cJSON* when = e.spec.when.empty() ? nullptr : cJSON_Parse(e.spec.when.c_str());
        const double v = eval(when, c);
        cJSON_Delete(when);
        const bool b = v > 0.5;
        if (e.spec.on == "rise" && b && !e.state) impl_->run(e, e.spec.act, c, v);
        else if (e.spec.on == "fall" && !b && e.state) impl_->run(e, e.spec.act, c, v);
        else if (e.spec.on == "edge" && b != e.state) impl_->run(e, b ? e.spec.act : e.spec.undo, c, v);
        else if (e.spec.on == "while" && b && e.since >= std::max(e.spec.cooldown, dt)) impl_->run(e, e.spec.act, c, v);
        impl_->rules[i].state = b;
    }
}

std::vector<RuleStatus> Rules::list() const {
    std::vector<RuleStatus> out;
    for (const Impl::Entry& e : impl_->rules) out.push_back({e.spec, e.source, e.fired, e.state, e.last_error});
    return out;
}

} // namespace vls
