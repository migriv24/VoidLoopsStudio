/*
 * vls/world.hpp — the world audio mixer.
 *
 * Not a game mixer: a mixer for any place that makes sound (the author,
 * 2026-11-22: "suppose like a theme park … we assume the world is creating
 * sound, and we facilitate that process, while having control over how the
 * sound is created"). A game is one world; a theme park, a museum, a
 * planetarium, a smart building, a show are others. See
 * okf/concepts/world-mixer.md.
 *
 * The world has two kinds of things, and the mixer only relates them:
 *
 *   emitter   something in the world that makes sound: a fountain, a ride, a
 *             crowd, a bird, a footstep, an announcement. An emitter IS an
 *             engine instance of a patch, placed at a position, with
 *             PROPERTIES (its locals: `intensity`, `speed`) the world sets, and
 *             PERCEPTIONS the mixer computes for it every update
 *             (`emitter:distance`, `emitter:azimuth`, `emitter:audibility`), so
 *             a patch decides for itself how being far away sounds.
 *   listener  somewhere sound is heard: a SPEAKER LAYOUT. Attached layouts
 *             move with the listener (ears, headphones, a camera): placement
 *             by direction. Fixed layouts stay in the world (a park's speaker
 *             poles, a room's ceiling array): placement by distance to each
 *             speaker. Several listeners may share or split the output channels
 *             (zones, split screen).
 *
 * And the policies that keep a large world playable:
 *   budget    at most N emitters render; the rest are VIRTUAL (no CPU, clock
 *             running) and come back where they would have been
 *   groups    buses with a gain (music, ambience, voice, effects)
 *   ducking   a group's level presses another group's gain down (a voice-over
 *             over the music; a parade over the area music)
 *   buses     an emitter can be a bus (its patch starts with an `input` node:
 *             a shared room, a PA's speaker) that others SEND to — one room
 *             reverb for a whole plaza instead of one per footstep
 *   world     global properties (`world:time`, `weather:rain`): engine controls
 *
 * Host-side and model-rate: the World computes gains and perceptions on a host
 * thread (its own ~50 Hz updater, or the host's `update`) and hands them to the
 * engine as placements and locals. The audio thread never sees the world.
 */
#pragma once

#include "vls/engine.hpp"

#include <memory>
#include <string>
#include <vector>

struct cJSON;

namespace vls {

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

enum class Rolloff : uint8_t { Inverse, Linear, Exponential, None };

struct Speaker {
    int channel = 0;
    Vec3 pos;          // attached layout: in the listener's frame (x right, y up, z forward); fixed: in the world
    float gain = 1;
};

/* Who the sound is for (the author, 2026-11-22): INDIVIDUAL — one person's ears:
 * headphones, a TV, a personal system built to mimic headphones; placement adds
 * the cues ears use (interaural time, head shadow, a darker back). COMMUNAL — an
 * audience: speakers meant for a crowd; nobody stands at the sweet spot, so
 * nothing is panned hard (`width`) and no ear cues are faked. */
enum class Hearing : uint8_t { Individual, Communal };

struct ListenerSpec {
    Hearing hearing = Hearing::Individual;
    double width = 1.0;                 // lateral spread of panning: 1 full, 0.6 a crowd's, 0 mono
    bool binaural = true;               // individual pairs: interaural time and head shadow
    Vec3 pos;
    Vec3 forward{0, 0, 1};
    Vec3 up{0, 1, 0};
    bool attached = true;               // speakers move with the listener
    std::vector<Speaker> speakers;      // empty: stereo, L/R at ±30° on channels 0 and 1
    float gain = 1;
};

struct EmitterSpec {
    std::string patch;
    Vec3 pos;
    float gain = 1;
    std::string group;
    bool spatial = true;                // false: a bed (music), its stereo kept, placed on each listener's left/right
    double min_distance = 1, max_distance = 100, rolloff = 1;
    Rolloff model = Rolloff::Inverse;
    double spread = 0;                  // 0 a point .. 1 everywhere at once (rain, wind, a crowd's roar)
    int priority = 0;                   // higher survives the budget first
    std::vector<std::pair<std::string, float>> props;   // initial properties (its locals)
    std::vector<std::pair<std::string, float>> sends;   // (emitter id of a bus, level): a shared room
    Clock clock = Clock::Free;          // a world's sounds run on their own; Transport for music
    bool autostart = true;
    double start_s = 0;                 // where its clock begins (SpawnOptions::start_s)
    bool shared_phase = false;          // on the transport's phase, and moved by its seeks (SpawnOptions::shared_phase)
};

struct DuckRule {
    std::string trigger, target;        // groups
    double depth_db = -12;              // how far the target goes down
    double threshold = 0.02;            // trigger level (linear peak) that starts it
    double attack = 0.05, release = 0.6;
};

struct EmitterStatus {
    std::string id, patch, group;
    Vec3 pos;
    bool active = true;
    double distance = 0, azimuth = 0, audibility = 0;
};

class World {
public:
    /* `autoupdate`: run an internal updater at ~50 Hz (ducking, the budget,
     * perceptions). Off: the host calls update(dt) itself (tests, fixed-step hosts). */
    explicit World(Engine& engine, bool autoupdate = true);
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    // ── listeners ──────────────────────────────────────────────────────────
    bool set_listener(const std::string& id, const ListenerSpec& spec);
    bool move_listener(const std::string& id, const Vec3& pos, const Vec3* forward = nullptr, const Vec3* up = nullptr);
    bool remove_listener(const std::string& id);
    static std::vector<Speaker> layout(const std::string& name, int first_channel = 0);   // stereo mono quad 5.1 7.1

    // ── emitters ───────────────────────────────────────────────────────────
    LoadReport add_emitter(const std::string& id, const EmitterSpec& spec);
    bool move_emitter(const std::string& id, const Vec3& pos);
    bool set_property(const std::string& id, const std::string& name, float value);   // a local
    bool emitter_event(const std::string& id, const std::string& event, float velocity = -1, float pitch = 0);
    /* Send some of an emitter's sound to a bus emitter (a patch that starts with
     * an `input` node: the plaza's shared reverb). */
    bool send(const std::string& id, const std::string& bus, float level);
    bool remove_emitter(const std::string& id);

    // ── the world ──────────────────────────────────────────────────────────
    bool set_world(const std::string& property, float value);   // a global control (declared if new)
    bool set_group(const std::string& group, float gain);
    void duck(const DuckRule& rule);                            // a second rule for the same pair replaces it
    void set_budget(int max_active, double threshold = 1e-3);  // max_active ≤ 0: no limit

    /* Recompute everything: placements, perceptions, the budget, ducking.
     * `dt` seconds since the last update (ducking's time constants). */
    void update(double dt);

    std::vector<EmitterStatus> emitters() const;
    std::vector<std::string> listeners() const;

    /* The `world.*` verbs (vls/session.hpp routes them here). */
    struct VerbInfo {
        std::string verb, args, summary;
    };
    static const std::vector<VerbInfo>& verbs();
    bool dispatch(const std::string& verb, const cJSON* args, cJSON*& data, std::string& error,
                  std::vector<std::string>& warnings);

    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

} // namespace vls
