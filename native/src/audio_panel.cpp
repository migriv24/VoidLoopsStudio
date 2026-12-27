/* native/src/audio_panel.cpp — see audio_panel.hpp. */
#include "audio_panel.hpp"

#include "compile.hpp"

#include "cJSON.h"
#include "vls/world.hpp"
#include "voidmaiz/embed.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace vls {
namespace {

std::string quote(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o + "\"";
}

std::string num(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}

/* The `data` object of a session envelope, as JSON text ("" when none). */
std::string env_data(const std::string& json) {
    cJSON* r = cJSON_Parse(json.c_str());
    if (!r) return {};
    cJSON* d = cJSON_GetObjectItemCaseSensitive(r, "data");
    char* t = d ? cJSON_PrintUnformatted(d) : nullptr;
    std::string s = t ? t : "";
    cJSON_free(t);
    cJSON_Delete(r);
    return s;
}

/* A level meter: a bar from 0 to full scale, amber, red near clipping. */
void meter(const char* id, float v, float w, float h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(w, h));
    const float db = v > 1e-5f ? 20.0f * std::log10(v) : -100.0f;
    const float t = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);   // -60 dB .. 0 dB
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(40, 40, 46, 255));
    const ImU32 col = v > 0.98f ? IM_COL32(220, 70, 60, 255) : IM_COL32(230, 160, 60, 255);
    dl->AddRectFilled(p, ImVec2(p.x + w * t, p.y + h), col);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%.1f dBFS", db);
}

} // namespace

AudioPanel::AudioPanel() {
    session_.on_dispatch = [this](const std::string& v, const std::string& args, bool ok, const std::string& err) {
        // the panel polls these, and a drag moves an emitter every frame (logged once, at the drop)
        if (v == "status" || v == "controls" || v == "events" || v == "world.status" || v == "world.move") return;
        if (v == "rules.list" || v == "music.status") return;
        std::string a = args.size() > 160 ? args.substr(0, 157) + "..." : args;
        std::lock_guard<std::mutex> lk(pending_mu_);   // any thread: a rule fires on the ticker
        pending_log_.push_back({ok ? "audio" : "error", v + " " + a, ok ? "ok" : err});
    };
}

AudioPanel::~AudioPanel() { session_.close_device(); }

std::string AudioPanel::verb(const std::string& v, const std::string& args) {
    Session::Reply r = session_.dispatch(v, args);
    if (!r.ok) {
        const size_t at = r.json.find("\"error\":\"");
        error_ = at == std::string::npos ? "failed" : r.json.substr(at + 9, r.json.find('"', at + 9) - at - 9);
    }
    return r.json;
}

void AudioPanel::refresh_devices() { devices_ = list_devices(); }

bool AudioPanel::ensure_device() {
    if (session_.device_open()) return true;
    std::string args = "{}";
    if (device_ >= 0 && device_ < (int)devices_.size())
        args = "{\"backend\":" + quote(devices_[device_].backend) + ",\"device\":" + quote(devices_[device_].id) + "}";
    Session::Reply r = session_.dispatch("open", args);
    if (!r.ok) error_ = "no output device opened";
    return r.ok;
}

bool AudioPanel::load(const std::string& state_json) {
    CompileResult c = compile_snapshot(state_json);
    if (!c.ok) {
        error_ = c.error;
        if (log) log("error", "compile", c.error);
        return false;
    }
    patch_ = c.patch;
    Session::Reply r = session_.dispatch("load", "{\"slot\":" + quote(patch_) + ",\"snapshot\":" + c.snapshot + "}");
    if (!r.ok) {
        error_ = "the engine refused the patch";
        return false;
    }
    error_.clear();
    controls_ = session_.engine().controls();
    events_ = session_.engine().events();
    return true;
}

void AudioPanel::play(const std::string& state_json) {
    if (devices_.empty()) refresh_devices();
    if (!load(state_json)) return;
    if (!ensure_device()) return;
    verb("play");
    playing_ = true;
    dirty_ = false;
}

void AudioPanel::stop() {
    verb("stop");
    playing_ = false;
}

