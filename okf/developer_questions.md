---
type: Questions
title: Developer questions
description: A living log of open decisions for the author to answer, each linked to the OKF section it affects. The companion to roadmap.md — roadmap says what we'll build; this says what we still need to decide.
tags: [status:current, audience:dev, confidence:asserted]
timestamp: 2026-07-06T00:00:00Z
---

Open decisions, newest concerns first. Each has a **lean** (my recommendation) so a
non-answer still has a sensible default. Answer inline, in chat, or via FaultSack notes;
answers get folded into the concepts and cleared from here.

> **2026-07-06:** the author answered the whole first batch (questions 1–7) via FaultSack
> notes. All seven are folded into the concepts — see the *decided* list below. The open
> questions that follow are the refined remainders those answers surfaced.

# Open

## 27. Are "song" and "soundscape" two nouns, or one mode? — DECIDED (author, 2026-11-22)

> **Answer:** two top-level nouns with their own verbs — `song.*` and
> `soundscape.*` — over one shared engine. The noun names authoring intent; the
> engine stays one. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: the author's Premiere/After Effects analogy — both make video, neither
is a parent of the other. The engine already has `Transport` vs `Free` clocks,
events, controls, rules and cues, so the distinction is authoring intent, not
engine capability. For the CLI that agents drive, the question is whether the
two words are (a) two top-level nouns with their own verbs (`song.*`,
`soundscape.*`), (b) one composition with a `mode` flag, or (c) no new nouns at
all — just conventions over the existing verb table.

**Lean: (a)** — two nouns for authoring/CLI vocabulary over one shared engine
and one project container. The noun names intent; the engine stays one.

## 28. What is the real discriminator — time, or responsiveness? — DECIDED (author, 2026-11-22)

> **Answer:** time anchor is the line; responsiveness follows from it. A song
> anchors its moments to transport position ("X at Y"); a soundscape anchors
> its moments to world state and events ("when X, do Y"). Responsiveness is a
> spectrum — adaptive music is responsive and still a song, a scheduled parade
> is fixed and still a soundscape. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: the author floated "interaction and response," then "time." Research:
adaptive game music (iMUSE: horizontal re-sequencing, vertical layering) is
responsive yet still a song; Brian Eno's generative music is responsive and
soundscape-like; a theme park's parade is scheduled yet lives in a soundscape.
Neither axis alone separates cleanly.

**Lean: the primary anchor is the line** — a song anchors moments to transport
position ("X at Y"); a soundscape anchors moments to world state and events
("when X, do Y"). Responsiveness follows: a song varies around a fixed timeline;
a soundscape has no fixed timeline to vary.

## 29. Is a song bounded, and a soundscape unbounded? — DECIDED (author, 2026-11-22)

> **Answer:** yes — a song is bounded or looping; a soundscape is unbounded. The
> CLI differs accordingly: `song` has play/stop/seek/duration; `soundscape` has
> start/stop with no seek or length. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: [time without a timeline](/concepts/time-without-timeline.md) already
says looping is the default and a fixed-length song is the special case; the
render domain gates export by a duration. A bounded/unbounded split gives the
CLI different verbs: `song` has play/stop/seek/duration; `soundscape` has
start/stop and no seek.

**Lean: yes** — a song is bounded or looping (a cycle, or a section sequence with
a shape); a soundscape is unbounded (runs until its world stops). That is the
practical CLI difference between the two nouns.

## 30. How do we name the sync topologies? (individual is not solitary) — DECIDED (author, 2026-11-22)

> **Answer:** two independent flags — `hearing` (individual | communal) ×
> `world.shared` (solo | shared) — four cells, no new single mode. Solo +
> individual stays today's default. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: the author — individualistic audio can have many people synced:
everyone in the same world, different positions, the same moment. #25 defined
individual vs communal output; [collaboration](/concepts/collaboration.md) §5 and
#19 separate editing-together from jamming. Two independent axes: output mode
(individual/communal) × world sharing (solo/shared), giving four cells.

