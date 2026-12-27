/*
 * native/src/audio_panel.hpp — the studio's audio: the library, in the shell.
 *
 * The shell is one client of vls_audio like any game: it compiles the active
 * patch (compile.hpp) and loads the snapshot into a vls::Session; while the
 * transport runs, every model edit recompiles and live-replaces the slot
 * (crossfaded, in place), so a tweak is heard on the loop. Every button is a
 * session VERB, and every verb lands in the log strip — the same names a game,
 * an agent and the `vls` command line use.
 *
 * The panel also auditions what a world will do: a slider per world control
 * the patch declares (world-in), a button per event it listens for (event-in),
 * and a top-down world map (vls/world.hpp) — drop copies of the patch in as
 * emitters around you and drag them to hear distance and direction.
 */
#pragma once

#include "motif_db.hpp"

#include "vls/session.hpp"
#include "vls/theory.hpp"

#include <array>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace maiz { class Core; }

namespace vls {

class AudioPanel {
public:
    AudioPanel();
    ~AudioPanel();

    /* Where verbs and compile results go (the shell's log strip). Called on the
     * UI thread only: verbs a rule dispatches on the session's ticker are queued
     * and handed over in tick(). */
    std::function<void(const std::string& level, const std::string& op, const std::string& msg)> log;

    /* Write generated notes into the selected sequence node (the shell does the
     * dispatching: they become ordinary note runes in the model). */
    std::function<bool(const std::vector<theory::TNote>& notes, int bars, std::string& err)> write_notes;

    /* The model changed (a dispatch succeeded): recompile soon if playing. */
    void model_changed() { dirty_ = true; }

    /* Once a frame. `state` exports the current document (called only when a
     * recompile is due); `now` is seconds. */
    void tick(const std::function<std::string()>& state, double now);

    void play(const std::string& state_json);
    void stop();
    bool playing() const { return playing_; }

    /* The strip in the canvas header: play/stop, position, meters. */
    void draw_transport(const std::function<std::string()>& state);
    /* The full panel: device, transport, master, world controls, events, bounce. */
    void draw(const std::function<std::string()>& state, const std::string& bounce_dir);

    Session& session() { return session_; }

    /* The Leitmotif tab persists through the project state document (a Void
     * Core state, the artifact Rancho indexes), so it needs the shell's Core. */
    void bind_core(maiz::Core& core) { core_ = &core; }

private:
    bool load(const std::string& state_json);
    bool ensure_device();
    void refresh_devices();
    std::string verb(const std::string& v, const std::string& args = "{}");

    Session session_;
    std::vector<DeviceInfo> devices_;
    int device_ = -1;            // -1 = automatic (first-party first)
    bool playing_ = false, dirty_ = false;
    double last_compile_ = 0;
    std::string patch_, error_;
    Status status_;
    double status_at_ = 0;
    float master_ = 1.0f;
    bool bounce_loop_ = true;
    std::string bounced_;
    std::vector<ControlInfo> controls_;
    std::vector<std::string> events_;
    float meter_l_ = 0, meter_r_ = 0;

    // the leitmotif tab: identities, variations, soundscapes, persistence
    void draw_leitmotif();
    maiz::Core* core_ = nullptr;
    char motif_name_[64] = "hero", motif_tonic_[16] = "C", motif_mode_[32] = "major";
    float motif_bpm_ = 120;
    int motif_bpb_ = 4, motif_timbre_ = 1;   // 1 = triangle
    std::vector<DbNote> edit_notes_;
    int sel_note_ = -1;
    std::vector<DbMotif> db_motifs_;
    DbSoundscape db_soundscape_;
    bool db_loaded_ = false;
    char ss_state_[64] = "dominant";
    int ss_from_ = 0, ss_to_ = 0;
    char rule_json_[512] = "{\"name\":\"chime\",\"on\":\"event\",\"event\":\"chime\",\"do\":[{\"verb\":\"music.motif\",\"args\":{\"motif\":\"chime\"}}]}";
    std::string leitmotif_note_;

    // the world view: a top-down map (x right, z up the screen), you at the centre
    void draw_world(const std::function<std::string()>& state);
    // theory: a mood on the plane, a key; audition it or write it into a sequence
    void draw_theory();
    float valence_ = 0.5f, energy_ = 0.5f;
    int key_ = 0, mode_ = 0, bars_ = 4, seed_ = 1;
    std::string theory_note_;
    // rules: the defaults and the client's, and a form for a new one
    void draw_rules();
    std::string rules_json_;
    double rules_at_ = -1;
    char rule_name_[64] = "my-rule", rule_ctl_[64] = "world:tension", rule_event_[64] = "chime";
    char rule_verb_[64] = "music.motif", rule_args_[256] = "{\"motif\":\"chime\"}";
    int rule_on_ = 0, rule_op_ = 0;
    float rule_value_ = 0.5f;
    std::string rule_note_;
    // verbs dispatched off the UI thread wait here for tick()
    std::mutex pending_mu_;
    std::vector<std::array<std::string, 3>> pending_log_;
    double now_ = 0;
    int next_emitter_ = 1;
    float world_range_ = 20.0f;      // metres from the centre to the map's edge
    std::string dragging_;
};

} // namespace vls
