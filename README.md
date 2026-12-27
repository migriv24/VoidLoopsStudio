# Void Loops Studio

**The Void family's audio library**, and the node-based studio built on it.
`vls_audio` plays compiled patches on any machine and lets a host move them
while they play: a game sets controls (`world:speed`) and sends events
(`land`), and the synthesizers answer, on the beat. The studio — a **node-based
DAW** (FL Studio / LMMS lineage, pivoted to dataflow) built from scratch **on top
of [Void Core](../VoidCore)** — is one client of that library.

## The audio library (`native/audio/`)

Stands alone: no Void Core, no Void Maiz, no UI. C++20 behind a C ABI.

```bash
cmake -S native/audio -B native/audio/build -G Ninja && cmake --build native/audio/build
native/audio/build/bin/vls devices                     # backends and output devices
native/audio/build/bin/vls tone                        # can this machine make sound?
python -m voidloops snapshot song.vlp.json -o song.json
native/audio/build/bin/vls play song.json              # live, on the best device
native/audio/build/bin/vls render song.json out.wav --loop   # a seamless cycle
native/audio/build/bin/vls describe                    # the verb table, as data
```

- **C++**: `vls/session.hpp` (`Session::dispatch(verb, json)`) or `vls/engine.hpp`.
- **C**: `vls/vls.h` — `vls_dispatch`, plus `vls_set_control` / `vls_send_event` by id
  for the per-frame path and `vls_process` for a host that owns its device.
- **Python**: `voidloops.native.NativeEngine`.
- **A process**: `vls serve` — one `verb json` line in, one envelope line out.

What it holds: **patches** (templates) spawned as any number of **instances**,
each with its own clock and local controls; patches run as **processor graphs**
(real buses, sidechains, a registry new kinds plug into); **N output channels**,
**groups**, **buses and sends**. On top, the **world audio mixer** (`vls/world.hpp`,
the `world.*` verbs): emitters and listeners — a player's ears or a theme park's
speaker poles — with distance, perceptions a patch reacts to, a voice budget and
ducking ([`okf/concepts/world-mixer.md`](okf/concepts/world-mixer.md)), for
individual hearing (headphones, with ear cues) or communal (a crowd). **World
rules** as data — defaults a client overrides — and **music theory**: moods on a
valence/energy plane, generated melodies, arpeggios and motifs, mood music that
changes on the bar ([`world-rules.md`](okf/concepts/world-rules.md),
[`music-theory.md`](okf/concepts/music-theory.md)).

Devices: first-party **WASAPI** and a **null** device (real time, silent), and
miniaudio as the compatibility backend for every other platform. Design:
[`okf/concepts/audio-library.md`](okf/concepts/audio-library.md),
[`okf/concepts/device-layer.md`](okf/concepts/device-layer.md).

The design lives in the OKF bundle under [`okf/`](okf/) — start at
[`okf/index.md`](okf/index.md), [`okf/roadmap.md`](okf/roadmap.md), and the open decisions
in [`okf/developer_questions.md`](okf/developer_questions.md). The governing idea: a DAW is
two machines — an **audio engine that computes samples** and a **project model that only
describes**. Void Loops owns the second (on Void Core) and orchestrates the first; it never
touches a sample buffer (the *drift test*). The project is a **node graph** (dataflow /
patching), not a timeline.

> Studying the bundle: point **FaultSack** (`../FaultSack`) at this repo — it builds the
> module map + study site the old in-tree `okf/viz/` viewer used to provide.

## Status

**The audio-library era (2026-11-22 →).** VLS is the family's audio library
first; the streaming engine, the device layer, the host session (slots,
controls, events, cues), the C ABI and the `vls` CLI are built, and the studio
plays what you edit. Next: Void Squid's audio seam, first-party Linux, the
sample library on Void Rancho (roadmap, *the audio-library era*).

