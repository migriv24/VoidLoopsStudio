/*
 * vls/leitmotif.hpp — a leitmotif system over the engine and the composition
 * vocabulary (see okf/concepts/leitmotif.md).
 *
 * A LEITMOTIF is a reusable musical identity — not only melody: a rhythm, a
 * harmonic progression, a melodic contour, a timbral fingerprint, or any
 * combination. It is structured data: declared, named, varied, attached to
 * songs and soundscapes, and scheduled as MOTIF STATEMENTS (one sounding).
 *
 * A BASE MOTIF is what `leitmotif.declare` makes. A DERIVED MOTIF is a
 * VARIATION or TRANSFORMATION of another motif: the notes change, the identity
 * is preserved, and `base` keeps the link back. Transformations are composable
 * (each records itself in `transforms`) and reversible where musically
 * meaningful (transpose/invert/retrograde/augment/diminish/timbre have inverses;
 * modal, displace, fragment and reharmonize are lossy).
 *
 * A TRANSITION MOTIF bridges two motifs. Its QUALITY is measured with
 * mathematical music theory — common-tone retention, voice-leading cost,
 * neo-Riemannian (PLR) harmonic distance, and metric alignment — combined into
 * a 0..1 score.
 *
 * The engine renders each statement as a once-through patch instance built from
 * the motif's notes (the same snapshot path music.motif uses), so overlapping
 * statements and statements in different keys or tempi simply mix.
 */
#pragma once

#include "vls/theory.hpp"

#include <map>
#include <string>
#include <vector>

struct cJSON;

namespace vls {

class Engine;

/* A motif is a piano-roll / MIDI-like structure: pitch, velocity, duration and
 * position. `theory::TNote` carries exactly that (pitch, start, length,
 * velocity; beats). */
using MotifNote = theory::TNote;

struct Motif {
    std::string name;
    std::string base;                    // "" for a base motif; otherwise the motif it derives from
    std::string kind = "melodic";        // melodic | rhythmic | harmonic | timbral | mixed | transition
    std::vector<std::string> transforms; // the ops applied, in order (provenance)
    std::vector<MotifNote> notes;
    std::string key = "C major";         // "tonic mode"
    double bpm = 120;
    int beats_per_bar = 4;
    std::string timbre = "triangle";     // a wave name today (timbre substitution)
};

struct MotifStatement {
    std::string id, motif;
    double at = 0;                       // session seconds when it sounds
    std::string key;                     // "" = the motif's own key (else a key-changed statement)
    std::string timbre;                  // "" = the motif's own timbre
    double bpm = 0;                      // 0 = the motif's own tempo (else a tempo-changed statement)
    float gain = 1;
    bool started = false, finished = false;
    double end = 0;                      // session seconds when it should be taken down
    std::string instance;                // the engine instance, once spawned
};

struct TransitionInfo {
    std::string from, to;                // motif names
    std::string generated;               // the generated transition motif's name
    std::vector<int> common_tones;       // pitch classes the two motifs share
    int common_tone_count = 0;
    double voice_leading_cost = 0;       // mean semitone movement, best pairing
    double harmonic_distance = 0;        // neo-Riemannian (PLR) distance of the tonic triads
    double metric_alignment = 1;         // 0..1
    double quality = 0;                  // 0..1 composite of the four above
};

class Leitmotif {
public:
    explicit Leitmotif(Engine& e);

    /* Declare a base motif (or redefine one: notes replace in place). */
    bool declare(const Motif& m, std::string& err);
    /* Make a derived motif: copy `name`, apply `op` (with args), register under
     * `as` (or an auto name), keeping `base` = the source. */
    bool vary(const std::string& name, const std::string& op, const cJSON* args,
              const std::string& as, Motif& out, std::string& err);
    /* Measure the two motifs' closeness and generate a transition motif. */
    bool transition(const std::string& from, const std::string& to, double length_beats,
                    TransitionInfo& out, std::string& err);
    /* Attach a motif: `song` records the association; otherwise schedule a
     * statement at `at` (default now), with optional key/bpm/timbre/gain. */
    bool attach(const std::string& motif, const cJSON* args, MotifStatement& out, std::string& err);
    void add_to_soundscape(const std::string& motif);
    void set_state(const std::string& motif, const std::string& state);

    /* The session tick: schedule statements that are due, take down finished ones. */
    void tick(double dt);

    bool dispatch(const std::string& verb, const cJSON* args, cJSON*& data,
                  std::string& err, std::vector<std::string>& warnings);
    struct VerbInfo { std::string verb, args, summary; };
    static const std::vector<VerbInfo>& verbs();

    // ── read state (status / list / soundscape) ─────────────────────────────
    const std::map<std::string, Motif>& motifs() const { return motifs_; }
    const std::vector<MotifStatement>& statements() const { return statements_; }
    const std::map<std::string, TransitionInfo>& transitions() const { return transitions_; }
    const std::vector<std::string>& soundscape_motifs() const { return soundscape_motifs_; }
    const std::map<std::string, std::string>& states() const { return states_; }
    const std::map<std::string, std::vector<std::string>>& song_motifs() const { return song_motifs_; }

private:
    Engine& e_;
    std::map<std::string, Motif> motifs_;
    std::vector<MotifStatement> statements_;
    std::map<std::string, TransitionInfo> transitions_;       // key: from + "|" + to
    std::vector<std::string> soundscape_motifs_;
    std::map<std::string, std::string> states_;               // motif -> state
    std::map<std::string, std::vector<std::string>> song_motifs_;   // song -> motif names
    double now_ = 0;
    int counter_ = 0;

    bool apply(Motif& m, const std::string& op, const cJSON* a, std::string& err);
    void render(MotifStatement& st);
};

} // namespace vls
