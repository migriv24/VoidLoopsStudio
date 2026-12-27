/*
 * vls/music.hpp — music the world can ask for, by mood: the `music.*` verbs.
 *
 * The convenience layer over vls/theory.hpp and the engine: a current KEY and
 * MOOD, mood music composed on request and brought in on the bar (the old
 * piece stops on the same bar; the transport takes the new tempo there), and
 * motifs (a chime, a fanfare, a sad sting) played in the current key, on the
 * beat when music is running and at once when it is not. The default world
 * rules (vls/rules.hpp) speak through it; any client may too.
 *
 * Instances it makes are named `music:*` and grouped `music` (mood music) and
 * `motif`, so a world's ducking and rules can address them.
 */
#pragma once

#include "vls/engine.hpp"
#include "vls/theory.hpp"

#include <string>
#include <utility>
#include <vector>

struct cJSON;

namespace vls {

class Engine;

class Music {
public:
    explicit Music(Engine& e);
    bool set_key(const std::string& tonic, const std::string& mode, std::string& err);
    /* Compose in this mood and bring it in at `at` (bar by default). */
    bool mood(const theory::ComposeSpec& spec, Quantize at, std::string& err, std::string* summary = nullptr);
    bool motif(const std::string& name, Quantize at, float velocity, std::string& err);
    void stop(Quantize at);
    void tick(double dt);     // despawns what has finished

    /* The biome soundtrack (2026-11-23): one generative bed per album track,
     * each voicing that track's extracted motif (from data/sky/flp_motifs.json)
     * plus its chord progression. `biome_define` declares the tracks;
     * `biome` sets the world's seven blend weights and crossfades the beds
     * live, so a walk between biomes morphs the music exactly like the visuals
     * (src/sky/biomes.cpp's biome_weights). */
    bool biome_define(const cJSON* args, std::string& err);
    /* `shared`: the beds are spawned on the shared clock (SpawnOptions::shared_phase), so every machine that
     * seeks its transport to one shared time hears the same bar of them. */
    bool biome(const std::vector<float>& weights, float gain, std::string& err, bool shared = false);

    const theory::Key& key() const { return key_; }
    const theory::Mood& current_mood() const { return mood_; }
    bool playing() const { return !current_.empty(); }
    std::string current_instance() const { return current_; }

    bool dispatch(const std::string& verb, const cJSON* args, cJSON*& data, std::string& err);
    struct VerbInfo { std::string verb, args, summary; };
    static const std::vector<VerbInfo>& verbs();

private:
    Engine& e_;
    theory::Key key_;
    bool key_fixed_ = false;
    theory::Mood mood_;
    std::string current_;
    int counter_ = 0;
    double now_ = 0;
    std::vector<std::pair<double, std::string>> despawn_at_;

    struct BiomeSpec {
        std::string biome, tonic, mode, progression, timbre;
        double bpm = 120;
        int bars = 8;
        uint32_t seed = 1;
        std::vector<theory::TNote> notes;   // the extracted motif, in beats
    };
    std::vector<BiomeSpec> biomes_;
    std::vector<std::string> biome_instances_;   // one living bed per declared biome
};

} // namespace vls