void AudioPanel::tick(const std::function<std::string()>& state, double now) {
    now_ = now;
    {
        std::vector<std::array<std::string, 3>> got;
        {
            std::lock_guard<std::mutex> lk(pending_mu_);
            got.swap(pending_log_);
        }
        if (log)
            for (auto& l : got) log(l[0], l[1], l[2]);
    }
    if (playing_ && dirty_ && now - last_compile_ > 0.12) {   // live edits, at most ~8 a second
        dirty_ = false;
        last_compile_ = now;
        load(state());
    }
    if (now - status_at_ > 0.05) {
        status_at_ = now;
        status_ = session_.engine().status();
        // meters fall smoothly; peaks jump
        meter_l_ = std::max(status_.peak_l, meter_l_ * 0.82f);
        meter_r_ = std::max(status_.peak_r, meter_r_ * 0.82f);
        const std::string fault = session_.device_fault();
        if (!fault.empty() && error_ != fault) {
            error_ = fault;
            if (log) log("error", "device", fault);
        }
    }
}

void AudioPanel::draw_transport(const std::function<std::string()>& state) {
    if (ImGui::SmallButton(playing_ ? "stop##t" : "play##t")) {
        if (playing_) stop();
        else play(state());
    }
    ImGui::SameLine();
    const SlotStatus* s = nullptr;
    for (const SlotStatus& x : status_.slots)
        if (x.name == patch_) s = &x;
    if (s && s->cycle_s > 0) ImGui::Text("%5.2f / %.2f s", s->position_s, s->cycle_s);
    else ImGui::TextDisabled(playing_ ? "playing" : "stopped");
    ImGui::SameLine();
    meter("##ml", meter_l_, 60, ImGui::GetTextLineHeight() * 0.45f);
    ImGui::SameLine(0, 2);
    meter("##mr", meter_r_, 60, ImGui::GetTextLineHeight() * 0.45f);
    if (!error_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.9f, 0.4f, 0.35f, 1), "%s", error_.c_str());
    }
}

