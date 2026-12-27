/* session.cpp — the verb table (see vls/session.hpp). */
#include "vls/session.hpp"

#include "cJSON.h"
#include "vls/composition.hpp"
#include "vls/leitmotif.hpp"
#include "vls/music.hpp"
#include "vls/processor.hpp"
#include "vls/rules.hpp"
#include "vls/world.hpp"
#include "wav.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace vls {

namespace {

struct J {
    cJSON* p;
    explicit J(cJSON* x) : p(x) {}
    ~J() { cJSON_Delete(p); }
    J(const J&) = delete;
};

const cJSON* arg(const cJSON* a, const char* k) {
    return a && cJSON_IsObject(a) ? cJSON_GetObjectItemCaseSensitive(a, k) : nullptr;
}
std::string sarg(const cJSON* a, const char* k, const std::string& d = "") {
    const cJSON* v = arg(a, k);
    return v && cJSON_IsString(v) && v->valuestring ? v->valuestring : d;
}
/* the instance a verb names: `instance`, or the 0.1 `slot` */
std::string iarg(const cJSON* a) {
    std::string s = sarg(a, "instance");
    return s.empty() ? sarg(a, "slot") : s;
}
double narg(const cJSON* a, const char* k, double d) {
    const cJSON* v = arg(a, k);
    if (v && cJSON_IsNumber(v)) return v->valuedouble;
    if (v && cJSON_IsString(v) && v->valuestring && *v->valuestring) {
        char* e = nullptr;
        double x = std::strtod(v->valuestring, &e);
        if (e != v->valuestring) return x;
    }
    return d;
}
bool barg(const cJSON* a, const char* k, bool d) {
    const cJSON* v = arg(a, k);
    if (v && cJSON_IsBool(v)) return cJSON_IsTrue(v);
    if (v && cJSON_IsNumber(v)) return v->valuedouble != 0;
    return d;
}

std::string read_text(const std::string& path, bool& ok) {
    std::ifstream in(utf8_path(path), std::ios::binary);
    ok = (bool)in;
    std::ostringstream ss;
    if (in) ss << in.rdbuf();
    return ss.str();
}

cJSON* strings(const std::vector<std::string>& v) {
    cJSON* a = cJSON_CreateArray();
    for (const std::string& s : v) cJSON_AddItemToArray(a, cJSON_CreateString(s.c_str()));
    return a;
}

const char* kVerbs[][4] = {
    // name, arguments, effect, summary
    {"version", "{}", "none", "the library's version"},
    {"describe", "{}", "none", "this table, and the processor kinds, as data"},
    {"devices", "{}", "none", "every output device of every backend, and the backends"},
    {"open", "{backend?, device?, sample_rate?, buffer_frames?, channels?}", "device",
     "open an output device (default: the best available) and start pulling the engine; `channels` sets the engine's output channel count first"},
    {"close", "{}", "device", "stop and release the device"},
    {"define", "{patch, snapshot | path, base_dir?}", "file",
     "define (or redefine) a patch, a template; redefining live-replaces every instance of it"},
    {"forget", "{patch}", "none", "drop a patch's definition (playing instances keep theirs)"},
    {"patches", "{}", "none", "the defined patches"},
    {"spawn", "{instance, patch, clock?: transport|free, autostart?, active?, gain?, group?, locals?: {name: value}}", "none",
     "start an instance of a patch, with its own clock and local controls"},
    {"despawn", "{instance}", "none", "release an instance; its tail rings, then it is gone"},
    {"instances", "{}", "none", "the playing instances"},
    {"load", "{slot, snapshot | path, base_dir?, autostart?}", "file",
     "the 0.1 verb: define a patch and spawn one transport-clocked instance, both named `slot`"},
    {"unload", "{slot}", "none", "the 0.1 verb: despawn and forget"},
    {"slots", "{}", "none", "the 0.1 name for `instances`"},
    {"play", "{}", "none", "start the transport: every autostart transport-clocked instance from its top, in lock step"},
    {"stop", "{}", "none", "stop the transport; its instances release, free-clocked ones carry on"},
    {"seek", "{seconds}", "none", "move every running transport-clocked instance to this place in its cycle"},
    {"tempo", "{bpm, beats_per_bar?}", "none", "the transport's tempo (quantization follows it)"},
    {"cue", "{instance, action: start|stop, at: now|1/16|1/8|beat|bar}", "none",
     "start or stop one instance on a musical boundary (sections that change on the bar)"},
    {"gain", "{instance, value}", "none", "an instance's gain, ramped"},
    {"active", "{instance, value}", "none", "false = virtual: no CPU, its clock still running; true brings it back where it would be"},
    {"place", "{instance, gains: [L→ch0, R→ch0, L→ch1, …]}", "none", "an instance's 2×channels placement matrix, ramped"},
    {"local", "{instance, control, value}", "none", "set (declaring if new) a control local to one instance; it shadows the global"},
    {"assign", "{instance, group}", "none", "put an instance in a group"},
    {"send", "{instance, bus, level}", "none", "send some of an instance's sound to a bus (an instance whose patch starts with an `input` node)"},
    {"group", "{name, gain}", "none", "a group's gain, ramped (declares it)"},
    {"master", "{value}", "none", "the master gain, ramped"},
    {"declare", "{control, default?, min?, max?, smooth?}", "none", "declare a global control"},
    {"set", "{control, value}", "none", "set a global control; smoothed per block"},
    {"controls", "{}", "none", "every global control and its value"},
    {"event", "{name, instance?, velocity?, pitch?, pan?}", "none",
     "an event: every event-in listening (or one instance's) plays a note, quantized to the transport"},
    {"events", "{}", "none", "every event name a defined patch listens for"},
    {"tone", "{hz?, seconds?, gain?}", "device", "a test sine on channels 0/1: can this device make sound?"},
    {"status", "{}", "none", "transport, instances, groups, per-channel peaks since the last status, device"},
    {"render", "{path, slots?, loop?, seconds?, sample_rate?}", "file",
     "render defined patches offline (stereo WAV, as lock-step instances); `loop` makes a seamless cycle"},
};

} // namespace

