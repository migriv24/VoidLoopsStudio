---
type: Concept
title: The project database (Rancho-compatible)
description: Leitmotifs, variations and soundscapes persist as declared-glyph runes in the Void Core state document the studio already saves — the artifact Void Rancho indexes — so a separate Void application (a Void Squid game) opens the same project file and reads the motifs directly. Plus the Leitmotif tab that authors them.
resource: native/src/motif_db.cpp
tags: [status:current, audience:dev, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
---

> The studio's project file is a Void Core state document, and **that is the
> database layer**: Void Rancho stores exactly such a document as rows (one rune
> per row, the glyph's fields as the columns), without ever declaring a schema
> of its own. Following that structure — not linking Rancho — lets any Void app
> open the same file and discover the motifs.

# The one rule, kept

Rancho's rule is "every row is explainable by a command." The motif layer keeps
it: each write is a dispatcher command (`rune new motif …`, `set …`, `setjson …`,
`tag …`) into the same state document the canvas already edits. No second
schema, no side file.

# The schema (the glyph's fields are the columns)

Two content glyphs, registered by [`register_glyphs`](/native/src/glyphs.cpp):

- **`motif`** — fields `name base kind tonic mode bpm beats_per_bar timbre
  transforms notes`. The scalar fields (`bpm`, `beats_per_bar`, `tonic`, `mode`,
  `kind`, `timbre`, `base`) are typed, so Rancho can range-query them; `notes`
  and `transforms` are the piano roll and the provenance, stored as one field
  each.
- **`soundscape`** — fields `name motifs transitions states rules shared`,
  holding the soundscape definition (which motifs, how the listener moves
  between them, each motif's state, the world-state rules).

A motif rune is tagged `+motif` and `+kind:<kind>`; a soundscape rune is tagged
`+soundscape`. A reader — a Void Squid game, an agent — finds them by glyph or
tag:

```text
ls --tag motif                 (Core)
store.select("main", "motif")  (Rancho)
```

# Why the complex fields are hex-encoded

The dispatcher's `set` escapes `"` and `:` in a value, so a compact JSON blob
(notes, transitions, states, rules — full of both) cannot be stored verbatim.
Those fields are therefore hex-encoded JSON strings; the scalar columns stay
plain and typed. The encoding lives entirely inside
[`motif_db.cpp`](/native/src/motif_db.cpp), and
[`motif_json`](/native/src/motif_db.hpp) returns the same shape the
`leitmotif.*` verbs speak — one representation across the GUI, the CLI and the
database.

# The Leitmotif tab

The Audio window gains a **Leitmotif** tab ([`draw_leitmotif`](/native/src/audio_panel.cpp)):

- a **piano roll** (pitch × beats; click to add, click again to remove, a
  length and velocity editor for the selected note);
- **identity fields** — motif name, tonic, mode, BPM, beats/bar, timbre;
- **declare / save** — writes the motif rune and dispatches
  `leitmotif.declare` to the engine, with the failure shown inline;
- **variations** — transpose ±7, retrograde, inversion, augmentation; each
  dispatches `leitmotif.vary`, persists the derived motif (linked to its
  `base`), and previews a statement;
- **soundscape authoring** — add motifs, set transitions and states, define
  world-state rules (`rules.define`), all persisted into the `soundscape` rune;
- an **honest capability line**: wave timbres and tick-scheduled statements are
  built; patch/VST voices, sample-accurate scheduling and cross-device sync are
  not yet.

# Round-trip and validation

Save and load round-trip through the state document (proven by
[`motif_db_test.cpp`](/native/tests/motif_db_test.cpp)), and the GUI, the CLI
verbs and the database all use `motif_json`'s shape, so a motif declared in the
CLI is readable in the tab and vice versa. Every failing declaration, variation
or persistence shows its error inline in the tab.

# Status

`current` (built 2026-11-22). Not yet: a `.rancho` deed beside the state
document (Rancho can import the state directly today), patch/VST voices as a
motif's timbre, and per-field typed queries beyond the scalar columns.

See also: [leitmotif](/concepts/leitmotif.md),
[song and soundscape](/concepts/song-and-soundscape.md),
[audio library](/concepts/audio-library.md).
