/*
 * vls/session.hpp — the host session: an engine, its device, and the verb table.
 *
 * the character studio's proposal (2026-11-21, item 5): "the smallest API that keeps
 * the boundary: open a patch; declare controls and events; set a control; send
 * an event; nothing read back per frame." This is it. A game, the studio's GUI,
 * the `vls` command line and the C ABI all drive VLS through one Session, so
 * every action has one name and one argument shape everywhere — the family's
 * "every gesture is a command" commitment, applied to sound.
 *
 * `dispatch(verb, args_json)` returns the envelope
 *   {"ok": bool, "data": any, "error": "..."?, "warnings": [...]?}
 * and `describe()` returns the verb table as data: each verb's arguments, a
 * one-line summary, and its EFFECT class — "none", "device" (reaches hardware:
 * sound comes out) or "file" (writes or reads a file) — which is what an
 * agent-driven host (Void Maiz headless) gates on.
 */
#pragma once

#include "vls/device.hpp"
#include "vls/engine.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace vls {

class World;
class Rules;
class Music;
class Composition;
class Leitmotif;

class Session {
public:
    explicit Session(int sample_rate = 48000, int channels = 2);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    Engine& engine() { return engine_; }
    /* The world audio mixer over this engine (vls/world.hpp), made on first
     * use; its verbs are `world.*`. */
    World& world();
    /* The world's rules (vls/rules.hpp): the defaults from the start; `rules.*`. */
    Rules& rules();
    /* Music by mood and key (vls/music.hpp): `music.*` and `theory.*`. */
    Music& music();
    /* The vocabulary layer (vls/composition.hpp): `composition.*`, `song.*`,
     * `soundscape.*`. */
    Composition& composition();
    /* The leitmotif system (vls/leitmotif.hpp): `leitmotif.*` and the
     * soundscape's motif verbs. */
    Leitmotif& leitmotif();
    /* The host ticker (~50 Hz) runs the world's update, the rules and music's
     * timers; it starts with the session. A host stepping its own clock can stop
     * it and call tick() itself (tests, a fixed-step game). */
    void stop_ticker();
    void tick(double dt);

    struct Reply {
        bool ok = false;
        std::string json;   // the whole envelope
    };
    Reply dispatch(const std::string& verb, const std::string& args_json = "{}");

    /* Called after every dispatch (verb, args, ok, error) — a GUI's log strip,
     * a headless journal. Runs on the dispatching thread. */
    std::function<void(const std::string&, const std::string&, bool, const std::string&)> on_dispatch;

    // ── the device, for C++ hosts that want it without JSON ────────────────
    bool open_device(const StreamRequest& req, std::string& err);
    void close_device();
    bool device_open() const { return stream_ != nullptr; }
    std::string device_backend() const { return stream_ ? stream_->backend() : ""; }
    std::string device_name() const { return stream_ ? stream_->device_name() : ""; }
    int device_rate() const { return stream_ ? stream_->sample_rate() : 0; }
    int device_buffer() const { return stream_ ? stream_->buffer_frames() : 0; }
    int device_channels() const { return stream_ ? stream_->channels() : 0; }
    std::string device_fault() const { return stream_ ? stream_->fault() : ""; }

    /* The verb table, as JSON. */
    static std::string describe();

private:
    struct SlotSource { std::string snapshot, base_dir; };
    Engine engine_;
    std::unique_ptr<World> world_;
    std::unique_ptr<Rules> rules_;
    std::unique_ptr<Music> music_;
    std::unique_ptr<Composition> composition_;
    std::unique_ptr<Leitmotif> leitmotif_;
    std::unique_ptr<Stream> stream_;
    std::recursive_mutex mu_;              // one verb at a time; rules dispatch from inside the tick
    std::atomic<bool> ticking_{false};
    std::thread ticker_;
    std::vector<std::pair<std::string, SlotSource>> sources_;   // for offline render
    friend struct SessionVerbs;
};

} // namespace vls