struct Out {
    bool ok = true;
    std::string error;
    cJSON* data = nullptr;
    std::vector<std::string> warnings;
};

static Out fail(std::string e) {
    Out o;
    o.ok = false;
    o.error = std::move(e);
    return o;
}

struct SessionVerbs {
    static cJSON* report_json(const LoadReport& r) {
        cJSON* d = cJSON_CreateObject();
        cJSON_AddNumberToObject(d, "sources", r.sources);
        cJSON_AddNumberToObject(d, "nodes", r.nodes);
        cJSON_AddNumberToObject(d, "outputs", r.outputs);
        cJSON_AddNumberToObject(d, "bindings", r.bindings);
        cJSON_AddNumberToObject(d, "triggers", r.triggers);
        cJSON_AddNumberToObject(d, "cycle_s", r.cycle_s);
        cJSON_AddItemToObject(d, "controls", strings(r.controls));
        cJSON_AddItemToObject(d, "events", strings(r.events));
        return d;
    }

    /* `snapshot` (object or text) or `path`; fills json and base dir */
    static bool snapshot_arg(const cJSON* a, std::string& json, std::string& base, std::string& err) {
        base = sarg(a, "base_dir");
        const cJSON* snap = arg(a, "snapshot");
        if (snap && cJSON_IsObject(snap)) {
            char* t = cJSON_PrintUnformatted(snap);
            json = t ? t : "";
            cJSON_free(t);
            return true;
        }
        if (snap && cJSON_IsString(snap)) {
            json = snap->valuestring;
            return true;
        }
        const std::string path = sarg(a, "path");
        if (path.empty()) { err = "give a `snapshot` (object or JSON text) or a `path`"; return false; }
        bool ok = false;
        json = read_text(path, ok);
        if (!ok) { err = "cannot read '" + path + "'"; return false; }
        if (base.empty()) base = path_utf8(utf8_path(path).parent_path());
        return true;
    }

    static void remember(Session& s, const std::string& patch, const std::string& json, const std::string& base) {
        for (auto& [n, src] : s.sources_)
            if (n == patch) { src = {json, base}; return; }
        s.sources_.push_back({patch, {json, base}});
    }

