/*
 * vls/composition.hpp — the vocabulary layer: composition, song, soundscape.
 *
 * The CLI nouns the author settled on 2026-11-22 (developer questions #27–#33;
 * okf/concepts/song-and-soundscape.md). A COMPOSITION is the container: one
 * world (the soundscape) and one or more songs, which route into each other. A
 * SONG is transport-anchored, bounded or looping. A SOUNDSCAPE is
 * world-anchored and unbounded — it is the world mixer (vls/world.hpp) plus a
 * `shared` flag for the sync topology.
 *
 * This layer owns no DSP and no world geometry. It names things and routes:
 * `song.*` drives the engine's transport; `soundscape.*` drives the world (its
 * other verbs are the `world.*` verbs, under the soundscape name);
 * `composition.*` groups songs. The engine and the world stay the same — this
 * is vocabulary over them, so an agent or the CLI can speak the nouns.
 */
#pragma once

#include "vls/engine.hpp"

#include <map>
#include <string>
#include <vector>

struct cJSON;

namespace vls {

class Session;

class Composition {
public:
    Composition(Session& session, Engine& engine);

    /* The `composition.*`, `song.*` and `soundscape.*` verbs. */
    bool dispatch(const std::string& verb, const cJSON* args, cJSON*& data,
                  std::string& error, std::vector<std::string>& warnings);

    struct VerbInfo { std::string verb, args, summary; };
    static const std::vector<VerbInfo>& verbs();

    /* The soundscape's world update is the session ticker's; `soundscape.stop`
     * pauses it (placements freeze, the sound keeps running). */
    bool world_paused() const { return world_paused_; }

private:
    Session& s_;
    Engine& e_;

    struct Song {
        std::vector<std::string> members;
        bool loop = true;
    };

    std::map<std::string, Song> songs_;
    std::map<std::string, std::vector<std::string>> compositions_;   // name -> its songs
    std::string current_composition_ = "main";
    std::string current_song_;
    bool world_shared_ = false;    // hearing × world.shared: the shared-world flag (sync not built)
    bool world_paused_ = false;
};

} // namespace vls