void AudioPanel::draw_world(const std::function<std::string()>& state) {
    World& w = session_.world();
    if (w.listeners().empty()) verb("world.listener", "{\"id\":\"you\",\"pos\":[0,0,0],\"layout\":\"stereo\"}");
    if (ImGui::SmallButton("add emitter")) {
        if (patch_.empty() || !load(state())) {
            if (error_.empty()) error_ = "compile the patch first (play once)";
        } else if (ensure_device()) {
            const double a = next_emitter_ * 2.399;   // the golden angle: emitters fan out
            const double r = 4.0 + 2.0 * (next_emitter_ % 4);
            char args[256];
            std::snprintf(args, sizeof args,
                          "{\"id\":\"e%d\",\"patch\":%s,\"pos\":[%.2f,0,%.2f],\"max_distance\":%.1f}",
                          next_emitter_, quote(patch_).c_str(), r * std::sin(a), r * std::cos(a), world_range_ * 2.0);
            verb("world.emitter", args);
            ++next_emitter_;
        }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::SliderFloat("##range", &world_range_, 5.0f, 200.0f, "range %.0f m", ImGuiSliderFlags_Logarithmic);

    const float side = std::max(120.0f, std::min(ImGui::GetContentRegionAvail().x, 260.0f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##worldmap", ImVec2(side, side), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 c(p0.x + side / 2, p0.y + side / 2);
    const float k = side / 2 / world_range_;   // pixels per metre
    auto to_px = [&](const Vec3& v) { return ImVec2(c.x + (float)v.x * k, c.y - (float)v.z * k); };
    auto to_world = [&](ImVec2 m) { return Vec3{(m.x - c.x) / k, 0, -(m.y - c.y) / k}; };
    dl->AddRectFilled(p0, ImVec2(p0.x + side, p0.y + side), IM_COL32(26, 26, 32, 255));
    for (float ring = 5; ring < world_range_; ring *= 2)
        dl->AddCircle(c, ring * k, IM_COL32(60, 60, 70, 255), 48);
    // you: a triangle facing +z (up the map)
    dl->AddTriangleFilled(ImVec2(c.x, c.y - 7), ImVec2(c.x - 5, c.y + 5), ImVec2(c.x + 5, c.y + 5), IM_COL32(230, 160, 60, 255));

    const std::vector<EmitterStatus> ems = w.emitters();
    std::string hover_id;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    for (const EmitterStatus& e : ems) {
        const ImVec2 p = to_px(e.pos);
        const bool near = std::hypot(mouse.x - p.x, mouse.y - p.y) < 8;
        if (near && hovered) hover_id = e.id;
        const ImU32 col = e.active ? IM_COL32(120, 200, 160, 255) : IM_COL32(90, 90, 100, 255);
        dl->AddCircleFilled(p, near ? 6.0f : 4.5f, col);
        dl->AddText(ImVec2(p.x + 7, p.y - 7), IM_COL32(180, 180, 190, 255), e.id.c_str());
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) dragging_ = hover_id;
    if (!dragging_.empty()) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const Vec3 at = to_world(mouse);
            char args[160];
            std::snprintf(args, sizeof args, "{\"emitter\":%s,\"pos\":[%.2f,0,%.2f]}", quote(dragging_).c_str(), at.x, at.z);
            session_.dispatch("world.move", args);   // every frame of a drag: not logged one by one
        } else {
            for (const EmitterStatus& e : ems)
                if (e.id == dragging_) {
                    char args[160];
                    std::snprintf(args, sizeof args, "{\"emitter\":%s,\"pos\":[%.2f,0,%.2f]}", quote(e.id).c_str(), e.pos.x, e.pos.z);
                    if (log) log("audio", std::string("world.move ") + args, "ok");   // the drag, as one command
                }
            dragging_.clear();
        }
    }
    if (hovered && !hover_id.empty() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        verb("world.emitter.remove", "{\"id\":" + quote(hover_id) + "}");
    if (!hover_id.empty()) {
        for (const EmitterStatus& e : ems)
            if (e.id == hover_id)
                ImGui::SetTooltip("%s  %.1f m  %+.0f deg  %s\ndrag: move   right-click: remove", e.id.c_str(), e.distance,
                                  e.azimuth, e.active ? "" : "(virtual)");
    }
    ImGui::TextDisabled("%d emitters - you face up the map", (int)ems.size());
}

void AudioPanel::draw_theory() {
    static const char* keys[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    static const char* modes[] = {"the mood's", "major", "minor", "dorian", "phrygian", "lydian", "mixolydian",
                                  "harmonic-minor", "major-pentatonic", "minor-pentatonic", "blues"};
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##valence", &valence_, -1.0f, 1.0f, "valence %.2f  (sad .. happy)");
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##energy", &energy_, 0.0f, 1.0f, "energy %.2f  (calm .. urgent)");
    const theory::Mood m = theory::mood(valence_, energy_);
    ImGui::TextDisabled("nearest: %s - %s, %s, %.0f BPM", m.name.c_str(), mode_ ? modes[mode_] : m.mode.c_str(),
                        m.progression.c_str(), m.bpm);
    ImGui::SetNextItemWidth(60);
    ImGui::Combo("##key", &key_, keys, IM_ARRAYSIZE(keys));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130);
    ImGui::Combo("##mode", &mode_, modes, IM_ARRAYSIZE(modes));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    ImGui::SliderInt("##bars", &bars_, 1, 16, "%d bars");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60);
    ImGui::InputInt("##seed", &seed_, 0);

    theory::ComposeSpec spec;
    spec.valence = valence_;
    spec.energy = energy_;
    spec.key = keys[key_];
    spec.mode = mode_ ? modes[mode_] : "";
    spec.bars = bars_;
    spec.seed = (uint32_t)std::max(seed_, 1);
    char args[320];
    std::snprintf(args, sizeof args, "{\"valence\":%.3f,\"energy\":%.3f,\"key\":\"%s\",\"mode\":\"%s\",\"bars\":%d,\"seed\":%d}",
                  valence_, energy_, keys[key_], mode_ ? modes[mode_] : "", bars_, std::max(seed_, 1));
    if (ImGui::Button("play as mood music")) {
        if (ensure_device()) verb("music.mood", args);
    }
    ImGui::SameLine();
    if (ImGui::Button("stop")) verb("music.stop", "{\"at\":\"bar\"}");
    auto write = [&](const char* part) {
        theory::Piece p;
        std::string err;
        spec.parts = {part};
        if (!theory::compose(spec, p, err)) { theory_note_ = err; return; }
        if (!write_notes) { theory_note_ = "this shell cannot write notes"; return; }
        theory_note_ = write_notes(p.parts[0].notes, p.bars, err)
                           ? std::string(part) + ": " + std::to_string(p.parts[0].notes.size()) + " notes written (" + p.mood.name + ")"
                           : err;
    };
    ImGui::TextDisabled("write into the selected sequence:");
    if (ImGui::SmallButton("melody")) write("melody");
    ImGui::SameLine();
    if (ImGui::SmallButton("arpeggio")) write("arpeggio");
    ImGui::SameLine();
    if (ImGui::SmallButton("bass")) write("bass");
    ImGui::SameLine();
    if (ImGui::SmallButton("chords")) write("pad");
    ImGui::TextDisabled("motifs (in the music's key):");
    for (size_t i = 0; i < theory::motif_names().size(); ++i) {
        if (i) ImGui::SameLine();
        const std::string& n = theory::motif_names()[i];
        if (ImGui::SmallButton((n + "##motif").c_str())) {
            if (ensure_device()) verb("music.motif", "{\"motif\":" + quote(n) + "}");
        }
    }
    if (!theory_note_.empty()) ImGui::TextWrapped("%s", theory_note_.c_str());
}

void AudioPanel::draw_rules() {
    if (rules_at_ < 0 || now_ - rules_at_ > 0.5) {   // the list, twice a second
        rules_at_ = now_;
        rules_json_ = session_.dispatch("rules.list", "{}").json;
    }
    cJSON* env = cJSON_Parse(rules_json_.c_str());
    const cJSON* list = env ? cJSON_GetObjectItemCaseSensitive(env, "data") : nullptr;
    const cJSON* r = nullptr;
    int row = 0;
    cJSON_ArrayForEach(r, list) {
        auto s = [&](const char* k) {
            const cJSON* v = cJSON_GetObjectItemCaseSensitive(r, k);
            return std::string(v && cJSON_IsString(v) ? v->valuestring : "");
        };
        const cJSON* en = cJSON_GetObjectItemCaseSensitive(r, "enabled");
        const cJSON* fired = cJSON_GetObjectItemCaseSensitive(r, "fired");
        bool on = en && cJSON_IsTrue(en);
        const std::string name = s("name"), src = s("source");
        ImGui::PushID(row++);
        if (ImGui::Checkbox("##on", &on)) {
            verb("rules.enable", "{\"name\":" + quote(name) + ",\"value\":" + (on ? "true" : "false") + "}");
            rules_at_ = -1;
        }
        ImGui::SameLine();
        ImGui::Text("%s", name.c_str());
        if (ImGui::IsItemHovered()) {
            char* t = cJSON_Print(r);
            ImGui::SetTooltip("%s", t ? t : "");
            cJSON_free(t);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s - %s, fired %d", src == "default" ? "default" : src.c_str(), s("on").c_str(),
                            fired ? (int)fired->valuedouble : 0);
        ImGui::SameLine();
        if (ImGui::SmallButton("fire")) { verb("rules.fire", "{\"name\":" + quote(name) + "}"); rules_at_ = -1; }
        if (src != "default") {
            ImGui::SameLine();
            const bool overrides = src.find("overrides") != std::string::npos;
            if (ImGui::SmallButton(overrides ? "back to default" : "remove")) {
                verb("rules.remove", "{\"name\":" + quote(name) + "}");
                rules_at_ = -1;
            }
        }
        const std::string err = s("last_error");
        if (!err.empty()) ImGui::TextColored(ImVec4(0.9f, 0.45f, 0.4f, 1), "  %s", err.c_str());
        ImGui::PopID();
    }
    cJSON_Delete(env);

    ImGui::Separator();
    ImGui::TextDisabled("a new rule (a name of a default overrides it)");
    static const char* ons[] = {"rise", "fall", "edge", "change", "while", "event"};
    static const char* ops[] = {"gt", "lt", "ge", "le", "eq", "ne"};
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##rname", rule_name_, sizeof rule_name_);
    ImGui::SetNextItemWidth(70);
    ImGui::Combo("##ron", &rule_on_, ons, IM_ARRAYSIZE(ons));
    ImGui::SameLine();
    const bool is_event = rule_on_ == 5, is_change = rule_on_ == 3;
    if (is_event) {
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##revent", rule_event_, sizeof rule_event_);
    } else {
        ImGui::SetNextItemWidth(is_change ? -1 : 120);
        ImGui::InputText("##rctl", rule_ctl_, sizeof rule_ctl_);
        if (!is_change) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(45);
            ImGui::Combo("##rop", &rule_op_, ops, IM_ARRAYSIZE(ops));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            ImGui::InputFloat("##rval", &rule_value_, 0, 0, "%.3f");
        }
    }
    ImGui::SetNextItemWidth(110);
    ImGui::InputText("##rverb", rule_verb_, sizeof rule_verb_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##rargs", rule_args_, sizeof rule_args_);
    if (ImGui::Button("add rule")) {
        std::string json = "{\"name\":" + quote(rule_name_) + ",\"on\":\"" + ons[rule_on_] + "\"";
        if (is_event) json += ",\"event\":" + quote(rule_event_);
        else if (is_change) json += ",\"watch\":[" + quote(rule_ctl_) + "],\"cooldown\":0.5";
        else
            json += std::string(",\"when\":{\"op\":\"compare\",\"fn\":\"") + ops[rule_op_] + "\",\"a\":{\"op\":\"world\",\"name\":" +
                    quote(rule_ctl_) + "},\"b\":{\"op\":\"const\",\"value\":" + num(rule_value_) + "}}";
        json += ",\"do\":[{\"verb\":" + quote(rule_verb_) + ",\"args\":" + (std::string(rule_args_).empty() ? "{}" : rule_args_) + "}]}";
        Session::Reply rr = session_.dispatch("rules.define", json);
        rule_note_ = rr.ok ? std::string("defined: ") + rule_name_ : rr.json;
        rules_at_ = -1;
    }
    if (!rule_note_.empty()) ImGui::TextWrapped("%s", rule_note_.c_str());
}

void AudioPanel::draw_leitmotif() {
    if (!core_) {
        ImGui::TextDisabled("no project Core bound — the shell must call bind_core()");
        return;
    }
    if (!db_loaded_) {
        std::string err;
        load_motifs(*core_, db_motifs_, err);
        load_soundscape(*core_, db_soundscape_, err);
        for (const DbMotif& m : db_motifs_) session_.dispatch("leitmotif.declare", motif_json(m));
        db_loaded_ = true;
    }
    ImGui::TextDisabled("motifs and soundscapes are `motif` / `soundscape` runes in the project state (Rancho-compatible)");

    // ── the piano roll ─────────────────────────────────────────────────────
    ImGui::Separator();
    ImGui::Text("piano roll — click to add, click again to remove");
    const int lo = 48, hi = 72, beats = 16;
    const float cw = 12.0f, ch = 8.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float w = beats * cw, h = (float)(hi - lo + 1) * ch;
    ImGui::InvisibleButton("##pianoroll", ImVec2(w, h));
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const int col = (int)((mp.x - origin.x) / cw);
        const int row = hi - (int)((mp.y - origin.y) / ch);
        if (col >= 0 && col < beats && row >= lo && row <= hi) {
            int idx = -1;
            for (size_t i = 0; i < edit_notes_.size(); ++i)
                if (edit_notes_[i].pitch == row && (int)edit_notes_[i].start == col) { idx = (int)i; break; }
            if (idx >= 0) {
                edit_notes_.erase(edit_notes_.begin() + idx);
                sel_note_ = -1;
            } else {
                DbNote n;
                n.pitch = row;
                n.start = (double)col;
                n.length = 1;
                n.velocity = 100;
                edit_notes_.push_back(n);
                sel_note_ = (int)edit_notes_.size() - 1;
            }
        }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int c = 0; c <= beats; ++c)
        dl->AddLine(ImVec2(origin.x + c * cw, origin.y), ImVec2(origin.x + c * cw, origin.y + h), IM_COL32(58, 58, 64, 255));
    for (int r = lo; r <= hi; ++r) {
        const float y = origin.y + (hi - r) * ch;
        dl->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + w, y), IM_COL32(r % 12 == 0 ? 90 : 58, r % 12 == 0 ? 90 : 58, r % 12 == 0 ? 100 : 64, 255));
    }
    for (const DbNote& n : edit_notes_) {
        const float x = origin.x + (float)n.start * cw;
        const float y = origin.y + (hi - n.pitch) * ch;
        const float nw = std::max(1.0f, (float)n.length * cw);
        dl->AddRectFilled(ImVec2(x + 1, y + 1), ImVec2(x + nw - 1, y + ch - 1), IM_COL32(210, 130, 60, 255));
    }
    if (sel_note_ >= 0 && sel_note_ < (int)edit_notes_.size()) {
        DbNote& n = edit_notes_[sel_note_];
        ImGui::Text("selected: pitch %d, beat %d", n.pitch, (int)n.start);
        ImGui::SameLine();
        if (ImGui::SmallButton("delete note")) { edit_notes_.erase(edit_notes_.begin() + sel_note_); sel_note_ = -1; }
        float len = (float)n.length;
        if (ImGui::SliderFloat("length (beats)", &len, 0.25f, 8.0f)) n.length = len;
        int vel = n.velocity;
        if (ImGui::SliderInt("velocity", &vel, 1, 127)) n.velocity = vel;
    }

    // ── identity fields ────────────────────────────────────────────────────
    ImGui::InputText("name", motif_name_, sizeof motif_name_);
    ImGui::InputText("tonic", motif_tonic_, sizeof motif_tonic_);
    ImGui::InputText("mode", motif_mode_, sizeof motif_mode_);
    ImGui::SliderFloat("bpm", &motif_bpm_, 40.0f, 240.0f, "%.0f");
    ImGui::SliderInt("beats/bar", &motif_bpb_, 1, 12);
    static const char* timbres[] = {"sine", "triangle", "square", "saw"};
    ImGui::Combo("timbre", &motif_timbre_, timbres, 4);

    if (ImGui::Button("declare / save motif")) {
        DbMotif m;
        m.name = motif_name_;
        m.tonic = motif_tonic_;
        m.mode = motif_mode_;
        m.bpm = motif_bpm_;
        m.beats_per_bar = motif_bpb_;
        m.timbre = timbres[motif_timbre_ >= 0 && motif_timbre_ < 4 ? motif_timbre_ : 1];
        m.notes = edit_notes_;
        std::string err;
        bool ok = save_motif(*core_, m, err);
        if (ok) {
            Session::Reply r = session_.dispatch("leitmotif.declare", motif_json(m));
            ok = r.ok;
            if (!ok) err = r.json;
        }
        leitmotif_note_ = ok ? ("saved: " + m.name + " — " + std::to_string(m.notes.size()) + " notes") : ("error: " + err);
        db_loaded_ = false;
    }
    if (!leitmotif_note_.empty()) ImGui::TextWrapped("%s", leitmotif_note_.c_str());

    // ── variations ─────────────────────────────────────────────────────────
    ImGui::Separator();
    ImGui::Text("variations — derived motifs stay linked to the base");
    auto vary_to = [&](const std::string& op, const std::string& extra, const std::string& suffix) {
        const std::string base = motif_name_;
        const std::string as = base + suffix;
        const std::string args = "{\"name\":" + quote(base) + ",\"op\":" + quote(op) + extra + ",\"as\":" + quote(as) + "}";
        Session::Reply r = session_.dispatch("leitmotif.vary", args);
        std::string err;
        bool ok = r.ok;
        if (ok) {
            DbMotif d;
            if (!motif_from_json(env_data(r.json), d, err)) ok = false;
            else ok = save_motif(*core_, d, err);
        } else {
            err = r.json;
        }
        leitmotif_note_ = ok ? ("variation: " + as) : ("error: " + err);
        db_loaded_ = false;
    };
    if (ImGui::SmallButton("+7")) vary_to("transpose", ",\"semitones\":7", "-up");
    ImGui::SameLine();
    if (ImGui::SmallButton("-7")) vary_to("transpose", ",\"semitones\":-7", "-down");
    ImGui::SameLine();
    if (ImGui::SmallButton("retrograde")) vary_to("retrograde", "", "-back");
    ImGui::SameLine();
    if (ImGui::SmallButton("invert")) vary_to("invert", "", "-inv");
    ImGui::SameLine();
    if (ImGui::SmallButton("slow 2x")) vary_to("augment", ",\"factor\":2", "-slow");
    if (ImGui::SmallButton("preview (statement now)")) {
        if (ensure_device()) {
            Session::Reply r = session_.dispatch("leitmotif.attach", "{\"motif\":" + quote(motif_name_) + "}");
            if (!r.ok) leitmotif_note_ = r.json;
        }
    }

    // ── the soundscape ─────────────────────────────────────────────────────
    ImGui::Separator();
    ImGui::Text("soundscape — motifs the listener moves among");
    if (!db_motifs_.empty()) {
        for (const DbMotif& m : db_motifs_) {
            ImGui::Text("%s%s", m.name.c_str(), m.base.empty() ? "" : (std::string("  \xE2\x86\x90 ") + m.base).c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(("add##" + m.name).c_str())) {
                session_.dispatch("soundscape.add_motif", "{\"motif\":" + quote(m.name) + "}");
                if (std::find(db_soundscape_.motifs.begin(), db_soundscape_.motifs.end(), m.name) == db_soundscape_.motifs.end())
                    db_soundscape_.motifs.push_back(m.name);
                std::string err;
                save_soundscape(*core_, db_soundscape_, err);
            }
        }
        if (db_motifs_.size() >= 2) {
            ImGui::Text("transition");
            ImGui::PushItemWidth(90);
            if (ImGui::BeginCombo("##from", db_motifs_[ss_from_].name.c_str())) {
                for (int i = 0; i < (int)db_motifs_.size(); ++i)
                    if (ImGui::Selectable(db_motifs_[i].name.c_str(), ss_from_ == i)) ss_from_ = i;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::BeginCombo("##to", db_motifs_[ss_to_].name.c_str())) {
                for (int i = 0; i < (int)db_motifs_.size(); ++i)
                    if (ImGui::Selectable(db_motifs_[i].name.c_str(), ss_to_ == i)) ss_to_ = i;
                ImGui::EndCombo();
            }
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (ImGui::SmallButton("set transition")) {
                Session::Reply r = session_.dispatch("soundscape.set_motif_transition",
                    "{\"from\":" + quote(db_motifs_[ss_from_].name) + ",\"to\":" + quote(db_motifs_[ss_to_].name) + "}");
                if (r.ok) {
                    db_soundscape_.transitions.push_back({db_motifs_[ss_from_].name, db_motifs_[ss_to_].name});
                    std::string err;
                    save_soundscape(*core_, db_soundscape_, err);
                } else {
                    leitmotif_note_ = r.json;
                }
            }
        }
        ImGui::Text("state");
        ImGui::PushItemWidth(110);
        ImGui::InputText("##state", ss_state_, sizeof ss_state_);
        ImGui::PopItemWidth();
        ImGui::SameLine();
        if (ImGui::SmallButton("set state")) {
            Session::Reply r = session_.dispatch("soundscape.set_motif_state",
                "{\"motif\":" + quote(db_motifs_[ss_from_].name) + ",\"state\":" + quote(ss_state_) + "}");
            if (r.ok) {
                db_soundscape_.states[db_motifs_[ss_from_].name] = ss_state_;
                std::string err;
                save_soundscape(*core_, db_soundscape_, err);
            } else {
                leitmotif_note_ = r.json;
            }
        }
        ImGui::Text("world-state rule (JSON)");
        ImGui::InputTextMultiline("##rule", rule_json_, sizeof rule_json_, ImVec2(-1, 48));
        if (ImGui::SmallButton("define rule")) {
            Session::Reply r = session_.dispatch("rules.define", rule_json_);
            if (r.ok) {
                db_soundscape_.rules.push_back(rule_json_);
                std::string err;
                save_soundscape(*core_, db_soundscape_, err);
                leitmotif_note_ = "rule defined and stored";
            } else {
                leitmotif_note_ = r.json;
            }
        }
    } else {
        ImGui::TextDisabled("no motifs stored yet — declare one above");
    }
    if (!leitmotif_note_.empty()) ImGui::TextWrapped("%s", leitmotif_note_.c_str());

    ImGui::Separator();
    ImGui::TextDisabled("built: wave timbres, tick-scheduled statements, Rancho-compatible rune storage. not yet: patch/VST voices, sample-accurate scheduling, cross-device sync.");
}