    static Out run(Session& s, const std::string& verb, const cJSON* a) {
        Engine& e = s.engine_;
        Out o;
        if (verb.rfind("music.", 0) == 0 || verb.rfind("theory.", 0) == 0) {
            std::string err;
            cJSON* data = nullptr;
            if (!s.music().dispatch(verb, a, data, err)) return fail(err);
            o.data = data;
            return o;
        }
        if (verb.rfind("rules.", 0) == 0) return rules_verb(s, verb.substr(6), a);
        if (verb == "world.event" || verb == "soundscape.event") {   // the world's events reach its rules too
            s.rules().on_event(sarg(a, "name"), (float)narg(a, "velocity", -1), (float)narg(a, "pitch", 0));
        }
        if (verb.rfind("leitmotif.", 0) == 0 ||
            verb == "soundscape.add_motif" || verb == "soundscape.set_motif_transition" || verb == "soundscape.set_motif_state" ||
            verb == "soundscape.addMotif" || verb == "soundscape.setMotifTransition" || verb == "soundscape.setMotifState") {
            cJSON* data = nullptr;
            std::string err;
            std::vector<std::string> warns;
            if (!s.leitmotif().dispatch(verb, a, data, err, warns)) return fail(err);
            o.data = data;
            o.warnings = warns;
            return o;
        }
        if (verb.rfind("composition.", 0) == 0 || verb.rfind("song.", 0) == 0 || verb.rfind("soundscape.", 0) == 0) {
            cJSON* data = nullptr;
            std::string err;
            std::vector<std::string> warns;
            if (!s.composition().dispatch(verb, a, data, err, warns)) return fail(err);
            o.data = data;
            o.warnings = warns;
            return o;
        }
        if (verb.rfind("world.", 0) == 0) {
            World& w = s.world();
            std::string err;
            cJSON* data = nullptr;
            std::vector<std::string> warns;
            if (!w.dispatch(verb.substr(6), a, data, err, warns)) return fail(err);
            o.data = data;
            o.warnings = warns;
            return o;
        }
        if (verb == "version") {
            o.data = cJSON_CreateObject();
            cJSON_AddStringToObject(o.data, "version", kVersion);
            return o;
        }
        if (verb == "describe") {
            o.data = cJSON_Parse(Session::describe().c_str());
            return o;
        }
        if (verb == "devices") {
            o.data = cJSON_CreateObject();
            cJSON* bs = cJSON_AddArrayToObject(o.data, "backends");
            for (Backend* b : backends()) {
                cJSON* x = cJSON_CreateObject();
                cJSON_AddStringToObject(x, "name", b->name().c_str());
                cJSON_AddBoolToObject(x, "first_party", b->first_party());
                cJSON_AddBoolToObject(x, "available", b->available());
                cJSON_AddItemToArray(bs, x);
            }
            cJSON* ds = cJSON_AddArrayToObject(o.data, "devices");
            for (const DeviceInfo& d : list_devices()) {
                cJSON* x = cJSON_CreateObject();
                cJSON_AddStringToObject(x, "backend", d.backend.c_str());
                cJSON_AddStringToObject(x, "id", d.id.c_str());
                cJSON_AddStringToObject(x, "name", d.name.c_str());
                cJSON_AddBoolToObject(x, "default", d.is_default);
                cJSON_AddItemToArray(ds, x);
            }
            return o;
        }
        if (verb == "open") {
            StreamRequest r;
            r.backend = sarg(a, "backend");
            r.device = sarg(a, "device");
            r.sample_rate = (int)narg(a, "sample_rate", 0);
            r.buffer_frames = (int)narg(a, "buffer_frames", 0);
            const int ch = (int)narg(a, "channels", 0);
            if (ch > 0) {
                s.close_device();
                e.set_channels(ch);
            }
            std::string err;
            if (!s.open_device(r, err)) return fail(err);
            o.data = device_json(s);
            return o;
        }
        if (verb == "close") {
            s.close_device();
            return o;
        }
        if (verb == "define") {
            const std::string patch = sarg(a, "patch");
            if (patch.empty()) return fail("define needs a `patch` name");
            std::string json, base, err;
            if (!snapshot_arg(a, json, base, err)) return fail(err);
            LoadReport rep = e.define(patch, json, base);
            if (!rep.ok) return fail(rep.error);
            remember(s, patch, json, base);
            o.warnings = rep.warnings;
            o.data = report_json(rep);
            cJSON_AddStringToObject(o.data, "patch", patch.c_str());
            return o;
        }
        if (verb == "forget") {
            if (!e.forget(sarg(a, "patch"))) return fail("no patch named '" + sarg(a, "patch") + "'");
            return o;
        }
        if (verb == "patches") { o.data = strings(e.patches()); return o; }
        if (verb == "spawn") {
            const std::string inst = iarg(a), patch = sarg(a, "patch");
            if (inst.empty() || patch.empty()) return fail("spawn needs an `instance` name and a `patch`");
            SpawnOptions opt;
            const std::string clock = sarg(a, "clock", "transport");
            if (clock == "free") opt.clock = Clock::Free;
            else if (clock != "transport") return fail("spawn `clock` is transport or free");
            opt.autostart = barg(a, "autostart", true);
            opt.active = barg(a, "active", true);
            opt.gain = (float)narg(a, "gain", 1);
            opt.group = sarg(a, "group");
            const cJSON* l = nullptr;
            cJSON_ArrayForEach(l, arg(a, "locals")) {
                if (l->string && cJSON_IsNumber(l)) opt.locals.push_back({l->string, (float)l->valuedouble});
            }
            LoadReport rep = e.spawn(inst, patch, opt);
            if (!rep.ok) return fail(rep.error);
            o.warnings = rep.warnings;
            o.data = report_json(rep);
            cJSON_AddStringToObject(o.data, "instance", inst.c_str());
            return o;
        }
        if (verb == "despawn") {
            if (!e.despawn(iarg(a))) return fail("no instance named '" + iarg(a) + "'");
            return o;
        }
        if (verb == "instances" || verb == "slots") { o.data = strings(e.instances()); return o; }
        if (verb == "load") {
            const std::string slot = sarg(a, "slot", "main");
            std::string json, base, err;
            if (!snapshot_arg(a, json, base, err)) return fail(err);
            if (arg(a, "autostart")) e.set_autostart(slot, barg(a, "autostart", true));
            LoadReport rep = e.load(slot, json, base);
            if (!rep.ok) return fail(rep.error);
            remember(s, slot, json, base);
            o.warnings = rep.warnings;
            o.data = report_json(rep);
            cJSON_AddStringToObject(o.data, "slot", slot.c_str());
            return o;
        }
        if (verb == "unload") {
            const std::string slot = iarg(a);
            if (!e.unload(slot)) return fail("no slot named '" + slot + "' is loaded");
            for (size_t i = 0; i < s.sources_.size(); ++i)
                if (s.sources_[i].first == slot) { s.sources_.erase(s.sources_.begin() + (long)i); break; }
            return o;
        }
        if (verb == "play") { e.play(); return o; }
        if (verb == "stop") { e.stop(); return o; }
        if (verb == "seek") { e.seek(narg(a, "seconds", 0)); return o; }
        if (verb == "tempo") {
            const double bpm = narg(a, "bpm", 0);
            if (bpm <= 0) return fail("tempo needs a positive `bpm`");
            e.set_tempo(bpm, (int)narg(a, "beats_per_bar", 0));
            return o;
        }
        if (verb == "cue") {
            const std::string inst = iarg(a);
            const std::string act = sarg(a, "action", "start");
            if (act != "start" && act != "stop") return fail("cue `action` is start or stop");
            Quantize q;
            if (!parse_quantize(sarg(a, "at", "bar"), q)) return fail("cue `at` is one of now, 1/16, 1/8, beat, bar");
            if (!e.cue(inst, act == "start", q)) return fail("no instance named '" + inst + "'");
            return o;
        }
        if (verb == "gain") {
            if (!e.set_gain(iarg(a), (float)narg(a, "value", 1))) return fail("no instance named '" + iarg(a) + "'");
            return o;
        }
        if (verb == "active") {
            if (!e.set_active(iarg(a), barg(a, "value", true))) return fail("no instance named '" + iarg(a) + "'");
            return o;
        }
        if (verb == "place") {
            std::vector<float> g;
            const cJSON* x = nullptr;
            cJSON_ArrayForEach(x, arg(a, "gains")) g.push_back(cJSON_IsNumber(x) ? (float)x->valuedouble : 0.0f);
            if (!e.set_matrix(iarg(a), g)) return fail("no instance named '" + iarg(a) + "'");
            return o;
        }
        if (verb == "local") {
            const std::string c = sarg(a, "control");
            if (c.empty()) return fail("local needs a `control` name");
            if (!e.set_local(iarg(a), c, (float)narg(a, "value", 0)))
                return fail("no instance named '" + iarg(a) + "' (or it has no room for another local)");
            return o;
        }
        if (verb == "assign") {
            if (!e.set_group(iarg(a), sarg(a, "group"))) return fail("no instance named '" + iarg(a) + "'");
            return o;
        }
        if (verb == "send") {
            if (!e.set_send(iarg(a), sarg(a, "bus"), (float)narg(a, "level", 1)))
                return fail("no instance '" + iarg(a) + "' or bus '" + sarg(a, "bus") + "' (or no room for a fifth send)");
            return o;
        }
        if (verb == "group") {
            const std::string g = sarg(a, "name");
            if (g.empty()) return fail("group needs a `name`");
            if (!e.set_group_gain(g, (float)narg(a, "gain", 1))) return fail("no room for another group");
            return o;
        }
        if (verb == "master") { e.set_master((float)narg(a, "value", 1)); return o; }
        if (verb == "declare") {
            const std::string name = sarg(a, "control");
            if (name.empty()) return fail("declare needs a `control` name");
            int id = e.declare_control(name, (float)narg(a, "default", 0), (float)narg(a, "min", 0),
                                       (float)narg(a, "max", 1), (float)narg(a, "smooth", 0.05));
            if (id < 0) return fail("no room for another control");
            o.data = cJSON_CreateObject();
            cJSON_AddNumberToObject(o.data, "id", id);
            return o;
        }
        if (verb == "set") {
            const std::string name = sarg(a, "control");
            if (!e.set_control(name, (float)narg(a, "value", 0)))
                return fail("no control named '" + name + "' (declare it, or define a patch that reads it)");
            return o;
        }
        if (verb == "controls") {
            o.data = cJSON_CreateArray();
            for (const ControlInfo& c : e.controls()) {
                cJSON* x = cJSON_CreateObject();
                cJSON_AddStringToObject(x, "control", c.name.c_str());
                cJSON_AddNumberToObject(x, "value", c.value);
                cJSON_AddNumberToObject(x, "min", c.min);
                cJSON_AddNumberToObject(x, "max", c.max);
                cJSON_AddNumberToObject(x, "smooth", c.smooth_s);
                cJSON_AddItemToArray(o.data, x);
            }
            return o;
        }
        if (verb == "event") {
            const std::string name = sarg(a, "name"), inst = iarg(a);
            const float v = (float)narg(a, "velocity", -1), p = (float)narg(a, "pitch", 0), pan = (float)narg(a, "pan", 0);
            // an event is the world's: the rules hear it whether or not a patch listens
            const int ruled = inst.empty() ? s.rules().on_event(name, v, p) : 0;
            const bool ok = (inst.empty() ? e.send_event(name, v, p, pan) : e.send_event_to(inst, name, v, p, pan)) || ruled > 0;
            if (!ok)
                return fail(inst.empty() ? "no defined patch listens for event '" + name + "'"
                                         : "no instance '" + inst + "', or nothing listens for '" + name + "'");
            return o;
        }
        if (verb == "events") { o.data = strings(e.events()); return o; }
        if (verb == "tone") {
            e.tone((float)narg(a, "hz", 440), (float)narg(a, "seconds", 1), (float)narg(a, "gain", 0.25));
            if (!s.device_open()) o.warnings.push_back("no device is open: the tone plays into nothing");
            return o;
        }
        if (verb == "status") {
            Status st = e.status();
            o.data = cJSON_CreateObject();
            cJSON_AddBoolToObject(o.data, "playing", st.playing);
            cJSON_AddNumberToObject(o.data, "transport_s", st.transport_s);
            cJSON_AddNumberToObject(o.data, "bpm", st.bpm);
            cJSON_AddNumberToObject(o.data, "beats_per_bar", st.beats_per_bar);
            cJSON_AddNumberToObject(o.data, "sample_rate", st.sample_rate);
            cJSON_AddNumberToObject(o.data, "channels", st.channels);
            cJSON_AddNumberToObject(o.data, "voices", st.active_voices);
            cJSON_AddNumberToObject(o.data, "master", st.master);
            cJSON_AddNumberToObject(o.data, "peak_l", st.peak_l);
            cJSON_AddNumberToObject(o.data, "peak_r", st.peak_r);
            cJSON* pk = cJSON_AddArrayToObject(o.data, "peaks");
            for (float p : st.peaks) cJSON_AddItemToArray(pk, cJSON_CreateNumber(p));
            cJSON_AddNumberToObject(o.data, "blocks", (double)st.blocks);
            cJSON* sl = cJSON_AddArrayToObject(o.data, "instances");
            for (const InstanceStatus& x : st.slots) {
                cJSON* j = cJSON_CreateObject();
                cJSON_AddStringToObject(j, "instance", x.name.c_str());
                cJSON_AddStringToObject(j, "patch", x.patch.c_str());
                cJSON_AddStringToObject(j, "clock", x.clock == Clock::Free ? "free" : "transport");
                if (!x.group.empty()) cJSON_AddStringToObject(j, "group", x.group.c_str());
                cJSON_AddBoolToObject(j, "running", x.running);
                cJSON_AddBoolToObject(j, "active", x.active);
                cJSON_AddNumberToObject(j, "position_s", x.position_s);
                cJSON_AddNumberToObject(j, "cycle_s", x.cycle_s);
                cJSON_AddNumberToObject(j, "gain", x.gain);
                cJSON_AddNumberToObject(j, "peak_l", x.peak_l);
                cJSON_AddNumberToObject(j, "peak_r", x.peak_r);
                cJSON_AddItemToArray(sl, j);
            }
            cJSON* gs = cJSON_AddArrayToObject(o.data, "groups");
            for (const GroupStatus& g : st.groups) {
                cJSON* j = cJSON_CreateObject();
                cJSON_AddStringToObject(j, "group", g.name.c_str());
                cJSON_AddNumberToObject(j, "gain", g.gain);
                cJSON_AddNumberToObject(j, "level", g.level);
                cJSON_AddItemToArray(gs, j);
            }
            cJSON_AddItemToObject(o.data, "device", device_json(s));
            return o;
        }
        if (verb == "render") {
            const std::string path = sarg(a, "path");
            if (path.empty()) return fail("render needs a `path` for the WAV");
            std::vector<std::pair<std::string, std::string>> snaps;
            std::string base;
            const cJSON* want = arg(a, "slots");
            for (auto& [n, src] : s.sources_) {
                bool take = !want;
                const cJSON* w = nullptr;
                cJSON_ArrayForEach(w, want) if (cJSON_IsString(w) && n == w->valuestring) take = true;
                if (!take) continue;
                snaps.push_back({n, src.snapshot});
                if (base.empty()) base = src.base_dir;
            }
            if (snaps.empty()) return fail("nothing to render: define or load a patch first");
            const int sr = (int)narg(a, "sample_rate", 44100);
            std::vector<float> pcm;
            std::string err;
            if (!Engine::render_offline(snaps, base, sr, barg(a, "loop", false), narg(a, "seconds", 0), pcm, err, &o.warnings))
                return fail(err);
            if (!write_wav(path, pcm, 2, sr, err)) return fail(err);
            float peak = 0;
            for (float x : pcm) peak = std::max(peak, std::fabs(x));
            o.data = cJSON_CreateObject();
            cJSON_AddStringToObject(o.data, "path", path.c_str());
            cJSON_AddNumberToObject(o.data, "seconds", (double)pcm.size() / 2 / sr);
            cJSON_AddNumberToObject(o.data, "sample_rate", sr);
            cJSON_AddNumberToObject(o.data, "peak", peak);
            return o;
        }
        return fail("unknown verb '" + verb + "' (`describe` lists them)");
    }