**Lean: name the four cells as two flags, not one mode** — `hearing`
(individual/communal) × `world.shared` (solo/shared). Shared-individual
(multiplayer headphones: shared world + clock, local render) is the case to name
first, beside shared-communal (a park's zones).

## 31. Is the shared clock a song concept, a soundscape concept, or both? — DECIDED (author, 2026-11-22)

> **Answer:** both, as two different primitives — a shared transport (tempo +
> beat origin + offset estimate) for songs; shared world state + event log +
> wall-clock for soundscapes. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: #19 frames the shared clock as jamming — the same bar at the same
moment (a song). A soundscape syncs by shared world state plus an event log, and
scheduled moments (a parade at 2pm) need a shared wall-clock.

**Lean: both, as two primitives** — a shared transport (tempo + beat origin +
offset estimate) for songs; shared world state + event log + wall-clock for
soundscapes. The transport is one kind of shared state, not the whole of sync.

## 32. Which words become top-level nouns for agents, and which stay conventions? — DECIDED (author, 2026-11-22)

> **Answer:** song and soundscape are the only new nouns. Sfx stays a
> convention (a patch with `event-in`; the verb is `event {name}`);
> stem/bed/motif/sting stay as they are; "voice" is deferred until a client
> needs it. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: the CLI is how agents construct audio; the verb table (`describe`) is
the vocabulary. Candidates: song, soundscape, sfx, voice, stem, bed, motif,
sting, music. Some already exist (stem = an instance/group; bed = `spatial:
false`; motif/sting = theory), some are new (song, soundscape), one is ambiguous
("voice": singing stem / synth voice / dialogue).

**Lean:** adopt song and soundscape as nouns; keep sfx a convention (a patch
with `event-in`; the verb stays `event {name}`); keep stem/bed/motif/sting as
they are; defer "voice" until a client needs it. See
[song and soundscape](/concepts/song-and-soundscape.md).

## 33. What holds a song and a soundscape together in one project? — DECIDED (author, 2026-11-22)

> **Answer:** a dedicated container noun — **composition** — introduced now. A
> composition holds one world (the soundscape) and one or more transports
> (songs), which route into each other (a song's stem as an emitter in the
> world; a world's bed as a stem in a song). "Project" stays the document;
> "composition" is the musical container. **Folded into:**
> [song and soundscape](/concepts/song-and-soundscape.md).

(The question as asked:)

Context: neither is parent/child — a song can contain a soundscape bed, a
soundscape can contain music. So what is the container? Candidates: the project,
the session, the world, or a new "composition" noun.

**Lean: the project/session is the neutral container** — it may hold one world
(the soundscape) and one or more transports (songs), which route into each other
(a song's stem as an emitter in the world; a world's bed as a stem in a song).
No new container noun until a second one is actually needed.

## 26. Where do a world's rules live? — DECIDED (author, 2026-11-22)

> **Answer:** with whatever client uses the library; the GUI makes them too; the
> library ships basic default rules a client can override, carrying convenient
> music theory (happy/sad arpeggios and melodies, and default ones). **Built:**
> [world rules](/concepts/world-rules.md), [music theory](/concepts/music-theory.md).

(The question as asked:)

The world mixer's policies today are code with parameters: a budget, ducking rules,
rolloff models. A theme park will want rules a person writes ("when the parade is
within 50 m of a zone, lower its ambience and raise the band"). Two homes: (a) more
verbs and parameters in the World; (b) rules as data over the world's state —
Void Allomone's derive-only annotations are exactly "N sources state what should be
true about a set of subjects". **Lean: (b), when the first such rule is asked for**;
until then keep the World's policies few and orthogonal.

## 25. Is the world 3D for headphones? — DECIDED (author, 2026-11-22)

> **Answer:** audio construction is either **individual** (headphones, TVs and
> personal systems that mimic them) or **communal** (an audience, speakers for a
> crowd), all in one world; optimize for headphones and two speakers now.
> **Built:** listener `hearing` with ear cues for individual pairs and narrowed
> panning for communal ones ([world mixer](/concepts/world-mixer.md)). HRTF for
> elevation remains a refinement of the individual placement.

(The question as asked:)

Attached layouts place by azimuth only: a sound above you is in the middle. For
VR and headphones, elevation wants HRTF (a per-ear filter pair per direction).
**Lean: an `hrtf` listener mode as a W2 refinement** — the abstraction (a listener
is how sound reaches someone) does not change, only its placement function.

## 24. Is VLS Latin OS's system audio, or a client of it? — DECIDED (2026-11-22)

> **Answer (author: "ideally, VLS is our main sound system for latinOS"; "you
> decide"):** **VLS is Latin OS's main sound system** — reading (b). One engine is
> the system mixer; applications are its clients (each app's sounds are instances
> and groups in one shared world, its rules the app's own); Latin OS supplies the
> device backend (LITO behind `vls/device.hpp`). Not built now: the multi-client
> server (applications in separate processes over a socket, per-client namespaces
> and permissions) is a milestone of its own; `vls serve` is its seed, and nothing
> in the engine forecloses it. Recorded for Latin OS in its inbox.

(The question as asked:)

The author: *"We may even eventually use VLS for our core audio component in
LatinOS. However, that might involve something different."* Two readings. (a) VLS
stays an application-level library and Latin OS provides a device backend (a LITO
backend behind `vls/device.hpp`, like WASAPI is today). (b) VLS's engine becomes the
system mixer — every application's sound is a slot in one engine. **Lean: (a) now,
keep (b) open.** The device interface is written so (a) costs one backend, and
nothing in the engine forecloses (b): slots already are "many independent sources
mixed in lock step". See [device layer](/concepts/device-layer.md).

## 23. How does a game get its snapshots? (2026-11-22)

A game loads compiled snapshots. Today they come from the Python reference
(`python -m voidloops snapshot`) or the native compile (no Loops or midi-in yet).
**Lean: the native compile, once A10 lands** — then a game links `vls_audio` plus
the compile and ships `.vlp.json` projects, never JSON snapshots; until then the
Python CLI is the build step (the character studio's toolchain already is).

## 22. Link or process for Void Squid? (2026-11-22)

Squid asked (2026-10-13) whether it could start VLS as a process. Both exist now:
link `vls_audio_static` (C++, events by id; WASAPI shared mode runs ~10 ms periods in a
22 ms buffer here — event-to-sound latency is unmeasured, the character studio's test to run), or `vls serve`
(a line protocol over stdin/stdout). **Lean: link for games** (events at frame
rate, no pipe latency), the process for the studio and scripts that drive audio
from outside. Reply left in `../VoidSquid`.

## 21. Own every backend, or keep a compatibility layer? (2026-11-22)

"Becoming our own thing" argues for first-party backends everywhere; "play on
anything" today argues for miniaudio covering what we have not written. **Lean:
both, as a ladder** — first-party where the family runs (Windows done; Linux next,
then Android and Apple), the compatibility layer for the long tail until each rung
replaces it, then default it off. See [device layer](/concepts/device-layer.md).

## 20. What is a phone for, first? (2026-10-04)

Context: [collaboration](/concepts/collaboration.md) §6. Void Maiz has a touch
layer and an Android path; a phone cannot host VSTs. Three roles: **Remote**
(a joined peer that controls a desktop session and renders nothing), **Sketchpad**
(a Local project, native nodes only, brought into a session later), **Full peer**
(renders what it can, receives bounces for the rest).

**Lean: Remote first.** It is the cheapest and needs no audio engine on the
phone, and it exercises the whole LAN path. Whatever the answer, the streaming
engine is written portable from its first line (miniaudio has AAudio), so
Sketchpad stays open.

## 19. The shared clock for jamming: our own, or a license decision? (2026-10-04)

Context: [collaboration](/concepts/collaboration.md) §5. Playing together needs
every device to agree on tempo and a beat origin, and to estimate each peer's
clock offset. Ableton Link solves exactly this on a LAN, but it is GPLv2 or
commercially licensed, and the family is MIT.

**Lean: a small protocol of our own**, over Palabra's ephemeral channel (or a new
kind if presence's TTL/newest-wins shape is too coarse), measured once the
engine exists. Not needed for editing together, so it does not gate C3.

## 18. Tempo (and session meta) from `config` to content? (2026-10-04)

Context: [collaboration](/concepts/collaboration.md) §4. BPM has been `config`
since 2026-07-07, so a tempo knob never touched undo. `config` is peer-local
and **does not sync**, so in a session every device would play at its own
tempo.

**Lean: BPM becomes content**, a `measure` rune (Void Core 0.2.14: unit `bpm`,
level ratio), joined Lamport-latest like positions so two people turning it never
raise a dialog. The undo worry is answered by the session's compensating undo.
Device-only settings (audio device, buffer, monitor level) stay `config`.

## 17. Native wire relations — numeric `"i:j"` or the named `signal:src->dst` form? (2026-07-16)

The Python model writes wire relations as `audio:out->in` (self-describing,
name-stable); the reduce contract and Void Maiz's projection both speak the
linear numeric form `"i:j"` (port 0 = principal, aux 1..n in glyph declaration
order) — `render.py` already converts named→linear at compile time. The native
model must pick one. **Lean (proceeding on it): numeric in the model.** The
named form was a convenience of the era when nothing read relations but our own
code; now two consumers (Maiz projection, the reduce contract) pin the numeric
form, and port names live in glyph hints where the canvas displays them anyway.
Costs, honestly: relations stop being human-readable in raw state JSON, glyph
port order becomes a compatibility surface (append-only from here), and
Python-era projects need a one-shot relation translation on import (native
milestone 2). Multi-inlets (mix.in, sequence.arr) take ONE index for now —
fan-in wires share it — pending Maiz's spare-slot design (their backlog).
Affects [node types](/concepts/node-types.md), [own UI](/components/own-ui.md),
the roadmap's native era. Rider: does the native shell share
`default.vlp.json` with the Python editor? Lean: no — its own file
(`default.native.vlp.json`) until the importer lands; one project file with two
writers and two relation dialects would corrupt silently.

> **#16 DECIDED (2026-07-09, same day):** the author confirmed **C++20** — and
> widened the plan: the node UI layer becomes a **separate, generalizable
> project, Void Node** (`../VoidNode`, own OKF, founded today), on which the
> native VLS builds. Production order: recreate the existing VLS capability,
> better, piece by piece. Widgets-as-nodes is a Void Node founding feature.
> The Void Core C++ audit ran (C ABI ready; the reduce-at-the-Python-seam gap
> filed in `../VoidNode/MESSAGE_FOR_VOIDCORE.md`). The evaluation below is kept
> for the record; the living plan is Void Node's OKF + the roadmap's native era.
>
> **Settled 2026-10-04 (Void Mago asked):** there is no `../VoidNode` because
> **Void Node was renamed Void Maiz on 2026-07-13** (`../VoidMaiz`, namespace
> `maiz::`). Nothing was lost or folded in. Read every "Void Node" above as Void
> Maiz.

## 16. The native era — language & stack for the real VLS (author, 2026-07-09)

The author called it after the 2026-07-09 jam round: *"the actual VLS application
will be in a different language likely, and will have a more custom GUI that's more
responsive. I personally think we should just start development on that one, and
stop using python for things."* And the requirement that shapes everything:
libraries must have **enough control to log the UI itself** — node movements,
gestures, every interaction as a visible, replayable action (the dispatcher
principle, now applied to the whole application). *"If we need something with a LOT
of control and isn't available in another library, we might just have to make it
ourselves."*

What the stack must serve (in priority order):

1. **Void Core stays the substrate** — it's a C library; any serious language binds
   to it directly, in-process. The dispatcher remains THE seam: the GUI is a thin
   client that issues commands and reads state, exactly like the Python editor —
   that architecture is the part of the prototype that was always permanent.
2. **Total observability** → this argues hard for an **immediate-mode GUI**
   (Dear ImGui / egui family): every widget and every canvas interaction passes
   through our code every frame, so "log node movements" is a print statement, not
   a fight with a retained toolkit's hidden state. Qt-class toolkits are the
   opposite of what the author asked for.
3. **The audio engine**: streaming block rendering (the thing Python could never
   do — real-time DSP), the RemoteVstPlugin client re-implemented natively, the
   VST3/CLAP path, eventually the LMMS instrument harvests (C++ sources).
4. **Self-contained, vendorable pieces** (the LiteGraph lesson): single-file or
   near-single-file libraries we vendor with licenses, no framework lock-in.

**The two credible stacks:**

- **C++20** — least friction everywhere that matters: Void Core is C, the LMMS
  harvest is C++, the VST3 SDK is C++, RemoteVstPlugin's protocol code is C++.
  GUI: **Dear ImGui** (vendorable, MIT, the de-facto standard for exactly this
  kind of pro-audio tool) with a **node canvas of our own** on its drawlist
  (imnodes as the studied reference — small enough to own, which answers the
  author's "make it ourselves" instinct without rebuilding text input and docking).
  Audio I/O: **miniaudio** (single-file, public-domain/MIT) or RtAudio. This is
  also what dev-answer 7 quietly anticipated ("the C++ harvest makes constraints
  real").
- **Rust** — better safety/tooling story; egui (immediate-mode, observability-
  friendly), cpal for audio, clap-sys/vst3-sys exist. The cost: every LMMS/VST
  harvest crosses a language boundary, unsafe FFI at exactly the hot spots, and
  the node canvas + piano roll still end up hand-built (egui_snarl is young).

**Lean: C++20 + Dear ImGui + our own node canvas (imnodes-informed) + miniaudio**,
with the engine built FIRST (streaming renderer + RemoteVstPlugin client behind
the same snapshot contract `render.py` defines today) and the ImGui shell second.
The Python VLS **stays alive as the reference implementation and test harness** —
its model/compile semantics (`model.py`, `render.py`, the 16 test files) are the
spec the native engine must match, and it keeps working for jams during the port.
Rust remains the documented alternative if the author weighs safety over harvest
friction. Affects [own UI](/components/own-ui.md), [LMMS engine](/components/lmms-engine.md),
[realtime boundary](/concepts/realtime-boundary.md), the whole [roadmap](/roadmap.md).

## 14b. Widgets as nodes — the remaining half

The FOUNDATION SHIPPED 2026-07-08 (see decided #14a below): the `control` signal,
params as `p:<field>` inlets, and the utility kinds (value / math / map / compare +
`time-of-day`). Still open, the *widget* half proper:

- **Time-varying modulators** (LFO, envelope, a draggable `slider` node with a real
  slider ON its face) — blocked on per-block evaluation, i.e. streaming playback
  (roadmap item 3). Today control values evaluate once per render.
- **VST parameters as ports**: the RemoteVstPlugin protocol exposes
  `IdVstParameterCount`/`ParameterDump`/`SetParameter` — a vst node could grow
  `p:` inlets for the plugin's own automatable knobs. Design after the plugin
  window face gets real use.
- **Musical presets per effect** ("I don't know what numbers to put").

**Lean:** slider-on-node-face first (LiteGraph widgets host it naturally), LFO when
streaming lands. Affects [node types](/concepts/node-types.md), [own UI](/components/own-ui.md).

## 13. Does `sequence` subsume `sequencer`? (now: does `midi` subsume both?)

The sequence node is built (2026-07-08); `sequencer` is strictly a special case.
**New candidate (2026-07-08): the `midi` node** — same semantics as sequence, plus
the dedicated piano-roll window face the author asked for. If the midi node's UX
proves out in jam sessions, it subsumes *both* older kinds.

**Lean:** let the author live with `midi` for a while; if it becomes the reflex,
retire `sequencer` (keep `sequence` as the faceless/compact variant or fold it too).
Affects [node types](/concepts/node-types.md).

14a. **Params as ports — the foundation** *(shipped 2026-07-08, first wave of #14)*:
    the `control` signal type; every curated numeric field is a bindable `p:<field>`
    inlet (osc.tuning, effect.amount/feedback, mix/output/sample-in.gain,
    sampler.root, sequence/midi.transpose); utility kinds `value`, `math`
    (add/sub/mul/div/min/max/pow/mod, unwired inlets fall back to inline a/b),
    `map` (range), `compare` (lt/le/gt/ge/eq/ne → 1/0) and the `time-of-day` input
    (the author's DJ-dynamic example — hour 0–24, `override` pins it). Evaluated
    once per render at compile time (`voidloops/render.py::_eval_control`;
    `tests/test_utility.py` 7/7); per-block automation arrives with streaming.
    The widget half stays open as **14b** above.

15. **Node-graph front end** *(decided 2026-07-08, author: "yes! litegraph!")* →
    **vendor LiteGraph.js** (MIT, single-file, no CDN — stays self-contained) and
    rebuild the editor page on it, keeping the `/state`+`/cmd` dispatcher-client seam
    untouched so the migration is page-only. Study **Blender's UI design philosophy**
    during the port (Shift+A already borrowed; multi-select, marquee, zoom/pan,
    auto-reconnect come with the library) (→ [own UI](/components/own-ui.md)).

# Decided (2026-07-06, via FaultSack notes + inline answers) — folded into concepts

1. **Audio-backend holiday split** → the **compute holiday** is where VST implementation
   begins; holidays understood as *generators* (→ [instrument as holiday](/concepts/instrument-as-holiday.md);
   framing passed upstream to Void Core).
2. **How a sequencer holds notes** → mini-timelines *inside* nodes; MIDI survives the
   timeline's removal; the "sequence node" growth sketch (→ [time without a timeline](/concepts/time-without-timeline.md),
   [node types](/concepts/node-types.md)).
3. **v1 node set** → confirmed ("kinda right"), revisit later (→ open #10).
4. **Graph-flatten** → **data-authored Reduce rules**, not a hand-written pass — less
   efficient, far more expandable, and true to the interaction-net spirit
   (→ [the layers](/concepts/reducer.md), [roadmap](/roadmap.md) step 3).
5. **Wire typing** → **strict now** (reject mismatches; avoid crashes while prototyping);
   long-term, unprecedented connections become a *feature* the system interprets
   (→ [node types](/concepts/node-types.md), [rules & reversibility](/concepts/rules-and-reversibility.md)).
6. **Node granularity** *(delegated)* → modulators as params, promotable to nodes; far
   horizon: musically-relevant nodes as preset [Loops](/concepts/loop.md)
   (→ [node types](/concepts/node-types.md), [Loop](/concepts/loop.md)).
7. **UI toolkit** *(delegated)* → defer; first sound is headless; fastest throwaway
   canvas at step 5; final toolkit decided when the C++ harvest makes constraints real
   (→ [own UI](/components/own-ui.md)).
8. **Sequence-node ports / fundamental nodes** → don't treat any node as elemental;
   a **category layer** (input / time-event / generator / transform / combine / utility /
   Loop / output) that kinds *inherit* from, generalization-tested by the Blender thought
   experiment ("categories are domain-agnostic; signal types carry the domain")
   (→ NEW [node taxonomy](/concepts/node-taxonomy.md), [node types](/concepts/node-types.md)).
9. **Generated sound** *(delegated)* → it is a separate mantle: the **render mantle** —
   the flattened snapshot as a named net of generated description-runes with provenance;
   buffers never become runes implicitly; materialize is the one crossing; speakers are
   protected by the boundary limiter, not the math (→ [render domain](/concepts/render-domain.md)).
10. **v1 node set revisit** *(delegated)* → v1 five stand; second wave at step 6, each
    kind category-anchored: `midi-in`, `sample-in`, `sampler`, `vst-instrument`,
    `effect`, `vst-effect`, the sequence node (likely subsuming `sequencer`), utilities
    as needed (→ [node types](/concepts/node-types.md)). **Landed 2026-07-07** (all but
    the sequence node → open #12).
11. **Category inheritance in the glyph system** *(decided by code, 2026-07-07)* →
    exactly the lean: an additive `category` field on `NodeKind` (`voidloops/model.py`),
    plus `holiday: bool` for externally-backed kinds; the compiler pulls voices **by
    category** (`render.py::_pull_generators`), so new kinds slot in without compiler
    edits. Categories are conventions, not glyphs
    (→ [node taxonomy](/concepts/node-taxonomy.md)).
