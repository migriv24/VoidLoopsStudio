---
type: Concept
title: The processor graph — how a patch runs
description: The engine's core since 2026-11-22. A patch compiles to a graph of named processors with ports, run once per block in topological order; a node's input is the sum of its edges, so a mix is a real bus, fan-out is a split, and a second port is a sidechain. An extensible registry of processor kinds; buses and sends between instances; why the old per-voice chains had to go.
tags: [status:current, audience:dev, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
resource: native/audio/include/vls/processor.hpp
---

# What it replaced, and why

Until 2026-11-22 every voice carried a private copy of its whole effect chain,
route by route. For linear effects that sounds the same as a bus. It was still
wrong in three ways that a world makes impossible to ignore:

- **Nonlinear processors were wrong.** A limiter after a mix limited each voice
  separately, so the sum could reach twice the ceiling.
- **Shared effects cost N times.** A reverb on the master ran once per voice.
- **Some shapes could not be said at all.** A send to a shared room, a sidechain
  (a voice-over pressing music down), a split into two paths.

# The shape

A snapshot's `graph` (`{"nodes": [{id, kind, params}], "edges": [{from, to, port?}]}`)
is the patch as the engine runs it:

- **Generators** (`osc`, `sampler`, `sample-in`, `vst-instrument`) are nodes whose
  buffer is their voices; the snapshot's `voices` carry their notes and triggers.
- **Processors** are every other node. Each block a processor's input on each
  **port** is the sum of every edge into that port; its output feeds every edge
  out of it. `port` defaults to `in`; a `compressor` also has `side`.
- **`input`** is a bus's entry: the sum of what other instances SEND to this one
  (below). Nothing is wired into it.
- **`output`** nodes are sinks; every output reaches the instance's stereo.

Nodes run in topological order (stable by declaration); a cycle is refused with a
sentence — audio feedback stays research ([loops & feedback](/concepts/loops-and-feedback.md)).

Snapshots written before the graph (no `graph` key) still load: the engine derives
a graph from their voice chains, exact for everything that format could say except
that a tag-routed rule becomes a per-voice insert.

# Tag-routed rules in a graph

`config.fx_rules` ("everything tagged drums gets reverb") becomes nodes inserted
right after the tagged node — `fx:<tag>:<k>@<node>` — or right before it when the
tagged node is an output. That is where "everything through this node gets the
effect" can be said in a graph; for a tagged mix it is genuinely a bus effect.

# The registry: where new functionality enters

`vls/processor.hpp`: implement `Processor` (`prepare`, `process` in place on
stereo, `param(name)` for live bindings, `reset`), describe it with a
`ProcessorInfo` (kind, ports, params, summary, whether it rings), and
`register_processor` it before the snapshots that use it load. `describe` lists
every kind with its ports and params, so agents and tools see the same table.

Built in: `gain`, `mix`, `output`, `delay`, `reverb`, `limiter`, `lowpass`,
`highpass`, `bandpass`, `compressor` (in + side), `vst-effect` (passes through
until native VST hosting). Each is the streaming form of `voidloops/backend.py`'s
arithmetic; `tests/test_native.py` holds the two to 16-bit resolution, sidechain
included.

# Buses and sends

A **bus** is an ordinary instance whose patch begins with an `input` node — in the
model, a `bus-in` node. Any instance can **send** a level of its sound (after its
gain and group gain, before placement) to a bus: `send {instance, bus, level}`, up
to four sends each. The engine renders instances first and buses after them; a
send that arrives after its bus rendered (a bus sending to a bus) is heard one
block later (~5 ms). A bus is placed, grouped and virtualized like anything else.

Placement and sends are independent: an instance with a zero placement matrix is
unheard dry but still sends (a footstep heard only in the room).

Measured 2026-11-22 (one thread, the author's machine): 200 emitters each with
its own reverb ran at 0.9x real time; the same 200 sending to one shared room ran
at 4.1x, and the engine's full 255 instances at 3.0x.

# Not yet

- The compressor has no model glyph: a sidechain needs a port-aware compile
  (today's pull follows every audio inflow as a route).
- Rendering is one thread; instances are independent until buses, so a parallel
  pass is the natural next step when a world needs it.
- Per-node multichannel processing: nodes are stereo; N channels happen at
  placement.
