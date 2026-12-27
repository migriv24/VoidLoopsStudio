/* composition.cpp — the vocabulary layer (see vls/composition.hpp). */
#include "vls/composition.hpp"

#include "cJSON.h"
#include "vls/session.hpp"
#include "vls/world.hpp"

#include <algorithm>

namespace vls {
namespace {

const cJSON* arg(const cJSON* a, const char* k) {
    return a && cJSON_IsObject(a) ? cJSON_GetObjectItemCaseSensitive(a, k) : nullptr;
}
std::string sarg(const cJSON* a, const char* k, const std::string& d = "") {
    const cJSON* v = arg(a, k);
    return v && cJSON_IsString(v) && v->valuestring ? v->valuestring : d;
}
double narg(const cJSON* a, const char* k, double d) {
    const cJSON* v = arg(a, k);
    return v && cJSON_IsNumber(v) ? v->valuedouble : d;
}
bool barg(const cJSON* a, const char* k, bool d) {
    const cJSON* v = arg(a, k);
    if (v && cJSON_IsBool(v)) return cJSON_IsTrue(v);
    if (v && cJSON_IsNumber(v)) return v->valuedouble != 0;
    return d;
}
cJSON* strings(const std::vector<std::string>& v) {
    cJSON* a = cJSON_CreateArray();
    for (const std::string& s : v) cJSON_AddItemToArray(a, cJSON_CreateString(s.c_str()));
    return a;
}
bool has(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}
void erase(std::vector<std::string>& v, const std::string& s) {
    v.erase(std::remove(v.begin(), v.end(), s), v.end());
}

} // namespace

Composition::Composition(Session& session, Engine& engine) : s_(session), e_(engine) {
    compositions_["main"] = {};
}

bool Composition::dispatch(const std::string& verb, const cJSON* a, cJSON*& data,
                           std::string& error, std::vector<std::string>& warnings) {
    if (verb.rfind("soundscape.", 0) == 0) {
        const std::string v = verb.substr(11);   // after "soundscape."
        if (v == "start") {
            s_.world();                          // make the world; the session ticker drives it
            world_paused_ = false;
            data = cJSON_CreateObject();
            cJSON_AddBoolToObject(data, "paused", world_paused_);
            cJSON_AddBoolToObject(data, "shared", world_shared_);
            return true;
        }
        if (v == "stop") {
            world_paused_ = true;
            data = cJSON_CreateObject();
            cJSON_AddBoolToObject(data, "paused", world_paused_);
            return true;
        }
        if (v == "shared") {
            world_shared_ = barg(a, "value", true);
            if (world_shared_)
                warnings.push_back("shared worlds (sync across devices) are not built yet; the flag is recorded");
            data = cJSON_CreateObject();
            cJSON_AddBoolToObject(data, "shared", world_shared_);
            return true;
        }
        if (v == "status") {
            cJSON* w = nullptr;
            std::string werr;
            std::vector<std::string> ww;
            s_.world().dispatch("status", nullptr, w, werr, ww);
            data = cJSON_CreateObject();
            cJSON_AddBoolToObject(data, "paused", world_paused_);
            cJSON_AddBoolToObject(data, "shared", world_shared_);
            cJSON_AddItemToObject(data, "world", w ? w : cJSON_CreateObject());
            return true;
        }
        /* the rest of `soundscape.*` is the world's verb table, under its noun */
        std::vector<std::string> ww;
        if (!s_.world().dispatch(v, a, data, error, ww)) return false;
        warnings = ww;
        return true;
    }

    if (verb.rfind("song.", 0) == 0) {
        const std::string v = verb.substr(5);
        if (v == "new") {
            const std::string name = sarg(a, "name");
            if (name.empty()) { error = "song.new needs a `name`"; return false; }
            if (songs_.count(name)) { error = "a song named '" + name + "' already exists"; return false; }
            Song s;
            const cJSON* ins = arg(a, "instances");
            if (ins && cJSON_IsArray(ins)) {
                const cJSON* x = nullptr;
                cJSON_ArrayForEach(x, ins)
                    if (cJSON_IsString(x) && x->valuestring) s.members.push_back(x->valuestring);
            } else {
                /* a song is what is on the transport: its transport-clocked instances */
                const Status st = e_.status();
                for (const InstanceStatus& x : st.slots)
                    if (x.clock == Clock::Transport) s.members.push_back(x.name);
            }
            s.loop = barg(a, "loop", true);
            songs_[name] = s;
            compositions_[current_composition_].push_back(name);
            current_song_ = name;
            data = cJSON_CreateObject();
            cJSON_AddStringToObject(data, "song", name.c_str());
            cJSON_AddBoolToObject(data, "loop", s.loop);
            cJSON_AddItemToObject(data, "members", strings(s.members));
            return true;
        }
        if (v == "remove") {
            const std::string name = sarg(a, "name");
            if (!songs_.erase(name)) { error = "no song named '" + name + "'"; return false; }
            for (auto& [c, sn] : compositions_) erase(sn, name);
            if (current_song_ == name) current_song_.clear();
            return true;
        }
        if (v == "member") {
            const std::string name = sarg(a, "name");
            const std::string inst = sarg(a, "instance");
            auto it = songs_.find(name);
            if (it == songs_.end()) { error = "no song named '" + name + "'"; return false; }
            if (inst.empty()) { error = "song.member needs an `instance`"; return false; }
            const bool add = barg(a, "value", true);
            if (add && !has(it->second.members, inst)) it->second.members.push_back(inst);
            if (!add) erase(it->second.members, inst);
            data = strings(it->second.members);
            return true;
        }
        if (v == "play") {
            const std::string name = sarg(a, "name", current_song_);
            auto it = songs_.find(name);
            if (it == songs_.end()) { error = "no song named '" + name + "'"; return false; }
            for (const std::string& m : it->second.members)
                if (!e_.exists(m)) warnings.push_back("song member '" + m + "' does not exist (load or spawn it first)");
            current_song_ = name;
            e_.play();
            return true;
        }
        if (v == "stop") {
            current_song_ = sarg(a, "name", current_song_);
            e_.stop();
            return true;
        }
        if (v == "seek") {
            current_song_ = sarg(a, "name", current_song_);
            e_.seek(narg(a, "seconds", 0));
            return true;
        }
        if (v == "tempo") {
            current_song_ = sarg(a, "name", current_song_);
            const double bpm = narg(a, "bpm", 0);
            if (bpm <= 0) { error = "song.tempo needs a positive `bpm`"; return false; }
            e_.set_tempo(bpm, (int)narg(a, "beats_per_bar", 0));
            return true;
        }
        if (v == "loop") {
            const std::string name = sarg(a, "name", current_song_);
            auto it = songs_.find(name);
            if (it == songs_.end()) { error = "no song named '" + name + "'"; return false; }
            it->second.loop = barg(a, "value", true);
            if (!it->second.loop)
                warnings.push_back("`loop: false` (a bounded, once-through song) is recorded but not built yet; the transport loops");
            data = cJSON_CreateObject();
            cJSON_AddBoolToObject(data, "loop", it->second.loop);
            return true;
        }
        if (v == "list") {
            data = cJSON_CreateArray();
            for (const auto& [n, s] : songs_) {
                cJSON* j = cJSON_CreateObject();
                cJSON_AddStringToObject(j, "song", n.c_str());
                cJSON_AddBoolToObject(j, "loop", s.loop);
                cJSON_AddBoolToObject(j, "current", n == current_song_);
                cJSON_AddItemToObject(j, "members", strings(s.members));
                cJSON_AddItemToArray(data, j);
            }
            return true;
        }
        error = "unknown song verb '" + v + "'";
        return false;
    }

    if (verb.rfind("composition.", 0) == 0) {
        const std::string v = verb.substr(12);
        if (v == "new") {
            const std::string name = sarg(a, "name");
            if (name.empty()) { error = "composition.new needs a `name`"; return false; }
            if (compositions_.count(name)) { error = "a composition named '" + name + "' already exists"; return false; }
            compositions_[name] = {};
            current_composition_ = name;
            data = cJSON_CreateObject();
            cJSON_AddStringToObject(data, "composition", name.c_str());
            return true;
        }
        if (v == "remove") {
            const std::string name = sarg(a, "name");
            if (name == "main") { error = "the default composition 'main' cannot be removed"; return false; }
            if (!compositions_.erase(name)) { error = "no composition named '" + name + "'"; return false; }
            if (current_composition_ == name) current_composition_ = "main";
            return true;
        }
        if (v == "set") {
            const std::string name = sarg(a, "name");
            if (!compositions_.count(name)) { error = "no composition named '" + name + "'"; return false; }
            current_composition_ = name;
            data = cJSON_CreateObject();
            cJSON_AddStringToObject(data, "composition", name.c_str());
            return true;
        }
        if (v == "list") {
            data = cJSON_CreateArray();
            for (const auto& [n, sn] : compositions_) {
                cJSON* j = cJSON_CreateObject();
                cJSON_AddStringToObject(j, "composition", n.c_str());
                cJSON_AddBoolToObject(j, "current", n == current_composition_);
                cJSON_AddItemToObject(j, "songs", strings(sn));
                cJSON_AddItemToArray(data, j);
            }
            return true;
        }
        if (v == "status") {
            const std::string name = sarg(a, "name", current_composition_);
            auto it = compositions_.find(name);
            if (it == compositions_.end()) { error = "no composition named '" + name + "'"; return false; }
            data = cJSON_CreateObject();
            cJSON_AddStringToObject(data, "composition", name.c_str());
            cJSON_AddItemToObject(data, "songs", strings(it->second));
            cJSON_AddBoolToObject(data, "shared", world_shared_);
            cJSON_AddBoolToObject(data, "paused", world_paused_);
            return true;
        }
        error = "unknown composition verb '" + v + "'";
        return false;
    }

    error = "unknown verb '" + verb + "' (`describe` lists them)";
    return false;
}

const std::vector<Composition::VerbInfo>& Composition::verbs() {
    static const std::vector<VerbInfo> v = {
        {"composition.new", "{name}", "declare a composition (a container: one world and its songs)"},
        {"composition.remove", "{name}", "remove a composition (the default 'main' cannot be removed)"},
        {"composition.set", "{name}", "make a composition current; new songs land in it"},
        {"composition.list", "{}", "every composition, which is current, and its songs"},
        {"composition.status", "{name?}", "the current (or named) composition: songs, shared, paused"},
        {"song.new", "{name, instances?: [names], loop?}", "declare a song (transport-anchored): by default it adopts the transport's instances; loop? true"},
        {"song.remove", "{name}", "remove a song (its instances stay loaded)"},
        {"song.member", "{name, instance, value?}", "add (true) or drop (false) one of a song's instances"},
        {"song.play", "{name?}", "play a song: the transport starts; its members run in lock step (one transport, shared by all songs)"},
        {"song.stop", "{name?}", "stop the transport"},
        {"song.seek", "{name?, seconds}", "move the transport to a place in the song's cycle"},
        {"song.tempo", "{name?, bpm, beats_per_bar?}", "the transport's tempo"},
        {"song.loop", "{name?, value}", "true = looping (the default); false = once-through (recorded, not built yet)"},
        {"song.list", "{}", "every song: its instances, loop, which is current"},
        {"soundscape.start", "{}", "begin (or resume) the soundscape: the world runs on the session ticker"},
        {"soundscape.stop", "{}", "pause the soundscape's world (placements freeze; sound keeps playing)"},
        {"soundscape.shared", "{value}", "the sync-topology flag (shared world; sync itself is not built yet)"},
        {"soundscape.status", "{}", "the world's listeners and emitters, plus shared and paused"},
        /* the world's verbs, under the soundscape noun */
        {"soundscape.listener", "{id, hearing?, width?, binaural?, pos?, forward?, up?, attached?, layout?, first_channel?, speakers?, gain?}", "add or replace a listener"},
        {"soundscape.listener.remove", "{id}", "remove a listener"},
        {"soundscape.emitter", "{id, patch, pos?, gain?, group?, spatial?, min_distance?, max_distance?, rolloff?, model?, spread?, priority?, props?, sends?, clock?}", "put something that makes sound into the world"},
        {"soundscape.emitter.remove", "{id}", "take an emitter out"},
        {"soundscape.move", "{emitter | listener, pos, forward?, up?}", "move an emitter or a listener"},
        {"soundscape.prop", "{emitter, name, value}", "set one of an emitter's properties"},
        {"soundscape.event", "{emitter, name, velocity?, pitch?}", "an event at one emitter"},
        {"soundscape.send", "{emitter, bus, level}", "send some of an emitter's sound to a bus emitter"},
        {"soundscape.set", "{property, value}", "a property of the whole world"},
        {"soundscape.group", "{name, gain}", "a group's base gain"},
        {"soundscape.duck", "{trigger, target, depth_db?, threshold?, attack?, release?}", "when the trigger group is heard, press the target group down"},
        {"soundscape.budget", "{voices, threshold?}", "at most `voices` emitters render; the rest go virtual"},
        {"soundscape.update", "{dt?}", "recompute placements, perceptions, the budget and ducking now"},
    };
    return v;
}

} // namespace vls
