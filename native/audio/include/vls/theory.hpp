/*
 * vls/theory.hpp — music theory, as a library: keys, chords, moods, and the
 * arpeggios, melodies and motifs a world can ask for.
 *
 * The author (2026-11-22): the library's default rules "should just have some
 * convenient music theory stuff with them, like generating certain 'happy' or
 * 'sad' arpeggios and melodies, and having some default ones as well."
 *
 * PURE: it makes notes, never sound (the compute boundary). Its output is note
 * lists in beats and, for convenience, a playable render snapshot. The studio
 * writes the notes into a sequence node (they become ordinary model content);
 * the music verbs (`music.*`) and the world's rules play them live.
 *
 * A MOOD is two numbers, not a word (Russell's circumplex of affect):
 *   valence  -1 sad .. +1 happy     → mode, progression, contour
 *   energy    0 calm .. 1 urgent    → tempo, density, register, articulation
 * The words (happy, sad, calm, tense, heroic, mysterious, playful, dreamy) are
 * named points in that plane, and any point in between is a mood too.
 *
 * Deterministic: the same spec and seed give the same notes, everywhere.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vls::theory {

/* "C4" = 60 (middle C), "A4" = 69, "F#3", "Bb2"; a bare pitch class ("Eb")
 * takes `default_octave`. Returns -1 on a word it cannot read. */
int parse_note(const std::string& s, int default_octave = 4);
std::string note_name(int midi);          // sharps: 61 → "C#4"
int parse_pitch_class(const std::string& s);   // "C" 0 … "B" 11, -1 if not

/* The modes and scales it knows, as semitone steps from the tonic. */
const std::vector<std::pair<std::string, std::vector<int>>>& scales();
bool find_scale(const std::string& name, std::vector<int>& steps);

struct Key {
    int tonic = 0;                        // pitch class
    std::string mode = "major";
    std::vector<int> steps = {0, 2, 4, 5, 7, 9, 11};
    /* The MIDI pitch of scale degree `d` (0 = tonic; negative and >6 wrap into
     * octaves) counted from the tonic in octave `octave` (4 = middle C's). */
    int pitch(int d, int octave = 4) const;
    bool contains(int midi) const;        // is this pitch in the key?
    int degree_of(int midi) const;        // nearest degree at or below (with octaves), for melodies
};
bool make_key(const std::string& tonic, const std::string& mode, Key& out, std::string& err);

struct Chord {
    int degree = 0;                       // 0-based scale degree of the root
    int size = 3;                         // 3 triad, 4 seventh
    std::string label;                    // as written ("vi", "V7")
    std::vector<int> tones(const Key& k, int octave = 4) const;   // MIDI, root position
};
/* Roman numerals ("I V vi IV", "i VI III VII", "ii7 V7 I") or degrees
 * ("1 5 6 4"), diatonic to the key: the key decides each chord's quality. */
bool parse_progression(const std::string& text, std::vector<Chord>& out, std::string& err);

struct TNote {
    int pitch = 60;
    double start = 0, length = 1;         // beats
    int velocity = 100;
};

struct Mood {
    std::string name;                     // the nearest named mood
    double valence = 0, energy = 0.5;
    std::string mode, progression;
    double bpm = 100;
    std::string arp = "up";               // up down updown downup broken alberti
    std::string contour = "arch";         // arch rise fall wave
    double density = 0.5;                 // 0..1: how many onsets per bar
    double gate = 0.9;                    // note length as a share of its slot
    int octave = 4;                       // melody register
    int velocity = 96;
};
/* A mood from the plane (continuous), or by name. */
Mood mood(double valence, double energy);
bool named_mood(const std::string& name, Mood& out);
const std::vector<Mood>& moods();

/* ── generators ─────────────────────────────────────────────────────────────
 * `beats_per_chord` beats per chord of the progression, cycled to fill `bars`
 * bars of `beats_per_bar`. */
struct Frame {
    Key key;
    std::vector<Chord> chords;
    int bars = 4, beats_per_bar = 4;
    double beats_per_chord = 4;
    const Chord& chord_at(double beat) const;
    double length() const { return (double)bars * beats_per_bar; }
};

std::vector<TNote> arpeggio(const Frame& f, const std::string& pattern, double rate /* notes per beat */,
                            int octave, int octaves, double gate, int velocity, uint32_t seed = 1);
std::vector<TNote> melody(const Frame& f, const std::string& contour, double density, int octave,
                          double gate, int velocity, uint32_t seed = 1);
std::vector<TNote> bassline(const Frame& f, double energy, int octave = 2, int velocity = 100);
std::vector<TNote> pad(const Frame& f, int octave = 3, int velocity = 70);
/* A short phrase on the key: chime fanfare sad-sting question answer rise fall */
bool motif(const Key& k, const std::string& name, std::vector<TNote>& out, int octave = 5, int velocity = 110);
const std::vector<std::string>& motif_names();

/* ── a whole piece from a mood ────────────────────────────────────────────── */
struct Part {
    std::string name;                     // melody arpeggio bass pad (or a motif's name)
    std::vector<TNote> notes;
    std::string wave = "triangle";
    double attack = 0.01, decay = 0.1, sustain = 0.8, release = 0.25, gain = 1, pan = 0;
};
struct Piece {
    Key key;
    Mood mood;
    std::vector<Chord> chords;
    int bars = 8, beats_per_bar = 4;
    double bpm = 100;
    std::vector<Part> parts;
};
struct ComposeSpec {
    double valence = 0, energy = 0.5;
    std::string mood;                     // a name overrides the numbers
    std::string key;                      // "" = chosen by the mood (A for minor modes, C for major)
    std::string mode;                     // "" = the mood's
    std::string progression;              // "" = the mood's
    int bars = 8;
    uint32_t seed = 1;
    std::vector<std::string> parts = {"melody", "arpeggio", "bass", "pad"};
};
bool compose(const ComposeSpec& spec, Piece& out, std::string& err);
/* A playable render snapshot (voices + graph: each part → a mix → a small room
 * → output) for the engine to define. `reverb` 0 leaves the room out. */
std::string snapshot(const Piece& p, double reverb = 0.25);

} // namespace vls::theory