    static Out rules_verb(Session& s, const std::string& v, const cJSON* a) {
        Rules& r = s.rules();
        Out o;
        const std::string name = sarg(a, "name");
        if (v == "list") {
            o.data = cJSON_CreateArray();
            for (const RuleStatus& st : r.list()) {
                cJSON* j = Rules::to_json(st.spec);
                cJSON_AddStringToObject(j, "source", st.source.c_str());
                cJSON_AddNumberToObject(j, "fired", st.fired);
                cJSON_AddBoolToObject(j, "state", st.state);
                if (!st.last_error.empty()) cJSON_AddStringToObject(j, "last_error", st.last_error.c_str());
                cJSON_AddItemToArray(o.data, j);
            }
            return o;
        }
        if (v == "define") {
            RuleSpec spec;
            std::string err;
            const cJSON* rule = arg(a, "rule");
            if (!Rules::from_json(rule ? rule : a, spec, err)) return fail(err);
            if (!r.define(spec, err)) return fail(err);
            return o;
        }
        if (v == "remove") {
            if (!r.remove(name)) return fail("no client rule named '" + name + "' (a default is disabled, not removed)");
            return o;
        }
        if (v == "reset") {
            if (!r.reset(name)) return fail("no default rule named '" + name + "'");
            return o;
        }
        if (v == "enable") {
            if (!r.enable(name, barg(a, "value", true))) return fail("no rule named '" + name + "'");
            return o;
        }
        if (v == "fire") {
            std::string err;
            if (!r.fire(name, err)) return fail(err);
            return o;
        }
        if (v == "defaults") {
            o.data = cJSON_CreateArray();
            for (const RuleSpec& d : Rules::defaults()) cJSON_AddItemToArray(o.data, Rules::to_json(d));
            return o;
        }
        return fail("unknown rules verb '" + v + "'");
    }