**The native era (2026-07-09 →).** The Python prototype reached v1 (typed node
graph, real VSTs via the RemoteVstPlugin protocol, looping sequences, tag-routed
FX, the LiteGraph editor) and is now the **reference implementation + test
harness**. The real application is C++20 in [`native/`](native/), built on
**[Void Maiz](../VoidMaiz)** (our node-graph UI library; declared ready
2026-07-16) — milestone 1 (the shell skeleton: VLS glyph set, starter patch,
canvas/inspector/log/command-bar, project file) is in. The milestone list lives
in the roadmap's native build order.

## The native shell (`native/`)

```bash
cmake -S native -B native/build -G Ninja   # expects ../VoidMaiz (and its ../VoidCore) checked out
cmake --build native/build
ctest --test-dir native/build --output-on-failure
native/build/bin/vls_native                # opens ~/Documents/VoidLoopsProjects/default.native.vlp.json
```

The exe is self-contained (GCC runtime static-linked; only `libvoidcore.dll`
rides beside it). For a desktop launcher — the successor to the Python era's
`VoidLoops.bat` icon — run once after building:

```bash
powershell -ExecutionPolicy Bypass -File native/install_shortcut.ps1
```

Built with the msys64 **ucrt64** toolchain; if a test binary dies at load with
0xc0000139 under Git Bash, put `/c/msys64/ucrt64/bin` first on `PATH` (Git's
own `libstdc++-6.dll` shadows the right one).

## The Python reference implementation (`voidloops/`)

Depends on the `voidcore` package, installed **editable** from its repo (it
ships a native `libvoidcore.dll`, so it is not a PyPI package):

```bash
pip install -e ../VoidCore   # the foundation
pip install -e .                                             # this package
python -m voidloops --ui     # the LiteGraph editor on ~/Documents/VoidLoopsProjects/default.vlp.json
pytest                       # the 16-file behavioral spec the native build must match
```

Maintenance only (bug fixes, capture); new features land native-side.

### The import & leitmotif pipeline (`voidloops/importer/`)

Accepts FL Studio `.flp` and LMMS `.mmp`/`.mmpz` projects and translates them into
the VLS object model — parsing patterns, playlist arrangement, mixer routing,
automation, tempo/time-signature changes, instruments and samples — then estimates
key and structure, detects recurring melodic/harmonic/rhythmic leitmotifs, and
stores them in a searchable database with metadata (name, key, tempo, time
signature, instrumentation, source project, timestamps). An optional LLM layer
reasons over the parsed project with tools for describing it, proposing sections,
identifying motifs, generating descriptions and writing results.

```bash
python -m voidloops.importer song.mmpz --db leitmotifs.sqlite3
python -m voidloops.importer song.flp --json
# plain MIDI export — read a .flp without FL Studio, write a .mid
python flp_to_midi.py song.flp song.mid
```

```python
from voidloops.importer import import_project
result = import_project("song.mmpz", db_path="leitmotifs.sqlite3")
```

Conversion is a proposal for review, not a finished result: VLS is a node graph,
not a timeline, so arrangement/routing/automation are preserved as data and every
uncertainty is surfaced in `ImportResult.warnings`; database entries are written
`reviewed=False` until confirmed. LMMS parsing follows its own serializer
(authoritative); FLP parsing is best-effort over the proprietary format, with the
event map in `voidloops/importer/flp.py` as the single correction point.

## Layout

```
native/          the C++20 application (on Void Maiz) — where development happens
  audio/         vls_audio, the family's audio library (stands alone) + the `vls` CLI (cli/)
  src/glyphs.*   the VLS glyph set (ported from voidloops/model.py; numeric "i:j" wires)
  src/compile.*  patch → render snapshot, natively (render.py's semantics)
  src/app.cpp    the shell: canvas + inspector + audio panel + log strip + command bar
voidloops/       the Python reference implementation (model/render semantics = the spec)
  importer/      the DAW import & leitmotif pipeline (parsers → IR → analysis → database)
tests/           the Python test suite (the behavioral spec)
okf/             the design bundle (Open Knowledge Format) — the source of truth
```
