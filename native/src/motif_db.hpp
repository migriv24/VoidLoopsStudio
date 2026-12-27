/*
 * native/src/motif_db.hpp — the project database layer for leitmotifs and
 * soundscapes, following Void Rancho's convention: the project is a Void Core
 * state document, and every motif/soundscape is a RUNE with a DECLARED GLYPH
 * and typed fields. Rancho stores exactly that document (one row per rune), so
 * a separate Void application — a Void Squid game, for instance — opens the
 * same project file and reads the motifs directly by glyph and tag.
 *
 * This layer never invents a second schema: the motif glyph's fields are the
 * columns (see glyphs.cpp), and every write is a dispatcher command
 * ("rune new motif …", "setjson …", "tag …"), so each row is explainable by a
 * command — Rancho's one rule.
 */
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace maiz { class Core; }

namespace vls {

struct DbNote {
    int pitch = 60;
    double start = 0, length = 1;   // beats (the leitmotif engine's unit)
    int velocity = 100;
};

struct DbMotif {
    std::string name, base, kind = "melodic", tonic = "C", mode = "major", timbre = "triangle";
    double bpm = 120;
    int beats_per_bar = 4;
    std::vector<std::string> transforms;
    std::vector<DbNote> notes;
    std::string key() const { return tonic + " " + mode; }
};

struct DbSoundscape {
    std::string name = "main";
    std::vector<std::string> motifs;
    std::vector<std::pair<std::string, std::string>> transitions;   // from, to
    std::map<std::string, std::string> states;                      // motif -> state
    std::vector<std::string> rules;                                 // rule JSON, verb args
    bool shared = false;
};

/* A rune-safe name for a motif (the rune id; the musical name lives in `name`). */
std::string motif_rune_name(const std::string& motif);

/* Save / load through the project state document. */
bool save_motif(maiz::Core& core, const DbMotif& m, std::string& err);
bool load_motifs(maiz::Core& core, std::vector<DbMotif>& out, std::string& err);
bool save_soundscape(maiz::Core& core, const DbSoundscape& s, std::string& err);
bool load_soundscape(maiz::Core& core, DbSoundscape& out, std::string& err);

/* JSON round-trip — the same shape the `leitmotif.*` verbs speak, so the GUI,
 * the CLI and the database agree on one representation. */
std::string motif_json(const DbMotif& m);
bool motif_from_json(const std::string& text, DbMotif& out, std::string& err);
std::string soundscape_json(const DbSoundscape& s);
bool soundscape_from_json(const std::string& text, DbSoundscape& out, std::string& err);

} // namespace vls
