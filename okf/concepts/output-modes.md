---
type: Concept
title: Individual and communal output modes
description: The two ways sound reaches people. Individual: one listener, a singular point in the world, audio generated relative to it (headphones). Communal: no single reference, the system mimics the world itself for a crowd (a theme park's lands). The sound-generation system takes world and position data as INPUTS — it neither controls position nor owns the world; the defaults are a blank, empty world and a center position, so non-spatial audio stays on the cheapest path.
resource: native/audio/include/vls/world.hpp
tags: [status:current, audience:dev, audience:library, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
---

> **The author, 2026-11-22:** source audio comes from a world, or from a set of
> loops made in the loop studio. Output has two modes. **Individual** — the
> listener has a singular point in the world, and what they receive is generated
> relative to that point (headphones walking through a world). **Communal** — the
> audio is not generated for one reference; the system mimics the world itself
> for many people moving through it (Disneyland: Fantasyland and Tomorrowland
> each speak their own music, and it transitions as visitors move between lands;
> nobody wears headphones). Communal audio can be dynamic too, but it is never
> tied to one listener. We build individual first — there is no physical park
> yet — but we establish the distinction now.

# The two modes, formalized

One world, one mixer, one engine. The two modes differ only in the **listener**
(the place sound is heard), never in the patch or the world.

| | Individual | Communal |
|---|---|---|
| who hears | one person | an audience, a crowd |
| reference point | a singular point; audio generated relative to it | none — many people, each their own spot |
| devices | headphones, earbuds, a TV, a personal system that mimics headphones | a park's speaker poles, a ceiling grid, a room's PA |
| the listener moves | with the person (`attached: true`) | not at all — it is fixed in the place (`attached: false`) |
| placement | by direction: pan law (a pair) or pairwise azimuth (3+), plus ear cues | by distance to each speaker (DBAP), no assumption where speakers stand |
| hard panning | allowed (full `width`) | never (`width` 0.6 by default: a source hard left still carries on the right) |
| ear cues | faked: interaural time (Woodworth), head shadow, a darker back | none — the room's own acoustics do that |
| dynamics tied to | the listener's movement | the world's state, not any one listener |
| `hearing` value | `individual` (the default) | `communal` |
| example | a person in headphones crosses a plaza | a plaza's poles cross-fade between lands as the crowd flows |

Both are one engine primitive under the hood ([`world.hpp`](native/audio/include/vls/world.hpp:71)'s
`Hearing`): a per-instance **placement matrix** (2 × channels gains) plus a
**per-channel delay and shade** (arrival time and lowpass). Individual mode spends
that primitive on ear cues; communal mode will spend it on speaker time-alignment
(a distant pole delayed so the nearest is heard first — H2). The engine renders
N channels either way ([audio library](/concepts/audio-library.md)).

The full placement story — rolloff, spread, beds, the budget, groups, ducking,
shared rooms — lives in the [world mixer](/concepts/world-mixer.md); this concept
is about the **output mode** and the **ownership boundary** around it.

# Inputs and defaults

The sound-generation system is a pure transform. What it consumes, and what it
never owns:

**Required** (without these there is nothing to compute):

1. **A patch** — a compiled render snapshot, the sound definition
   ([`Engine::define`](native/audio/include/vls/engine.hpp:143)). One or many;
   they are the "source audio from a world or from the loop studio."
2. **An output destination** — a device (speakers) or a file (bounce). This is the
   [output holiday](/concepts/render-domain.md): VLS renders to it, it never owns it.

**Optional** (spatial behavior, supplied by the host/client as inputs):

3. **World data** — emitters, listeners, groups, budgets, rules.
4. **Position data** — where emitters and listeners are, where they face, how
   they move.

The defaults make the spatial path disappear when a piece of audio doesn't need it:

| input | default | where |
|---|---|---|
| the world | **blank and empty**: no emitters, no listeners, no groups, no ducking, no rules | [`World::Impl`](native/audio/src/world.cpp:153) starts with empty `listeners` and `emitters` maps |
| position | **center** `{0, 0, 0}` | [`Vec3`](native/audio/include/vls/world.hpp:54) default-constructs to the origin; any listener or emitter that omits `pos` lands there |
| orientation | forward `{0, 0, 1}`, up `{0, 1, 0}` | [`ListenerSpec`](native/audio/include/vls/world.hpp:77) |
| hearing | `individual` | [`ListenerSpec`](native/audio/include/vls/world.hpp:74) |
| layout | stereo, L/R at ±30° on channels 0 and 1 | empty `speakers` means that layout ([`World::layout`](native/audio/src/world.cpp:358)) |
| placement in the engine itself | stereo onto channels 0/1 — i.e. centered | empty `SpawnOptions::matrix` ([`engine.hpp`](native/audio/include/vls/engine.hpp:86)) |
| the world object | **not built until first use** | [`Session::world()`](native/audio/include/vls/session.hpp:46) makes it lazily |

A plain `Session` — music playback, sound effects, offline render — therefore never
constructs a `World` at all. A constructed-but-empty `World` costs one updater
thread whose work is nothing (empty maps), and its `update()` is a no-op until
something is added. Position defaulting to the center is exactly what makes a
non-spatial song "just work": one emitter at the origin, one listener at the
origin, distance zero, unity attenuation.

# Who owns what (the boundary)

The governing rule: **VLS does not control position information, and it does not
own the world or its systems.** It receives world and position data as inputs and
turns them into sound. This is the same discipline the character studio's
[Playground](/../ClientStudio/okf/design/playground.md) keeps in its
"whose is what" table — the studio owns only the studio's mind, rules and speed; the
room and bodies are Void Squid's, gravity is Void Ocean's, the clips are Void
Onda's. Applied to audio:

| thing | owner |
|---|---|
| the world — scene graph, terrain, park map, room layout, physics, occlusion geometry | **the client** (a game, a park's show control, the DAW) |
| positions, orientations, movement over time | **the client** — the only thing that moves them |
| the patches and how they are synthesized | **VLS** (compile + engine) |
| relating emitters to listeners — placement, attenuation, perceptions, budget, ducking | **VLS's world mixer** — an optional host-side helper the client may use, or bypass and hand the engine matrices itself |
| the pure transform — matrices + cues + controls → samples | **VLS engine**; it never sees the world |
| the output seam — speakers, files | **the client's hardware/OS**, reached through the device layer ([output holiday](/concepts/render-domain.md)) |

The engine is already at the right end of this: it knows nothing of worlds or
positions. It knows **instances** and their **placement matrices and channel
cues** ([`engine.hpp`](native/audio/include/vls/engine.hpp:76)). By the time
anything reaches the audio thread, "where something is" has already been reduced
to per-instance gain numbers — which is precisely why the audio thread can run
lock-free and never read a scene.

# The layered contract

```
client's world (owns positions and the world)
   │  inputs, as verbs and controls:
   │  world.emitter · world.move · world.prop · world.set · world.event
   │  controls · events · cues
   ▼
world mixer  (optional, host-side, model rate ~50 Hz)
   │  computes placement matrices, channel cues, perceptions as locals
   ▼
engine  (pure transform: patches, instances, matrices, cues)
   │  process() on the audio thread — never sees the world
   ▼
device layer  (the output holiday: wasapi · null · miniaudio)
```

Two separable seams:

- **Client → world mixer**: world and position data as *data* (verbs, controls,
  events), not as objects VLS owns. The client's scene stays the client's.
- **World mixer → engine**: placement as *numbers* (matrices and cues), already
  host-computed at model rate. A client that doesn't want our world mixer can
  compute placements itself and call
  [`set_matrix`](native/audio/include/vls/engine.hpp:158) /
  [`set_channel_cues`](native/audio/include/vls/engine.hpp:171) directly — the
  engine neither knows nor cares where the numbers came from.

This is the drift test held: the client describes *where things are*; VLS computes
*what that sounds like*, and the host's audio backend does the actual computing of
samples. Positions never leak into the engine as anything but gains, delays and
shades.

# Why the default path stays lightweight

1. **The world is lazy.** [`Session::world()`](native/audio/include/vls/session.hpp:46)
   constructs it on first use. Songs and sound effects never pay for a world.
2. **An empty world does nothing.** No emitters, no listeners: placement loops
   over nothing, the budget and ducking iterate empty tables.
3. **Center is free.** The engine's default placement is already stereo-onto-0/1,
   the world's default position is the origin, and the listener's default is the
   origin — so the "empty world + center position" default is not a special
   mode; it is what the data structures already mean.
4. **Spatial work happens host-side at model rate, only when something spatial
   exists.** The audio thread's cost is unchanged by the presence or absence of
   a world.

# Lessons from spatial systems that already exist

Research pass, 2026-11-22. Our architecture differs from all of these — we own
the engine, and the world is host-side data — but the shared lesson is universal:
**the host owns geometry; the audio engine transforms it.**

| system | what it does | what VLS takes |
|---|---|---|
| **Wwise** (Audiokinetic) | game audio middleware: the game owns positions and sends listener/emitter transforms each frame; attenuation curves; virtual voices with priority; buses and ducking | host owns positions; world mixer computes placement; budget = virtual voices; groups/ducking |
| **FMOD** | same shape; events with parameters drive the mix | event-in patches; `world-in` controls as parameters |
| **Unity** | `AudioListener` + `AudioSource` read transforms from the scene graph; a `spatialBlend` knob | positions are scene data, never owned by the audio layer |
| **Unreal** | per-sound attenuation settings, a listener from the camera | rolloff models; the listener follows the camera (an attached listener) |
| **Godot** | `AudioStreamPlayer3D`; area-based reverb regions | regions as a W2 refinement (a zone that sets properties) |
| **OpenAL / OpenAL Soft** | app sets listener and source attributes; OpenAL Soft adds HRTF | verbs set positions; the engine is passive |
| **Steam Audio** (Valve) | physics-based HRTF, occlusion, reflection, reverb — the game supplies the geometry | the most sophisticated headphone path; geometry and occlusion stay with the client (W2) |
| **Resonance Audio** (Google) | ambisonic/HOA field rendering; order is a quality knob | HRTF/elevation as W2, order as a future knob |
| **Web Audio `PannerNode`** | HRTF or equal-power panning in the platform | individual mode's default; the equal-power-vs-HRTF toggle we already have as `binaural` |
| **Dolby Atmos / object audio** | objects + a renderer; beds for non-spatial material | spatial emitters vs beds (`spatial: false`) |
| **DBAP** (Lossius et al. 2009) · **VBAP** | distance- and direction-based panning math | already in [`world.cpp`](native/audio/src/world.cpp:59) for fixed and attached layouts |

**Most sophisticated to learn from:** Steam Audio (HRTF plus occlusion and
reflection from client geometry — the top of the headphone path), Wwise and FMOD
(the production spatial workflow: priorities, voice budgets, buses, per-event
parameters), and Dolby Atmos (the object/bed separation, which we already mirror).
**the character studio's Playground** contributes the *ownership* discipline rather than a
DSP technique: a "whose is what" table kept in every header, so no component
drifts into owning what belongs to the layer below it.

# Void Core vocabulary

- The output seam is the **output holiday**: rendering to speakers or a file is a
  holiday ([render domain](/concepts/render-domain.md)), one of Void Core's named
  holiday kinds. VLS renders to it; it never owns the destination.
- The world mixer is a host-side **adapter/domain** layer: it structures and
  orchestrates, and hands the engine numbers — it does not compute the client's
  world (the [drift test](/references/void-core.md)).
- World and position data arrive as **verbs and controls** — data, in the one verb
  table every client speaks ([audio library](/concepts/audio-library.md)) — never
  as objects VLS adopts from the host.
- **Individual vs communal is a property of the listener** (`hearing`), i.e. of
  the output, not of the patch, the emitter or the world. The same patch, the
  same world, two hearings — that is the whole distinction.

# What is built, and what is not

- **Built:** the `Hearing` enum and its two placements; individual ear cues;
  communal width; DBAP/VBAP; the lazy world; empty-world and center-position
  defaults; N-channel output; the matrix/cue engine primitive.
- **Not yet:** communal speaker time-alignment (H2 — the per-channel delay
  primitive with longer lines), elevation and HRTF, Doppler, occlusion, regions,
  distance-driven sends (W2). Each is a refinement of `place`, not a new concept —
  see the [world mixer](/concepts/world-mixer.md) "Not yet" and the
  [roadmap](/roadmap.md) audio-library era.

See also: [the world audio mixer](/concepts/world-mixer.md),
[VLS is an audio library first](/concepts/audio-library.md),
[the render domain](/concepts/render-domain.md),
[instrument as holiday](/concepts/instrument-as-holiday.md).
