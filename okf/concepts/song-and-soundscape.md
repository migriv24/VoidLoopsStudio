---
type: Concept
title: Song and soundscape
description: Two authoring intents over one engine. A song anchors its moments to a transport — the voice sings X at Y, a moment is a position. A soundscape anchors its moments to world state and events — when X happens, Y plays, a moment is a condition. Neither contains the other (Premiere and After Effects, not parent and child). Plus the vocabulary around them (sfx, voice, stem, bed), and the sync topologies that make individual audio social.
resource: native/audio/src/composition.cpp
tags: [status:current, audience:dev, audience:library, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
---

> **The author, 2026-11-22:** a song and a soundscape are not parent and child —
> music lives inside a soundscape, and a soundscape can live inside a song. The
> analogy is Adobe Premiere and After Effects: both make video, both *can* make
> the same video, but each was designed with a different thing in mind. Time
> looks like the dividing line — a song links things to moments in time ("a
> voice sings X at Y"), a soundscape is about "when X happens, Y plays." VLS is
> mostly about soundscapes: responding to something and creating a sound from
> it. But they are not exclusive.

# The Premiere / After Effects frame

| | Premiere | After Effects |
|---|---|---|
| the primary mental model | the **timeline position** is primary — "the shot at 00:42" | the **composition and expressions** are primary — "when the slider passes X, do Y"; time is computed |
| you *could* make the same video | yes | yes |
| what you reach for when | the main work is an ordered sequence of moments | the main work is a system that reacts |

Applied to VLS: one engine, two authoring intents.

```mermaid
graph TD
  atoms[patches · loops · notes · emitters · listeners · rules · clocks] --> song[song intent]
  atoms --> soundscape[soundscape intent]
  song <-->|a song can embed a bed| soundscape
```

The atoms are shared. The intents differ. The engine does not care which you are
in — it already has both clocks, events, controls and rules.

# The two intents

| | **Song** | **Soundscape** |
|---|---|---|
| primary anchor | **transport position** | **world state + events** |
| the shape of "when" | a moment is a position: "the voice sings X at Y" | a moment is a condition: "when X happens, Y plays" |
| time | bounded or looping; the duration/arrangement is the shape | unbounded; the ruleset is the shape |
| who conducts | the clock | the world |
| responsiveness | varies *around* a fixed timeline (adaptive music: iMUSE's horizontal re-sequencing, vertical layering) | has no fixed timeline to vary — the response *is* the piece |
| reproducibility | play it twice, the same thing | runs until its world stops |
| VLS today | `Transport` clock, cues, slots, loops, [`music.mood`](native/audio/include/vls/music.hpp:1) | `Free` clock, emitters, [world rules](/concepts/world-rules.md), events, controls |

Neither is a parent or child:

- A **song can contain a soundscape** — a field-recording bed, a reactive
  section whose ambience follows a control, a room tone under the verses.
- A **soundscape can contain music** — mood music cued by a rule when a visitor
  enters a land ([`music.mood`](/concepts/music-theory.md)).

The difference is **which anchor is primary in the author's head**, exactly as
Premiere and After Effects differ in *emphasis*, not capability.

# Three axes worth keeping separate

1. **Time anchor** — positional (song) vs conditional (soundscape). **Decided
   2026-11-22:** this is the line; responsiveness follows from it.
2. **Responsiveness** — fixed vs reactive. A spectrum, not a line: adaptive
   music is reactive and still a song; a scheduled parade is fixed and still a
   soundscape.
3. **Sharing topology** — solo vs shared. The new axis: individual audio is not
   the same as solitary audio.

# Sync topology: individual is not solitary

The author: individualistic audio can have *many people synced together* —
everyone in the same world, each at their own position, at the same moment. That
is a multiplayer game's headphones: shared world, local render. It is not the
Disneyland case (shared world, shared speakers). Two independent axes:

| | individual output | communal output |
|---|---|---|
| **solo** | one person, headphones, one device | one device drives a space |
| **shared** | many people, headphones, one shared world + clock, each renders locally | many devices drive one park's zones, synced |

**Decided 2026-11-22:** two independent flags, not one mode — `hearing`
(individual | communal) × `world.shared` (solo | shared); solo + individual is
today's default.

- **solo individual** — the default: headphones, one listener, one engine.
- **shared individual** — multiplayer headphones: each device is a listener in
  one shared world; emitters are shared state, listeners are local.
- **solo communal** — one device renders a park or a room through fixed
  speakers.
- **shared communal** — several devices each drive a zone of one park, synced.

Sync primitives differ by intent ([collaboration](/concepts/collaboration.md) §5,
open #19):

- a **song** syncs by a shared **transport** — tempo + a beat origin + each
  peer's clock offset, so everyone hears the same bar at the same moment;
- a **soundscape** syncs by shared **world state + an event log**, plus a shared
  **wall-clock** for scheduled moments (the parade starts at 2pm for everyone).

The transport is *one kind* of shared state, not the whole of sync.

# Candidate vocabulary (for the CLI and agents)

The CLI is how agents construct audio; the verb table ([`describe`](/concepts/audio-library.md))
is the vocabulary. What deserves to be a noun, and what is only a convention:

| term | lean | maps to |
|---|---|---|
| **song** | adopt as a noun | transport + loops + cues + sections |
| **soundscape** | adopt as a noun | world + emitters + rules + events |
| **sfx** | convention, not a noun | a small patch with an `event-in` at its head; the verb is `event {name}` |
| **stem** | already a word | an instance/group on the transport (a submix part) |
| **bed** | already a word | `spatial: false` emitter placed onto every listener (area music, room tone) |
| **motif / sting** | already words | [`music.motif`](/concepts/music-theory.md), theory motifs |
| **voice** | defer until a client needs it | ambiguous: singing stem / synth voice (polyphony) / dialogue |
| **music** | already a word | the mood layer, `music.*` |
| **composition** | the container (decided #33) | one world (the soundscape) + one or more transports (songs), which route into each other |

**Decided 2026-11-22 (#32):** song and soundscape are the only new nouns; sfx is
a convention (`event {name}`); "voice" is deferred until a client needs it.

# Decisions (#27–#33, settled 2026-11-22)

- **#27** two nouns — `song.*` and `soundscape.*` — over one shared engine.
- **#28** time anchor is the line; responsiveness follows from it.
- **#29** a song is bounded or looping; a soundscape is unbounded.
- **#30** two flags — `hearing` × `world.shared` — four cells, no single mode.
- **#31** the shared clock is both: a shared transport for songs; shared world
  state + event log + wall-clock for soundscapes.
- **#32** song and soundscape are the only new nouns; sfx is a convention;
  "voice" is deferred.
- **#33** a dedicated container noun — **composition** — holds one world (the
  soundscape) and one or more transports (songs), which route into each other.

# Status

`current` (built 2026-11-22): the verb table is implemented — `composition.*`,
`song.*`, `soundscape.*` and the `world.shared` flag live in
[`vls/composition.hpp`](../../native/audio/include/vls/composition.hpp) and
[`composition.cpp`](../../native/audio/src/composition.cpp), routed by the
session and covered by
[`composition_test.cpp`](../../native/audio/tests/composition_test.cpp) (29
checks; the full audio suite is 5/5). Songs share the engine's one transport
(multiple simultaneous transports is future work); a `loop: false` song and
cross-device sync are recorded but not built yet.
