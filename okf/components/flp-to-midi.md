# FL Studio → MIDI converter (`flp_to_midi.py`)

## Goal

Read an FL Studio project (`.flp`) **without FL Studio installed** and produce a
Standard MIDI File containing the musical performance: note pitch, start time,
length and velocity, plus tempo, PPQ, channel/pattern names and playlist
arrangement items (as MIDI meta events).

The module is **library-first**: the CLI at the bottom of
[`flp_to_midi.py`](../../flp_to_midi.py:1) is a thin wrapper over the same
public functions available to VLS and other agents. It does **not** replace
[`voidloops/importer/flp.py`](../../voidloops/importer/flp.py), which feeds the
full import pipeline (IR → analysis → leitmotif database); the two share
format knowledge but serve different outputs.

## Public library API

Importing the module never touches `sys.argv` and never writes a file unless
`output_path` is passed.

```python
from flp_to_midi import parse_flp, convert_flp_to_midi, backend_status

data = parse_flp("song.flp")                       # FlpData
data = parse_flp("song.flp", backend="pyflp")      # require a backend
data = parse_flp("song.flp", event_size_overrides={233: 60})

result = convert_flp_to_midi("song.flp", "song.mid")  # writes song.mid
result = convert_flp_to_midi("song.flp")              # no filesystem write
midi_bytes = result.midi_bytes                        # Standard MIDI File bytes

for status in backend_status():
    print(status.name, status.available, status.reason)
```

Return types / dataclasses:

- [`FlpData`](../../flp_to_midi.py:178) — normalised parse result
  (`backend`, `version`, `tempo`, `ppq`, `title`, `channels`, `patterns`,
  `notes`, `playlist`, `warnings`).
- [`NoteEvent`](../../flp_to_midi.py:166) — one note in source ticks.
- [`PlaylistItem`](../../flp_to_midi.py:187) — one playlist placement.
- [`ConversionResult`](../../flp_to_midi.py:199) — `data`, `notes` (arranged
  absolute-time notes), `midi_bytes`, `output_path` (`None` when nothing was
  written), `backend`, `warnings`.
- [`BackendStatus`](../../flp_to_midi.py:222) — capability report.

Structured exceptions:

- [`FlpError`](../../flp_to_midi.py:119) — base class.
- [`FlpParseError`](../../flp_to_midi.py:127) — every backend failed;
  `.backend_errors` is a list of `(backend_name, error_message)` pairs.
- [`FlpUnsupportedBackendError`](../../flp_to_midi.py:140) — unknown backend.

Non-fatal problems are collected in `FlpData.warnings` / `ConversionResult.warnings`
rather than printed.

## Implementation plan

1. **Normalise the data model.** Define one [`FlpData`](../../flp_to_midi.py:178)
   structure that every parser backend must produce.
2. **Prefer `flpkit`** as the primary parser
   ([`_parse_flpkit()`](../../flp_to_midi.py:408)) because it reads *and*
   safely writes `.flp` files via raw byte surgery, and rejects malformed
   input with byte offsets rather than corrupting state.
3. **Evaluate `PyFLP` as a read-only fallback**
   ([`_parse_pyflp()`](../../flp_to_midi.py:476)) for its broader feature
   coverage; use it only to extract, never to write.
4. **Keep a built-in raw parser** ([`_parse_internal()`](../../flp_to_midi.py:545))
   as the last resort so the tool still works with zero third-party parser
   dependencies.
5. **Flatten the arrangement** (playlist items × pattern notes) into
   absolute-time notes ([`_arranged_notes()`](../../flp_to_midi.py:695)).
6. **Render MIDI bytes** with `mido` when available
   ([`_render_midi_mido()`](../../flp_to_midi.py:761)), and with a small
   stdlib SMF writer otherwise ([`_render_midi_stdlib()`](../../flp_to_midi.py:845)).
   Rendering returns `bytes`; writing is a separate, optional step in
   [`convert_flp_to_midi()`](../../flp_to_midi.py:931).
7. **Surface version/record-size drift** through `--event-size-override ID=SIZE`
   and per-event warnings instead of crashing.

## Architecture

```
.flp bytes
   │
   ├── flpkit   (primary)      ── careful, verified read/write, raises on truncation
   ├── PyFLP    (fallback)     ── read-only, widest feature coverage
   └── built-in (last resort)  ── stdlib-only raw event-stream parser
   │
   ▼
FlpData  (version, tempo, ppq, title, channels, patterns, notes, playlist)
   │
   ▼
arranged notes (absolute ticks)
   │
   ▼
render_midi  ──► bytes   (type 1: conductor + metadata + one track/channel)
   │
   └── optional output_path write (CLI passes it; library may omit it)
```

## Backend trade-offs

| Backend | Strengths | Weaknesses | Chosen role |
|---|---|---|---|
| `flpkit` | Dependency-free, read **and** safe write (raw byte surgery, self-verifying), raises `FlpError` with byte offsets, handles playlist record-size detection. | In 0.9.x it does not yet surface pattern *names*; those are recovered with a supplementary scan. | **Primary** |
| `PyFLP` | Broad, mature feature coverage (mixer, plugins, VST, time markers, arrangement), read-only extraction is reliable on supported interpreters. | Its serializer has historically produced files FL Studio refuses to open; the project warns against writing with it. | **Read-only fallback** |
| Built-in | No third-party dependency, transparent, easy to audit. | Minimal feature set (the events this tool needs only). | **Last resort** |

