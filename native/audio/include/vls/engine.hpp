/*
 * vls/engine.hpp — Void Loops Studio's audio engine, as a library.
 *
 * VLS is the family's audio library first (the author, 2026-11-22). This header
 * is the C++ face; vls.h wraps it in C; vls/session.hpp puts a verb table on it;
 * vls/world.hpp builds the world audio mixer on it.
 *
 * What it consumes: RENDER SNAPSHOTS (okf/concepts/realtime-boundary.md), the
 * immutable artifact the compile step makes from a Void Core mantle. The engine
 * never sees Void Core, Void Maiz or a dispatcher — which is why anything can
 * link it.
 *
 * The vocabulary (okf/concepts/audio-library.md):
 *   patch     a snapshot, defined once by name: a template, a kind of sound
 *   instance  one playing copy of a patch, by name — a stem, a section, a
 *             fountain, the third footstep. Any number per patch. Each has its
 *             own clock (the transport's, or free-running from its spawn), its
 *             own LOCAL controls, a gain, a group, and a routing matrix onto the
 *             output channels. Redefining a patch live-replaces every instance
 *             of it in place.
 *   control   a named number the host sets; GLOBAL, or LOCAL to one instance
 *             (a local shadows a global of the same name). A patch's world-in
 *             nodes read them through the control graph into params.
 *   event     a named happening; a patch's event-in nodes play a note for it,
 *             quantized to the transport. Broadcast, or sent to one instance.
 *   group     a bus of instances (music, ambience, voice): a gain and a level.
 *   channels  the engine renders N output channels (stereo by default; a
 *             theme park's speaker array is 16 or 64). Each instance renders
 *             stereo; its 2×N matrix places it.
 *   virtual   an instance can be made inactive: no CPU, its clock still running,
 *             so it comes back where it would have been.
 *   bus       an instance whose patch begins with an `input` node; other
 *             instances SEND to it (one shared room instead of a reverb on every
 *             footstep). It renders after its senders and is placed like any
 *             instance.
 *
 * The threading law: HOST calls (everything except `process`) at model rate on
 * any host thread; `process` on the audio thread never locks, allocates, or
 * reads what a host call writes. Host → audio is a command queue and atomics;
 * audio → host is atomics and a retire queue the host drains.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace vls {

inline constexpr const char* kVersion = "0.2.0";
inline constexpr int kMaxChannels = 32;

/* Where a quantized thing lands. */
enum class Quantize : uint8_t { Now, Sixteenth, Eighth, Beat, Bar };
bool parse_quantize(const std::string& s, Quantize& out);
const char* quantize_name(Quantize q);

/* Whose clock an instance keeps. */
enum class Clock : uint8_t {
    Transport,   // runs while the transport plays (music: stems, sections)
    Free,        // runs from its spawn, transport or not (a fountain, a ride, a crowd)
};

struct LoadReport {
    bool ok = false;
    std::string error;                  // when !ok: one sentence
    std::vector<std::string> warnings;  // loaded, but something is silent (a VST, a missing sample)
    int sources = 0, nodes = 0, outputs = 0, bindings = 0, triggers = 0;
    double cycle_s = 0;
    std::vector<std::string> controls;  // the names its world-in nodes read
    std::vector<std::string> events;    // the events its event-in nodes listen for
};

