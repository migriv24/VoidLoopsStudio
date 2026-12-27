---
type: Concept
title: The device layer — sound on anything
description: How VLS reaches a speaker on any machine. The interface is ours and every operating system's audio API is a backend behind it; first-party backends replace the vendored compatibility backend platform by platform (the ownership ladder). What exists (WASAPI, null, miniaudio), what each rung needs next (Linux, macOS/iOS, Android, Latin OS), and why VLS is a device client and not a driver.
tags: [status:current, audience:dev, confidence:asserted]
timestamp: 2026-11-22T00:00:00Z
resource: native/audio/include/vls/device.hpp
---

> The author, 2026-11-22: *"we should really double down and make sure that we
> could play audio on ANYTHING … currently it's not VLS's job to be the audio
> driver, or to communicate at all with audio sources directly. actually we've
> been using multiple other libraries … THIS is when we are starting the process
> to really becoming our own thing."*

# The interface is ours

`vls/device.hpp`: a `Backend` lists devices and opens a `Stream`; a stream pulls
**interleaved float at the engine's channel count** (stereo by default; a park's
16 or 64) on its own thread and folds it to the device's own layout when they
differ (`fold_channels`). A stream that dies on its own (a headset
unplugged) says so through `fault()` instead of going quietly silent. `open_stream`
tries backends in preference order — **first-party before compatibility, the null
device last** — so asking for "a device" never fails while the engine can run at
all; naming a backend is a person's choice and is reported, never silently
substituted.

The engine follows the device's rate (the stream reports it before it starts and
the engine rebuilds its programs at that rate), so nothing resamples on the way out.

# The ownership ladder

| rung | backend | status (2026-11-22) |
|---|---|---|
| Windows | **wasapi**, first-party: shared mode, event-driven, MMCSS "Pro Audio"; COM confined to the stream's own thread | built; verified on the author's Realtek output, 48 kHz, ~10 ms periods |
| everywhere | **null**, first-party: a clocked thread at real time, nothing heard | built; a server, a CI box, a machine with no sound card runs honestly |
| everything else | **miniaudio** (vendored, public domain / MIT-0): ALSA, PulseAudio, JACK, CoreAudio, AAudio, OpenSL, WebAudio, DirectSound, WinMM | compiled in by default (`VLS_COMPAT_MINIAUDIO`); verified through its WASAPI path |
| Linux | first-party **ALSA** (then PipeWire) | next — Void Mago builds us on Ubuntu 24.04 |
| macOS / iOS | first-party **CoreAudio** (AudioUnit) | later; Void Maiz's portable-apps page owns the app shell |
| Android | first-party **AAudio** | later; Interaction Combinators and Hormiga already ship Android shells |
| Latin OS | a **LITO** backend | far; the interface is written so an OS that is not Linux can be one more backend |

Each first-party rung removes one platform's reason for the compatibility layer to
exist; when the last one lands, `VLS_COMPAT_MINIAUDIO` can default off. Until then
it is what makes "anything" true today rather than eventually.

# A client, not a driver

VLS owns the **device client**: it opens what the operating system offers and fills
its buffers. It does not own kernel drivers, firmware or the hardware dictionary.
Those are other projects' questions: an audio interface's setup guide, its quirks
and its price are **Void Hammer** entries (its dictionary of hardware), and an
operating system's audio driver model is **Latin OS**'s. If Latin OS one day makes
VLS its system mixer, the seam is this interface: LITO provides a backend, and the
engine above it does not change.

# What the layer does not do yet

- **Input**: capture streams (a microphone into a `sample-in`, line in) — the
  interface is output only.
- **Exclusive / low-latency modes** (WASAPI exclusive, ASIO, JACK as first-party).
- **MIDI devices** (a keyboard into an `event-in` or a sequence).
- **Hot-plug following**: a dead stream reports its fault; reopening is the host's call.
