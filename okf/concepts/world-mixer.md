---
type: Concept
title: The world audio mixer
description: A mixer for any place that makes sound, not a game mixer. The world is made of emitters (things that make sound) and listeners (speaker layouts, attached to someone or fixed in the place); the mixer relates them — placement, distance, perceptions a patch can react to — and keeps a large world playable with a voice budget, groups, ducking and shared buses. A game and a theme park differ only in configuration.
tags: [status:current, audience:dev, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
resource: native/audio/include/vls/world.hpp
---

> **The author, 2026-11-22:** *"a live 'world audio mixer' not a game mixer,
> because we don't want to limit ourselves to game environments. this mixer could
> be used for anything, suppose like a theme park … we assume the world is
> creating sound, and we facilitate that process sort of, while having control
> over how the sound is created. we have to think very abstract."*

# The abstraction

The mixer does not know what a game, a park or a museum is. It knows two things
and the relation between them.

**Emitters — the world making sound.** A fountain, a ride, a crowd, a bird, a
footstep, a PA announcement. An emitter IS an engine instance of a patch, placed
at a position, with:

- **properties** the world sets (`intensity`, `anger`, `wetness`): controls local
  to that emitter, which shadow globals of the same name. One fountain patch,
  forty fountains, each its own intensity.
- **perceptions** the mixer computes for it every update and hands to it as locals:
  `emitter:distance`, `emitter:azimuth`, `emitter:audibility`. The mixer applies
  distance as loudness; **what distance sounds like beyond that is the patch's
  decision** — a patch can wire `world-in emitter:distance` into a lowpass, a
  reverb send, a pitch. This is "we facilitate the process, while having control
  over how the sound is created": the world says where, the patch says how.
- a clock (free-running by default: the world's sounds run on their own; music can
  use the transport), a group, a priority, and sends to buses.

**Listeners — somewhere sound is heard.** A listener is a **speaker layout**:

| | attached (moves with the listener) | fixed (stays in the world) |
|---|---|---|
| examples | ears, headphones, a camera, a VR headset | a park's speaker poles, a ceiling grid, a museum room |
| placement | by direction: the lateral pan law for a pair, pairwise panning by azimuth for 3+ (quad, 5.1, 7.1) | by distance to each speaker (DBAP): no assumption about where speakers stand |

Several listeners share or split the output channels: split screen, or a park's
zones each on its own channels.

# Individual and communal hearing

The author (2026-11-22, developer question #25): *"the way that audio is
represented seems to me that it's either individualistic or communal.
Individualistic audio would be in headphones. communal audio would assume an
audience and speakers that are more or less meant for a crowd … personal sound
systems (like on TVs) would still technically fall under individualistic … right
now, yes, we should optimize for headphones and 2 speaker systems."* All
listeners stay in one world either way.

- **Individual** (the default for attached layouts): one person's ears —
  headphones, a TV, a personal system. Placement adds the cues ears use: the far
  ear hears **later** (interaural time, Woodworth's model: about 0.66 ms at 90°)
  and **darker** (head shadow, a lowpass down to ~3 kHz), and a sound **behind**
  is darker in both (~9 kHz). This is what makes a headphone source feel placed
  rather than panned. `binaural: false` keeps plain panning.
- **Communal**: an audience. Nobody stands at the sweet spot, so a pair is never
  panned hard (`width`, 0.6 by default: a source hard left still carries on the
  right for the people standing there) and no ear cues are faked. A park's fixed
  poles are communal by nature (DBAP).

The engine primitive under the ear cues is general: a per-channel delay and
shade on each instance's placement. Communal systems will use it next for
speaker time-alignment (a distant pole delayed so the nearest one is heard first). The engine renders N channels
([audio library](/concepts/audio-library.md)); a listener's speakers name theirs.

The ownership boundary behind the two hearings — VLS takes world and position
data as inputs and never controls or owns them, with a blank, empty world and a
center position as the defaults — is formalized in
[individual and communal output](/concepts/output-modes.md).

# Placement

- **Distance attenuation** per listener: inverse (default), linear, exponential or
  none, between `min_distance` and `max_distance`; **beyond `max_distance` the
  emitter is not heard** — which is what lets it go virtual.
- **Spread** 0..1 blends a point toward "everywhere at once" (rain, wind, a crowd's
  roar).
- A **point** has one position, so its patch's stereo folds to its middle. An
  emitter with `spatial: false` is a **bed**: its own stereo kept, onto each
  listener's left and right speakers (area music, a room bus).

# Keeping a large world playable

- **Budget.** At most N emitters render, ranked by priority then audibility, with
  hysteresis. The rest are **virtual**: no CPU, their clocks still running, so a
  looping ambience comes back where it would have been.
- **Groups.** Buses with a gain: music, ambience, voice, effects.
- **Ducking.** A rule `{trigger, target, depth_db, threshold, attack, release}`:
  when the trigger group's level passes the threshold, the target group goes down.
  An announcement over the area music; a parade over the plaza.
- **Shared buses.** An emitter can be a bus (its patch starts with `bus-in`) that
  others send to: one room reverb for a plaza instead of one per footstep
  ([processor graph](/concepts/processor-graph.md)).
- **World properties**: global controls (`world:time`, `weather:rain`) every patch
  may read.

# How it runs

Host side, model rate: the World computes placements and perceptions on a host
thread (its own ~50 Hz updater, or the host's `update(dt)`) and hands them to the
engine as placement matrices and locals. Moving an emitter re-places it at once. The
audio thread never sees the world.

Driven by verbs like everything else: `world.listener`, `world.emitter`,
`world.move`, `world.prop`, `world.event`, `world.send`, `world.set`,
`world.group`, `world.duck`, `world.budget`, `world.update`, `world.status`
(`describe` lists them). The studio's audio panel has a top-down world view to
audition a patch as emitters around you.

# Two worlds, one mixer (the tests)

`native/audio/tests/world_test.cpp` runs both: a game listener with ears (left,
right, ahead, behind, turning to face the source) and a theme park with four
speaker poles (the fountain loudest at its own pole, a parade at the centre
shared by all four), plus perceptions colouring a patch, the budget handing a
voice from a bird that flew away to the next, ducking under an announcement, a bed
keeping its stereo, two listeners on split channels, and a plaza sharing one room.

# Not yet

- **Elevation, HRTF, Doppler, occlusion.** Attached placement is by azimuth; a
  fixed layout's attenuation is measured from the listener position (the zone's
  centre). Each is a refinement of `place`, not a new concept.
- **Regions** (a zone that sets properties when a listener enters it) and
  **distance-driven sends** (wetter when farther): today a patch does the latter
  itself through `emitter:distance`.
- **Python**: the world mixer lives in the engine (host side); the reference
  implementation has no world.
