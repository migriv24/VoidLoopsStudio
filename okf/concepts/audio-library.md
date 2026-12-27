---
type: Concept
title: VLS is an audio library first
description: The 2026-11-22 reframing. Void Loops Studio is the Void family's audio library — the studio is one client of it, beside games (Void Squid, the character studio), scripts and, one day, Latin OS. The layering (model → compile → snapshot → engine → device), the host session (slots, controls, events, cues), the verb table and C ABI every client shares, the threading law, and what is not built yet.
tags: [status:current, audience:dev, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
resource: native/audio/
---

> **The author, 2026-11-22:** *"VLS should be an audio library first, making sure
> that we are all encompassing when it comes to audio … projects (like a
> client's sky game) use Void Squid as a game engine, but the audio engine
> comes from here … I want to have live gameplay interact with the actual
> synthesizers … VLS will be our audio library going forward for any void based
> thing that wants to use it … THIS is when we are starting the process to really
> becoming our own thing."*

# What changed, and what did not

**Changed:** the studio stopped being the product and became a client. The thing
the family depends on is `vls_audio` (`native/audio/`): a C++20 library with a C
ABI that turns a compiled patch into sound on whatever machine it runs on, and
lets a host — a game, an agent, the studio's own GUI — move it while it plays.

**Not changed:** the [compute boundary](/concepts/daw-architecture.md) and the
[realtime boundary](/concepts/realtime-boundary.md). The library consumes the
**render snapshot**, the immutable artifact the compile step makes from a Void Core
mantle. It never sees Void Core, Void Maiz or a dispatcher. That is not a
limitation; it is why a game can link it without linking a studio, and why the
audio thread can never read the model.

# The layers

```
 Void Core mantle (the patch)          the studio edits it; an agent edits it
        │  compile  (render.py · native/src/compile.cpp)
        ▼
 render snapshot (JSON)                 the realtime-boundary artifact; the contract
        │  load  (host thread: notes→samples, samples decoded, names→ids)
        ▼
 Program ── Instance                    immutable program + preallocated runtime state
        │  process  (audio thread: never locks, never allocates)
        ▼
 Engine ── Session ── verbs / C ABI     slots, controls, events, cues, meters
        │  pull
        ▼
 device layer                           wasapi · null · miniaudio(compat) — see device-layer.md
```

| layer | where | depends on |
|---|---|---|
| compile | `voidloops/render.py` (the spec), `native/src/compile.cpp` (first slice) | Void Core |
| engine + DSP | `native/audio/src/engine.cpp`, `dsp.hpp`, `program.cpp` | nothing |
| session + verbs | `native/audio/src/session.cpp`, `include/vls/session.hpp` | the engine, the device layer |
| C ABI | `native/audio/include/vls/vls.h`, `src/capi.cpp` | the session |
| device layer | `native/audio/src/device*.cpp` | the OS ([device layer](/concepts/device-layer.md)) |
| clients | the studio (`native/src/audio_panel.cpp`), `vls` CLI, `voidloops/native.py` | the session or the C ABI |

# The engine's vocabulary (0.2, the core rework of 2026-11-22)

- **Patch** — a snapshot defined once by name: a template, a kind of sound.
  Redefining it live-replaces every instance of it, crossfaded in place.
- **Instance** — one playing copy of a patch (`spawn` / `despawn`), any number per
  patch: a stem, a section, a fountain, the third footstep. Each has its own
  **clock** (the transport's, for music; or free-running from its spawn, for a
  world's sounds), its own **local controls** (which shadow globals of the same
  name), a gain, a group, sends, and a **placement matrix** onto the output
  channels. An instance can be **virtual**: no CPU, its clock running, so it comes
  back where it would have been. Slots are recycled (256 at once).
- **The processor graph** — how a patch runs: named nodes with ports, a real bus
  wherever edges meet, an extensible registry ([processor graph](/concepts/processor-graph.md)).
- **Channels** — the engine renders N output channels (stereo by default, up to
  32); instances render stereo and their 2×N matrix places them.
- **Groups** — buses of instances with a gain and a readable level.
- **Buses and sends** — an instance whose patch starts with `bus-in` is a bus;
  others send to it (one shared room).

On top of these, the [world audio mixer](/concepts/world-mixer.md) relates
emitters to listeners. The `load` / `slot` verbs of 0.1 remain: a patch and one
transport-clocked instance under one name.

# The host session — what a game holds

the character studio's proposal (2026-11-21), built:

- **Slots.** A slot is one loaded snapshot, by name: a stem, a section, a sound
  effect patch. `play` starts every autostart slot from its top **in lock step**.
  Reloading a slot while it plays **crossfades in place** (~20 ms) and keeps its
  position — a live edit is heard on the loop.
- **Controls.** A named number the host sets at model rate (`world:speed`). Declared
  by the host or by a snapshot's `world-in` nodes; **smoothed per block** (one-pole,
  `smooth` seconds) so a game moving it every frame is never zippered. A `world-in`
  wired through any control graph (`value`, `math`, `map`, `compare`, `time-of-day`)
  into a `p:<field>` inlet reaches the param live: the compile emits the graph as a
  **binding** (`{node, field, expr}`) and the engine re-evaluates it every block.
  Bindable live today: osc `tuning`, sampler `root`, voice `pan`, sample-in `gain`,
  sequence `transpose`, event-in `pitch`, effect `amount`/`feedback`, mix and output
  `gain`.
- **Events.** A named happening the host sends (`land`, `velocity 0.7`, `pan -0.2`).
  Every `event-in` listening plays a note on its voice, **quantized** to the
  transport (`now`, `1/16`, `1/8`, `beat`, `bar`); with the transport stopped it
  plays now, so sound effects work without music. A sound effect is a small patch
  with an `event-in` at its head — the game sends names, never holds a WAV.
- **Cues.** Start or stop one slot on a boundary (`cue {slot, action, at: bar}`),
  sample-accurately: sections that change on the bar, with the old one's tail
  ringing out. Slots meant to be cued load with `autostart: false`.
- **Gains, master, meters.** Ramped per block; peaks since the last `status`.

# One vocabulary everywhere

Every client speaks the same **verb table** — `describe` returns it as data, each
verb with its arguments and its effect class (`none`, `device`, `file`), which is
what an agent-driven host gates on (Void Maiz headless: audio is a loud effect).

```
version describe devices open close define forget patches spawn despawn instances
load unload slots play stop seek tempo cue gain active place local assign send
group master declare set controls event events tone status render
world.listener world.listener.remove world.emitter world.emitter.remove world.move
world.prop world.event world.send world.set world.group world.duck world.budget
world.update world.status
```

- C++: `vls::Session::dispatch(verb, json)`, or the typed `vls::Engine` calls.
- C: `vls_dispatch`, plus the hot path by id (`vls_control_id`/`vls_set_control`,
  `vls_event_id`/`vls_send_event`) and `vls_process` for a host that owns its device.
- Python: `voidloops.native.NativeEngine` (ctypes over the C ABI).
- A process: `vls serve` — one `verb json` line in, one envelope line out (Void
  Squid's 2026-10-13 question, answered: yes, VLS can be started as a process).
- The studio: every audio button is a verb, and lands in the log strip.

# The threading law

The same law as Void Unity's two clocks and Void Jelly's model-rate events, held
by construction:

- **Host calls** run on any host thread at model rate. They may allocate and may
  wait on each other (one producer mutex), never on the audio thread.
- **`process`** runs on the audio thread. It drains a lock-free command queue
  (installs, transport, cues, events, tones), reads controls from atomics, writes
  meters to atomics, and hands replaced instances back through a retire queue the
  host frees. Every buffer it touches was sized when the host built the instance.

# The reference is still the spec

The Python implementation (`voidloops/`) remains the behavioral spec. Every new
primitive landed in **both** places the same day — the envelope, noise, the
state-variable filter, per-output gain, the loop render — and `tests/test_native.py`
renders the same snapshot both ways and holds them to **16-bit resolution**
(envelope + filter + delay + reverb included). Where porting found reference bugs,
the reference was fixed first: a mix's gain was ignored, every output's gain
multiplied the whole mix, a set `0` read as unset, and only the first voice decided
the render window.

# Not built yet (honestly)

- **VSTs natively** (milestone 5): VST voices load, are silent, and say so; VST
  effects pass through dry.
- **Ogg Vorbis** decoding natively (WAV first-party; FLAC/MP3 via the compat layer).
- **Loops and `midi-in` in the native compile**: refused with a sentence; the
  Python reference compiles them, and its snapshots play in the engine.
- **Input** (microphones, line in) and **MIDI devices**: the device layer is output
  only.
- **Parallel rendering**: one audio thread renders every instance (measured: 255
  instances sharing one room at 3.0x real time on the author's machine).
- **Key-aware events** (an event's note snapped to the patch's scale) — quantized in
  time today, not in pitch.
- **A shared clock across machines** (#19) — the transport is per engine.

See [device layer](/concepts/device-layer.md), [the family](/references/family-2026-11.md),
[realtime boundary](/concepts/realtime-boundary.md), and the roadmap's audio-library era.