    static cJSON* device_json(Session& s) {
        cJSON* d = cJSON_CreateObject();
        cJSON_AddBoolToObject(d, "open", s.device_open());
        if (s.device_open()) {
            cJSON_AddStringToObject(d, "backend", s.device_backend().c_str());
            cJSON_AddStringToObject(d, "name", s.device_name().c_str());
            cJSON_AddNumberToObject(d, "sample_rate", s.device_rate());
            cJSON_AddNumberToObject(d, "buffer_frames", s.device_buffer());
            cJSON_AddNumberToObject(d, "channels", s.device_channels());
            const std::string f = s.device_fault();
            if (!f.empty()) cJSON_AddStringToObject(d, "fault", f.c_str());
        }
        return d;
    }
};

Session::Session(int sample_rate, int channels) : engine_(sample_rate, channels) {
    rules_ = std::make_unique<Rules>(*this);
    music_ = std::make_unique<Music>(engine_);
    composition_ = std::make_unique<Composition>(*this, engine_);
    leitmotif_ = std::make_unique<Leitmotif>(engine_);
    ticking_ = true;
    ticker_ = std::thread([this] {
        auto last = std::chrono::steady_clock::now();
        while (ticking_.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const auto now = std::chrono::steady_clock::now();
            const double dt = std::chrono::duration<double>(now - last).count();
            last = now;
            if (ticking_.load()) tick(dt);
        }
    });
}