`backend="auto"` tries them in that order. A failed backend is recorded and the
next one is attempted, so a `PyFLP` incompatibility (for example, PyFLP 2.2.1
on Python 3.14) degrades gracefully rather than failing the conversion.

## How the FLP binary structure is parsed

### The two chunks

Every `.flp` is two chunks, little-endian:

```
"FLhd"  u32 len(=6)  u16 file_format  u16 n_channels  u16 ppq
"FLdt"  u32 len      <event stream>
```

`FLhd` carries the PPQ (ticks per quarter note) and channel count; `FLdt`
carries everything else. See [`_flp_payload()`](../../flp_to_midi.py:260).

### The event stream

`FLdt` is a stream of **Type-Length-Value events** in the same spirit as MIDI.
Each event is a one-byte id whose high bits select the payload size class:

| id range | payload |
|---|---|
| `id < 64` | 1 data byte |
| `64 ≤ id < 128` | 2 data bytes (u16 LE) |
| `128 ≤ id < 192` | 4 data bytes (u32 LE) |
| `id ≥ 192` | varint length (7 bits/byte, high bit = continue) + payload |

The event ids used by this tool are declared at
[`EVT_VERSION`](../../flp_to_midi.py:92) and following, and decoded by
[`_iter_events()`](../../flp_to_midi.py:297). Because an unknown id is still
framed by its size class, one unrecognised event can never corrupt the rest of
the stream.

### Version detection and text encoding

The first event is normally `199` — the FL version string (`"12.5.1"`). FL
switched its *text* events from ASCII to UTF-16-LE at version 11.5, so the
version is decoded first and
[`_version_uses_unicode()`](../../flp_to_midi.py:336) selects the encoding for
all later text events (channel names, pattern names, titles).

### Notes

Piano-roll notes arrive as event `224`, a blob of 24-byte records
([`NOTE_STRUCT`](../../flp_to_midi.py:107)):

```
position u32 | flags u8 | rack_channel u8 | length u32 | key u16 | group u16 |
fine_pitch u8 | _u1 u8 | release u8 | midi_channel u8 | pan u8 | velocity u8 |
mod_x u8 | mod_y u8
```

Each record yields pitch (`key`), start (`position`), length and velocity, plus
the FL rack channel, which becomes the MIDI channel and track assignment.

### Playlist arrangement

Playlist items arrive as event `233`, a blob of records whose **size changed
across FL versions** — classic projects use 32-byte records, FL 21+ uses
60-byte records. [`_decode_playlist_blob()`](../../flp_to_midi.py:353) detects
the stride from the blob length and validates the record-head signature:

```
position u32 | pattern_base u16 | item_index u16 | length u32 |
track_rvidx u16 | group u16 | ...
```

`item_index >= 20480` means a pattern clip (`item_index - 20480` is the pattern
index); otherwise it is an audio-clip reference to a channel. Track numbers are
stored reversed (`500 - track_rvidx`). Because this record size is exactly the
"evolving format" hazard, the API accepts `event_size_overrides={233: 60}` and
unknown strides are skipped with a warning rather than aborting.

## MIDI mapping

The output is a **type 1** MIDI file with `ticks_per_beat = FLP PPQ`:

- **Track 0 (conductor):** project title and a `set_tempo` meta event.
- **Metadata track:** FL version, PPQ, channel names, pattern names and playlist
  items as text meta events (players ignore these; they preserve the extracted
  arrangement data).
- **One note track per FL rack channel:** the flattened notes, with the channel
  name as the track name. FL channels beyond 16 wrap modulo 16 for the MIDI
  channel byte; the track name still identifies the original channel.
- Notes are emitted as exact `note_on`/`note_off` pairs sorted by absolute tick,
  so delta times stay correct even with overlapping notes.

Patterns that appear in no playlist item are appended after the arrangement so
no notes are silently dropped ([`_arranged_notes()`](../../flp_to_midi.py:695)).

## Usage

```bash
pip install -e ".[flp]"                 # mido + flpkit + PyFLP (optional)
python flp_to_midi.py song.flp song.mid
python flp_to_midi.py song.flp song.mid --backend pyflp
python flp_to_midi.py song.flp song.mid --event-size-override 233=60 --log-level DEBUG
```

From Python/agent code:

```python
from flp_to_midi import parse_flp, convert_flp_to_midi

data = parse_flp("song.flp")
print(data.version, data.tempo, data.ppq, data.warnings)

result = convert_flp_to_midi("song.flp")      # in-memory
open("song.mid", "wb").write(result.midi_bytes)
```

## Known limitations (explicit)

The MIDI output contains **only notes, timing and velocity** (plus tempo/PPQ and
the names/arrangement text metadata listed above). It does **not** contain:

- audio samples and audio clips,
- mixer effects and mixer routing,
- plugin/VST settings,
- automation data,
- time-signature changes.

Audio stems still require rendering inside FL Studio — a `.flp` stores
*references* to sounds, not the audio itself.