struct SpawnOptions {
    Clock clock = Clock::Transport;
    bool autostart = true;              // Transport: `play` starts it. Free: running at once
    bool active = true;
    float gain = 1;
    std::string group;                  // "" = none
    /* Local controls, declared at spawn: (name, initial value). A local
     * shadows the global of the same name for this instance only. */
    std::vector<std::pair<std::string, float>> locals;
    float local_smooth_s = 0.05f;
    /* Its placement from the first sample (2 × channels gains); empty = stereo
     * onto channels 0/1. A world places an emitter before it is ever heard. */
    std::vector<float> matrix;
    /* Per output channel, from the first sample: a delay in seconds (up to ~2.6 ms
     * at 48 kHz: interaural time) and a shade, a lowpass cutoff in Hz (0 = open:
     * head shadow). Empty = none. */
    std::vector<float> channel_delay, channel_shade;
    bool once = false;                  // play its cycle once, then fall quiet (a motif, a sting)
    /* Where its clock begins, seconds into its cycle (taken modulo it). A world shared by several machines
     * spawns a bed where the shared time puts it, so every machine hears the same phase (2026-11-25). */
    double start_s = 0;
    /* A Free instance on the SHARED clock: it runs whether the transport plays or not, but its phase is the
     * transport's (plus start_s) when it spawns and again at every seek. A host that seeks its transport to
     * a clock several machines share puts its beds, its ambience and its soundtrack on that clock too, with
     * one seek (2026-11-25). Transport instances follow the transport already. */
    bool shared_phase = false;
};

struct InstanceStatus {
    std::string name, patch, group;
    bool running = false, active = true;
    Clock clock = Clock::Transport;
    double position_s = 0, cycle_s = 0;
    float gain = 1;
    float peak_l = 0, peak_r = 0;       // its stereo, since the last status read
};
using SlotStatus = InstanceStatus;      // the 0.1 name

struct GroupStatus {
    std::string name;
    float gain = 1;
    float level = 0;                    // its members' level, peak-hold with a ~100 ms release (before its gain)
};

struct ControlInfo {
    std::string name;
    float value = 0, min = 0, max = 1, smooth_s = 0.05f;
};

struct Status {
    bool playing = false;
    double transport_s = 0;
    double bpm = 120;
    int beats_per_bar = 4;
    int sample_rate = 0, channels = 2;
    int active_voices = 0;
    float master = 1;
    float peak_l = 0, peak_r = 0;       // channels 0 and 1
    std::vector<float> peaks;           // every channel
    uint64_t blocks = 0;
    std::vector<InstanceStatus> slots;  // every instance (the 0.1 name kept)
    std::vector<GroupStatus> groups;
};

class Engine {
public:
    explicit Engine(int sample_rate = 48000, int channels = 2);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // ── patches (host thread; may allocate) ────────────────────────────────
    /* Define (or redefine) a patch. Redefining live-replaces every instance of
     * it, crossfaded, keeping their places and locals. `base_dir` resolves
     * relative sample paths. */
    LoadReport define(const std::string& patch, const std::string& snapshot_json,
                      const std::string& base_dir = "");
    bool forget(const std::string& patch);            // playing instances keep their program
    std::vector<std::string> patches() const;

    // ── instances ──────────────────────────────────────────────────────────
    LoadReport spawn(const std::string& instance, const std::string& patch, const SpawnOptions& opt = {});
    bool despawn(const std::string& instance);        // releases; the tail rings, then it is gone
    bool exists(const std::string& instance) const;
    std::vector<std::string> instances() const;
    bool set_active(const std::string& instance, bool active);
    bool set_gain(const std::string& instance, float gain);     // ramped
    bool set_group(const std::string& instance, const std::string& group);
    /* The instance's placement: 2 × channels gains, [L→ch0, R→ch0, L→ch1, R→ch1, …].
     * Ramped per block. The default is stereo onto channels 0/1. */
    bool set_matrix(const std::string& instance, const std::vector<float>& gains);
    /* Send `level` of an instance's sound (after its gain) to a BUS — an
     * instance whose patch begins with an `input` node (a shared room reverb, a
     * radio's speaker). Up to 4 sends each; level 0 keeps the send, silent. */
    bool set_send(const std::string& instance, const std::string& bus, float level);
    /* Set (declaring if new) a control local to one instance. */
    bool set_local(const std::string& instance, const std::string& control, float value);
    /* `bpm` > 0: when it starts, the transport takes this tempo and its beat grid
     * restarts there (a new piece of music on the bar). */
    bool cue(const std::string& instance, bool start, Quantize at, double bpm = 0, int beats_per_bar = 0);
    /* Per-channel delay (seconds) and shade (lowpass Hz, 0 = open): the cues
     * placement cannot give with gains alone (an ear's arrival time, a head's
     * shadow). Ramped. */
    bool set_channel_cues(const std::string& instance, const std::vector<float>& delay_s,
                          const std::vector<float>& shade_hz);