Session::~Session() {
    stop_ticker();
    std::lock_guard<std::recursive_mutex> lk(mu_);
    leitmotif_.reset();
    composition_.reset();
    world_.reset();
    rules_.reset();
    music_.reset();
    close_device();
}

void Session::stop_ticker() {
    ticking_ = false;
    if (ticker_.joinable()) ticker_.join();
}

void Session::tick(double dt) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    if (world_ && !composition_->world_paused()) world_->update(dt);
    if (rules_) rules_->tick(dt);
    if (music_) music_->tick(dt);
    if (leitmotif_) leitmotif_->tick(dt);
}

World& Session::world() {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    if (!world_) world_ = std::make_unique<World>(engine_, false);   // the session's ticker drives it
    return *world_;
}

Rules& Session::rules() { return *rules_; }
Music& Session::music() { return *music_; }
Composition& Session::composition() { return *composition_; }
Leitmotif& Session::leitmotif() { return *leitmotif_; }

bool Session::open_device(const StreamRequest& req_in, std::string& err) {
    close_device();
    StreamRequest req = req_in;
    req.channels = engine_.channels();
    Engine* e = &engine_;
    stream_ = open_stream(req, [e](float* out, int frames) { e->process(out, frames); }, err,
                          [e](int rate) { e->set_sample_rate(rate); });
    return stream_ != nullptr;
}

