---
type: Concept
title: One score on a shared clock
description: "Built 2026-11-25 (from the character studio): several machines hear the same music at the same moment when each seeks its transport to a clock they share. A seek now moves the transport and its beat grid, and enters the notes already sounding part-way (an oscillator at its phase, a sample at its frame, an envelope at its age); a Free instance can live on the shared clock (shared_phase) or begin part-way (start_s); the host can give the engine its day (set_hours). Measured: a late joiner renders the same samples as a machine that was there all along."
tags: [status:current, audience:dev, confidence:measured]
timestamp: 2026-11-25T00:00:00Z
resource: native/audio/include/vls/engine.hpp
---

Asked by a game whose players are on several machines in one world (the client's sky game,
`ClientStudio:/design/shared-sound.md`): *"audio is same across multiplayer (other than the actual player
and stuff, location, etc.)"*. The game has a world clock every machine agrees on; VLS only had to let a host put
its sound on it.

## The faces

| face | does |
| --- | --- |
| `Engine::seek(s)` | every Transport instance to `s` (modulo its cycle), **and** the transport and its beat grid (`transport_s`, quantising), **and** every Free instance with `shared_phase`; the notes already sounding at `s` are entered part-way (`join_in_progress`) |
| `SpawnOptions::shared_phase` / `EmitterSpec::shared_phase` | a Free instance (it runs whether the transport plays or not) whose phase is the transport's when it spawns and at every seek: a bed, a place's ambience, a soundtrack layer |
| `SpawnOptions::start_s` / `EmitterSpec::start_s` | where an instance's clock begins (modulo its cycle; negative too); a fresh instance that begins part-way enters its sounding notes |
| `music.biome {…, shared: true}` | the biome beds spawned on the shared clock |
| `Engine::set_hours(h)`, `hours()` | the hour the time-of-day expressions and the rules read; NaN (the default) is this machine's wall clock, as before |

**Entering a note part-way.** An oscillator's phase is `f · k / sr` from its note-on (never accumulated), so a
voice started with `kosc = offset` and its frequency set is at the phase it would have had; an envelope is a
function of its age (`env.k = offset`); a sample's read position is `offset × step`; a whole-loop `sample-in` is
started at its frame. What cannot be entered is what was never computed: a release tail or a reverb's tail of
what the machine missed, and noise (its generator's state is its history).

## Measured (`vls_shared_time_test`, 23 checks; all 7 suites pass)

* A late joiner that seeks to t renders the same samples as an engine playing since 0 (worst 10⁻⁵), and so at a
  year in.
* A seek moves `transport_s` to the shared time.
* `start_s` and `shared_phase`: a bed spawned late at the shared phase renders what one spawned early does; a seek
  moves a shared one and not a plain Free one.
* A 1.8 s pad that began before the seek is heard at once, at its phase (worst 10⁻⁴).
* `set_hours` wraps into 0..24; NaN gives the wall clock back.
* In the game, with its real patches: two sessions joined three seconds apart render the same score and soundtrack
  147 dB apart once the missed tails die (−22 dB in the joiner's first half second).

## Not yet

* A reseek cuts the sounding notes (released with the declick ramp) and re-enters them: right for a join, a small
  seam for a drift correction. Landing a correction on a bar line, or a tempo nudge, would hide it.
* Notes that wrap a cycle's end are not re-entered.
* The C ABI (`vls.h`) does not carry the new faces yet.