    // ── 0.1 names: one patch and one instance under one name ───────────────
    LoadReport load(const std::string& slot, const std::string& snapshot_json, const std::string& base_dir = "");
    bool unload(const std::string& slot);
    bool set_autostart(const std::string& slot, bool on);
    bool set_slot_gain(const std::string& slot, float gain) { return set_gain(slot, gain); }
    std::vector<std::string> slots() const { return instances(); }

    // ── the engine ─────────────────────────────────────────────────────────
    /* Rate and channel count change only while nothing pulls `process`. */
    void set_sample_rate(int sr);
    int sample_rate() const;
    void set_channels(int channels);                  // 1..kMaxChannels
    int channels() const;

    // ── controls and events ────────────────────────────────────────────────
    int declare_control(const std::string& name, float initial, float min = 0,
                        float max = 1, float smooth_s = 0.05f);
    int control_id(const std::string& name) const;   // -1 when unknown
    void set_control(int id, float value);            // lock-free
    bool set_control(const std::string& name, float value);
    std::vector<ControlInfo> controls() const;

    int event_id(const std::string& name);            // declares on first use
    /* `velocity` 0..1 (<0: the node's own), `pitch` semitones added, `pan` added. */
    void send_event(int id, float velocity = -1, float pitch = 0, float pan = 0);
    bool send_event(const std::string& name, float velocity = -1, float pitch = 0, float pan = 0);
    bool send_event_to(const std::string& instance, const std::string& name, float velocity = -1,
                       float pitch = 0, float pan = 0);
    std::vector<std::string> events() const;

    // ── groups ─────────────────────────────────────────────────────────────
    bool set_group_gain(const std::string& group, float gain);   // declares; ramped
    std::vector<GroupStatus> groups();

    // ── transport ──────────────────────────────────────────────────────────
    void play();                        // every autostart Transport instance from its top, in lock step
    void stop();                        // Transport instances release; Free ones carry on
    /* Every Transport instance to `seconds` (modulo its cycle), AND the transport itself and its beat grid,
     * so what is quantised after a seek lands on the music's beat (since 2026-11-25; before, the transport's
     * own position stayed where it was). A host on a shared clock seeks to it. */
    void seek(double seconds);
    /* The time of day the patches' time-of-day expressions and the rules read, hours 0..24. NaN (the
     * default): this machine's wall clock, as before. A game whose day is its own (and shared by every
     * player) sets its hour here (2026-11-25). */
    void set_hours(double hours);
    double hours() const;               // what they read now
    void set_tempo(double bpm, int beats_per_bar = 0);
    void set_master(float gain);
    void tone(float hz = 440, float seconds = 1, float gain = 0.25f);

    Status status();                    // also drains the retire queue

    // ── the audio thread ───────────────────────────────────────────────────
    /* Interleaved, `channels()` channels, `frames` frames, overwritten. */
    void process(float* out, int frames) noexcept;

    /* Offline (stereo): the given patches as lock-step instances from the top.
     * `loop`: a seamless cycle (one warm pass, then the cycle whose start
     * carries its tails); otherwise one pass plus its tail (the reference's). */
    static bool render_offline(const std::vector<std::pair<std::string, std::string>>& snapshots,
                               const std::string& base_dir, int sample_rate, bool loop,
                               double seconds, std::vector<float>& stereo_out,
                               std::string& error, std::vector<std::string>* warnings = nullptr);

    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

} // namespace vls