void AudioPanel::draw(const std::function<std::string()>& state, const std::string& bounce_dir) {
    if (ImGui::BeginTabBar("##audiotabs")) {
        if (ImGui::BeginTabItem("Audio")) {
    // ── device ─────────────────────────────────────────────────────────────
    if (devices_.empty()) refresh_devices();
    std::string current = device_ < 0 || device_ >= (int)devices_.size()
                              ? "automatic (first-party first)"
                              : devices_[device_].backend + ": " + devices_[device_].name;
    ImGui::SetNextItemWidth(-90);
    if (ImGui::BeginCombo("##device", current.c_str())) {
        if (ImGui::Selectable("automatic (first-party first)", device_ < 0)) device_ = -1;
        for (int i = 0; i < (int)devices_.size(); ++i) {
            std::string label = devices_[i].backend + ": " + devices_[i].name + (devices_[i].is_default ? "  (default)" : "");
            if (ImGui::Selectable((label + "##" + std::to_string(i)).c_str(), device_ == i)) device_ = i;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (session_.device_open()) {
        if (ImGui::Button("close", ImVec2(-1, 0))) verb("close");
    } else if (ImGui::Button("open", ImVec2(-1, 0))) {
        ensure_device();
    }
    if (session_.device_open())
        ImGui::TextDisabled("%s · %s · %d Hz · %d frames", session_.device_backend().c_str(),
                            session_.device_name().c_str(), session_.device_rate(), session_.device_buffer());
    else
        ImGui::TextDisabled("no device open (play opens one)");
    if (ImGui::SmallButton("rescan")) refresh_devices();
    ImGui::SameLine();
    if (ImGui::SmallButton("test tone")) {
        if (ensure_device()) verb("tone", "{\"hz\":440,\"seconds\":0.6,\"gain\":0.2}");
    }

    // ── transport + master ─────────────────────────────────────────────────
    ImGui::Separator();
    if (ImGui::Button(playing_ ? "stop (space)" : "play (space)")) {
        if (playing_) stop();
        else play(state());
    }
    ImGui::SameLine();
    ImGui::Text("%.0f BPM  %d/4  voices %d", status_.bpm, status_.beats_per_bar, status_.active_voices);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##master", &master_, 0.0f, 1.5f, "master %.2f"))
        verb("master", "{\"value\":" + num(master_) + "}");
    meter("##pl", meter_l_, ImGui::GetContentRegionAvail().x, 6);
    meter("##pr", meter_r_, ImGui::GetContentRegionAvail().x, 6);

    // ── what a game will do: world controls and events ─────────────────────
    if (!controls_.empty() || !events_.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("as the world would (world-in / event-in)");
    }
    for (ControlInfo& c : controls_) {
        float v = c.value;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderFloat(("##c" + c.name).c_str(), &v, c.min, c.max, (c.name + " %.3f").c_str())) {
            c.value = v;
            verb("set", "{\"control\":" + quote(c.name) + ",\"value\":" + num(v) + "}");
        }
    }
    for (size_t i = 0; i < events_.size(); ++i) {
        if (i) ImGui::SameLine();
        if (ImGui::SmallButton((events_[i] + "##e").c_str())) {
            if (!session_.device_open()) ensure_device();
            verb("event", "{\"name\":" + quote(events_[i]) + "}");
        }
    }

    // ── the world, its music, its rules ────────────────────────────────────
    ImGui::Separator();
    if (ImGui::CollapsingHeader("world (emitters around you)")) draw_world(state);
    if (ImGui::CollapsingHeader("theory (moods, melodies, arpeggios)")) draw_theory();
    if (ImGui::CollapsingHeader("rules (when the world is so, do)")) draw_rules();

    // ── bounce ─────────────────────────────────────────────────────────────
    ImGui::Separator();
    ImGui::Checkbox("seamless loop", &bounce_loop_);
    ImGui::SameLine();
    if (ImGui::Button("bounce to WAV")) {
        if (load(state())) {
            std::error_code ec;
            std::filesystem::create_directories(bounce_dir, ec);
            const std::string path = (std::filesystem::path(bounce_dir) / (patch_ + ".wav")).string();
            std::string p;
            for (char ch : path) p += ch == '\\' ? '/' : ch;
            Session::Reply r = session_.dispatch(
                "render", "{\"path\":" + quote(p) + ",\"slots\":[" + quote(patch_) + "],\"loop\":" +
                              (bounce_loop_ ? "true" : "false") + "}");
            bounced_ = r.ok ? p : "";
        }
    }
    if (!bounced_.empty()) ImGui::TextDisabled("-> %s", bounced_.c_str());
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Leitmotif")) {
        draw_leitmotif();
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    }
}

} // namespace vls