void Session::close_device() {
    if (stream_) {
        stream_->stop();
        stream_.reset();
    }
}

Session::Reply Session::dispatch(const std::string& verb, const std::string& args_json) {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    J a(cJSON_Parse(args_json.empty() ? "{}" : args_json.c_str()));
    Out o;
    if (!a.p || !cJSON_IsObject(a.p)) o = fail("arguments must be a JSON object");
    else o = SessionVerbs::run(*this, verb, a.p);
    J env(cJSON_CreateObject());
    cJSON_AddBoolToObject(env.p, "ok", o.ok);
    cJSON_AddItemToObject(env.p, "data", o.data ? o.data : cJSON_CreateNull());
    if (!o.ok) cJSON_AddStringToObject(env.p, "error", o.error.c_str());
    if (!o.warnings.empty()) {
        cJSON* w = cJSON_AddArrayToObject(env.p, "warnings");
        for (const std::string& x : o.warnings) cJSON_AddItemToArray(w, cJSON_CreateString(x.c_str()));
    }
    char* t = cJSON_PrintUnformatted(env.p);
    Reply r{o.ok, t ? t : "{}"};
    cJSON_free(t);
    if (on_dispatch) on_dispatch(verb, args_json, o.ok, o.error);
    return r;
}

std::string Session::describe() {
    J t(cJSON_CreateObject());
    cJSON_AddStringToObject(t.p, "library", "vls_audio");
    cJSON_AddStringToObject(t.p, "version", kVersion);
    cJSON* vs = cJSON_AddArrayToObject(t.p, "verbs");
    auto add = [&](const std::string& v, const std::string& args, const char* eff, const std::string& sum) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "verb", v.c_str());
        cJSON_AddStringToObject(x, "args", args.c_str());
        cJSON_AddStringToObject(x, "effect", eff);
        cJSON_AddStringToObject(x, "summary", sum.c_str());
        cJSON_AddItemToArray(vs, x);
    };
    for (const auto& v : kVerbs) add(v[0], v[1], v[2], v[3]);
    for (const World::VerbInfo& v : World::verbs()) add("world." + v.verb, v.args, "none", v.summary);
    for (const Music::VerbInfo& v : Music::verbs()) add(v.verb, v.args, "none", v.summary);
    for (const Composition::VerbInfo& v : Composition::verbs()) add(v.verb, v.args, "none", v.summary);
    for (const Leitmotif::VerbInfo& v : Leitmotif::verbs()) add(v.verb, v.args, "none", v.summary);
    add("rules.list", "{}", "none", "every rule: its trigger, condition, verbs, source (default or client), how often it fired");
    add("rules.define", "{name, on: rise|fall|edge|change|while|event, when?, watch?, event?, do: [{verb, args}], undo?, cooldown?, summary?}",
        "none", "define a client rule (a default of the same name is overridden)");
    add("rules.remove", "{name}", "none", "remove a client rule (the default it overrode returns)");
    add("rules.reset", "{name}", "none", "restore a default rule");
    add("rules.enable", "{name, value}", "none", "switch a rule on or off");
    add("rules.fire", "{name}", "none", "run a rule's verbs now");
    add("rules.defaults", "{}", "none", "the library's default rules, as data");
    cJSON* ps = cJSON_AddArrayToObject(t.p, "processors");
    for (const ProcessorInfo& p : processor_kinds()) {
        cJSON* x = cJSON_CreateObject();
        cJSON_AddStringToObject(x, "kind", p.kind.c_str());
        cJSON_AddItemToObject(x, "ports", strings(p.ports));
        cJSON_AddItemToObject(x, "params", strings(p.params));
        cJSON_AddStringToObject(x, "summary", p.summary.c_str());
        cJSON_AddItemToArray(ps, x);
    }
    char* s = cJSON_PrintUnformatted(t.p);
    std::string out = s ? s : "{}";
    cJSON_free(s);
    return out;
}

} // namespace vls
