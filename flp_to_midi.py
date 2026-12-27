#!/usr/bin/env python3
"""
flp_to_midi — convert an FL Studio project (`.flp`) into a Standard MIDI File.

This module is library-first: the same public functions are used by the thin
command-line wrapper at the bottom of the file and by any Python caller (VLS,
agents, notebooks).  Importing this module never touches ``sys.argv`` and
never writes a file unless you explicitly pass ``output_path``.

Public API
----------
    from flp_to_midi import parse_flp, convert_flp_to_midi, backend_status

    data = parse_flp("song.flp")
    print(data.version, data.tempo, data.ppq)

    result = convert_flp_to_midi("song.flp", "song.mid")   # writes song.mid
    result = convert_flp_to_midi("song.flp")               # no filesystem write
    midi_bytes = result.midi_bytes                         # Standard MIDI File bytes

    for status in backend_status():
        print(status.name, status.available, status.reason)

Return types / dataclasses
--------------------------
- :class:`FlpData` — normalised parse result: ``backend``, ``version``,
  ``tempo``, ``ppq``, ``title``, ``channels``, ``patterns``, ``notes``,
  ``playlist`` and ``warnings``.
- :class:`NoteEvent` — one note in source ticks (pitch, start, length,
  velocity, channel, pattern).
- :class:`PlaylistItem` — one playlist placement of a pattern/audio clip.
- :class:`ConversionResult` — ``data``, ``notes`` (arranged absolute-time
  notes), ``midi_bytes``, ``output_path`` (None when nothing was written),
  ``backend`` and ``warnings``.
- :class:`BackendStatus` — capability report for one parser backend.

Exceptions
----------
- :class:`FlpError` — base class for all converter errors.
- :class:`FlpParseError` — every configured parser backend failed; carries
  ``backend_errors`` as ``[(backend_name, error_message), ...]``.
- :class:`FlpUnsupportedBackendError` — an unknown ``--backend`` value.

Optional dependencies
---------------------
``flpkit`` (primary parser), ``PyFLP`` (read-only fallback parser) and
``mido`` (preferred MIDI writer) are imported lazily.  When any of them is
missing the module still imports; ``parse_flp`` falls back through
``flpkit → PyFLP → built-in raw parser`` and ``convert_flp_to_midi`` falls
back to a small stdlib SMF writer when ``mido`` is absent.  Use
:func:`backend_status` to report capabilities.

Known limitations (explicit)
----------------------------
The MIDI output contains only the musical performance: note pitch, start time,
length and velocity, tempo, PPQ, and channel/pattern names plus playlist
arrangement items as text meta events.  It does NOT contain audio samples,
mixer effects, plugin settings, automation data, or time-signature changes.
Audio stems still have to be rendered inside FL Studio itself — a `.flp`
stores *references* to those sounds, not the audio.
"""

from __future__ import annotations

import argparse
import dataclasses
import io
import logging
import struct
import sys
from pathlib import Path
from typing import Iterable, Iterator, Mapping, Optional, Sequence

log = logging.getLogger("flp_to_midi")

# ── FLP binary-structure facts (the stable, verified part of the format) ──────
# Every FLP is two chunks:
#   FLhd + u32 len(6) + (u16 file_format, u16 n_channels, u16 ppq)
#   FLdt + u32 len + event stream
# An event is one byte id whose high bits select the payload size:
#   id <  64   -> 1 data byte
#   id < 128   -> 2 data bytes (u16 LE)
#   id < 192   -> 4 data bytes (u32 LE)
#   id >= 192  -> varint length (7 bits/byte, high bit = continue) + payload
# Some ids (playlist items, in newer FL versions) break the classic range rule;
# `event_size_overrides` exists for exactly that case.
EVT_BYTE = 0
EVT_WORD = 64
EVT_INT = 128
EVT_TEXT = 192

EVT_VERSION = 199          # text   — FL version, e.g. "12.5.1"
EVT_TEMPO = 156            # int    — BPM × 1000 (little-endian)
EVT_TEMPO_COARSE = 66      # word   — legacy coarse tempo (pre-156 files)
EVT_TEMPO_FINE = 93        # word   — legacy fine tempo (pre-156 files)
EVT_CHANNEL_NEW = 64       # word   — rack channel IID (opens a channel block)
EVT_CHANNEL_TYPE = 21      # byte   — channel kind (5 = automation)
EVT_NAME_LEGACY = 192      # text   — legacy channel name
EVT_NAME_INTERNAL = 201    # text   — plugin internal name
EVT_NAME_USER = 203        # text   — user-visible channel name
EVT_PATTERN_NEW = 65       # word   — pattern index (opens a pattern block)
EVT_PATTERN_NAME = 193     # text   — pattern name
EVT_PATTERN_NOTES = 224    # text   — piano-roll notes blob (24-byte records)
EVT_ARRANGEMENT_NEW = 99   # word   — arrangement index
EVT_PLAYLIST = 233         # text   — playlist records (32- or 60-byte records)

NOTE_STRUCT = struct.Struct("<IHHIHHBBBBBBBB")   # 24 bytes per note
NOTE_SIZE = NOTE_STRUCT.size
PLAYLIST_BASE = 20480                            # FL's pattern/item discriminator
PLAYLIST_TRACK_SPACE = 500                       # track index is stored reversed
PL_RECORD_MIN = 32
PL_RECORD_NEW = 60

DEFAULT_PPQ = 96
DEFAULT_TEMPO = 120.0
DEFAULT_TITLE = "FL Studio project"

BACKEND_NAMES = ("flpkit", "pyflp", "internal")

# ── public exceptions ─────────────────────────────────────────────────────────


class FlpError(Exception):
    """Base class for every error raised by this module."""


class FlpParseError(FlpError):
    """All configured parser backends failed.

    ``backend_errors`` is a list of ``(backend_name, error_message)`` pairs so
    callers can inspect *why* each backend failed instead of parsing a string.
    """

    def __init__(self, message: str,
                 backend_errors: Sequence[tuple[str, str]] = ()) -> None:
        super().__init__(message)
        self.backend_errors = list(backend_errors)


class FlpUnsupportedBackendError(FlpError):
    """An unknown backend name was requested."""


# Backwards-compatible alias for the original error name.
FlpConversionError = FlpParseError

# ── normalised intermediate model ─────────────────────────────────────────────


@dataclasses.dataclass(frozen=True)
class NoteEvent:
    """One note in source ticks, pattern-relative."""
    pitch: int
    start: int
    length: int
    velocity: int
    channel: int          # FL rack channel IID
    pattern: int          # pattern index the note lives in

    def shifted(self, delta: int) -> "NoteEvent":
        return NoteEvent(self.pitch, self.start + delta, self.length,
                         self.velocity, self.channel, self.pattern)


@dataclasses.dataclass(frozen=True)
class PlaylistItem:
    """One placement of a pattern (or audio clip) on the arrangement."""
    position: int         # ticks
    length: int           # ticks
    track: int            # playlist track lane
    pattern: Optional[int]  # None for audio-clip items
    channel: Optional[int]  # None for pattern items
    group: int
    arrangement: int


@dataclasses.dataclass
class FlpData:
    """Everything the MIDI writer needs, regardless of which backend parsed."""
    backend: str
    version: str
    tempo: float
    ppq: int
    title: str
    channels: list[tuple[int, str]]      # (rack channel IID, name)
    patterns: dict[int, str]             # pattern index -> name
    notes: list[NoteEvent]
    playlist: list[PlaylistItem]
    warnings: list[str] = dataclasses.field(default_factory=list)

    def channel_name(self, channel: int) -> str:
        for iid, name in self.channels:
            if iid == channel:
                return name
        return f"Insert {channel + 1}"


@dataclasses.dataclass
class ConversionResult:
    """The result of :func:`convert_flp_to_midi`.

    ``midi_bytes`` always carries the rendered Standard MIDI File.  When
    ``output_path`` was given, the same bytes were written there; when it was
    omitted, nothing was written and ``output_path`` is ``None``.
    """
    data: FlpData
    notes: list[NoteEvent]          # arranged absolute-time notes
    midi_bytes: bytes
    output_path: Optional[Path]
    warnings: list[str] = dataclasses.field(default_factory=list)

    @property
    def backend(self) -> str:
        return self.data.backend

    @property
    def note_count(self) -> int:
        return len(self.notes)


@dataclasses.dataclass(frozen=True)
class BackendStatus:
    """Capability report for one parser backend."""
    name: str
    available: bool
    reason: str


def backend_status() -> list[BackendStatus]:
    """Report which parser backends are importable on this interpreter.

    ``internal`` is always available (stdlib only); ``flpkit`` and ``PyFLP``
    report their import error when missing.
    """
    import_names = {"flpkit": "flpkit", "pyflp": "pyflp"}
    statuses: list[BackendStatus] = []
    for name in BACKEND_NAMES:
        if name == "internal":
            statuses.append(BackendStatus(name, True, "built-in stdlib parser"))
            continue
        module = import_names[name]
        try:
            __import__(module)
        except ImportError as exc:
            statuses.append(BackendStatus(name, False, str(exc)))
        else:
            statuses.append(BackendStatus(name, True, "installed"))
    return statuses


def available_backends() -> list[str]:
    """The subset of :func:`backend_status` that is currently importable."""
    return [status.name for status in backend_status() if status.available]


# ── raw FLP stream primitives (used by the built-in backend and the
#    pattern-name augmentation for flpkit) ─────────────────────────────────────


def _flp_payload(data: bytes) -> bytes:
    """Split FLhd/FLdt and return the FLdt event-stream payload."""
    if data[:4] != b"FLhd":
        raise ValueError("not an FLP file: missing FLhd magic at offset 0")
    if len(data) < 8:
        raise ValueError(f"truncated FLhd chunk: file is only {len(data)} bytes")
    hd_len = int.from_bytes(data[4:8], "little")
    if hd_len < 6 or 8 + hd_len > len(data):
        raise ValueError(f"bad FLhd length {hd_len} at offset 4")
    dt_off = 8 + hd_len
    if data[dt_off:dt_off + 4] != b"FLdt":
        raise ValueError(f"no FLdt magic at offset {dt_off}")
    if dt_off + 8 > len(data):
        raise ValueError(f"truncated FLdt chunk header at offset {dt_off}")
    dt_len = int.from_bytes(data[dt_off + 4:dt_off + 8], "little")
    start = dt_off + 8
    if start + dt_len > len(data):
        raise ValueError(
            f"FLdt length {dt_len} at offset {dt_off + 4} overruns the file")
    return data[start:start + dt_len]


def _read_varint(payload: bytes, pos: int) -> tuple[int, int]:
    """Read a 7-bit-per-byte little-endian varint; return (value, new_pos)."""
    value = 0
    shift = 0
    while True:
        if pos >= len(payload):
            raise ValueError(f"truncated varint at stream offset {pos}")
        byte = payload[pos]
        pos += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, pos


def _iter_events(payload: bytes,
                 size_overrides: Optional[Mapping[int, int]] = None
                 ) -> Iterator[tuple[int, bytes]]:
    """Iterate (event_id, payload_bytes) over an FLdt stream.

    Graceful by construction: an event whose payload cannot be decoded raises
    (the caller catches it), but an *unknown* id is still framed correctly by
    its size class, so one unknown event can never corrupt the rest of the
    parse.
    """
    overrides = size_overrides or {}
    pos = 0
    end = len(payload)
    while pos < end:
        head = pos
        event_id = payload[pos]
        pos += 1
        if event_id in overrides:
            size = overrides[event_id]
        elif event_id < EVT_TEXT:
            size = 1 if event_id < EVT_WORD else 2 if event_id < EVT_INT else 4
        else:
            size, pos = _read_varint(payload, pos)
        if pos + size > end:
            raise ValueError(
                f"event {event_id} payload of {size} bytes at stream offset "
                f"{head} overruns the stream")
        yield event_id, payload[pos:pos + size]
        pos += size


def _decode_text(payload: bytes, unicode_text: bool) -> str:
    encoding = "utf-16-le" if unicode_text else "latin-1"
    try:
        return payload.decode(encoding).rstrip("\0")
    except UnicodeDecodeError as exc:
        raise ValueError(f"undecodable {encoding} text event: {exc}") from exc


def _version_uses_unicode(version: str) -> bool:
    """FL switched text events from ASCII to UTF-16-LE in version 11.5."""
    try:
        parts = [int(part) for part in version.split(".") if part != ""]
        return parts[:2] >= [11, 5]
    except ValueError:
        return False


def _decode_note_record(record: bytes, pattern: int) -> NoteEvent:
    (position, _flags, channel, length, key, _group,
     _fine_pitch, _u1, _release, _midi_channel,
     _pan, velocity, _mod_x, _mod_y) = NOTE_STRUCT.unpack(record)
    return NoteEvent(pitch=key, start=position, length=length,
                     velocity=velocity, channel=channel, pattern=pattern)


def _decode_playlist_blob(blob: bytes, arrangement: int,
                          warnings: list[str]) -> list[PlaylistItem]:
    """Decode playlist records at either the classic 32-byte stride or the
    newer 60-byte stride (FL 21+).  Unknown strides are skipped, never fatal.

    When the length is ambiguous (divisible by both strides), each candidate
    is checked against the record-head signature — ``pattern_base == 20480``
    and a reversed track index inside the 500-track space — exactly the rule
    flpkit applies.
    """
    if len(blob) == 0:
        return []
    candidates = [s for s in (PL_RECORD_NEW, PL_RECORD_MIN)
                  if len(blob) % s == 0]
    stride = next((s for s in candidates if _playlist_stride_fits(blob, s)),
                  None)
    if stride is None:
        warnings.append(
            f"playlist blob of {len(blob)} bytes fits no known record size "
            f"(tried {', '.join(str(s) for s in candidates) or 'none'}); "
            f"skipping playlist arrangement")
        return []
    items: list[PlaylistItem] = []
    for at in range(0, len(blob), stride):
        position, _base, item_index, length, track_rvidx, group = \
            struct.unpack_from("<IHHIHH", blob, at)
        is_pattern = item_index >= PLAYLIST_BASE
        items.append(PlaylistItem(
            position=position,
            length=length,
            track=PLAYLIST_TRACK_SPACE - track_rvidx,
            pattern=item_index - PLAYLIST_BASE if is_pattern else None,
            channel=None if is_pattern else item_index,
            group=group,
            arrangement=arrangement,
        ))
    return items


def _playlist_stride_fits(blob: bytes, stride: int) -> bool:
    """True when every stride-aligned record head carries the pattern_base
    signature (20480) and a track index inside the 500-track space."""
    for at in range(0, len(blob), stride):
        base = struct.unpack_from("<H", blob, at + 4)[0]
        rvidx = struct.unpack_from("<H", blob, at + 12)[0]
        if base != PLAYLIST_BASE:
            return False
        if not 0 <= PLAYLIST_TRACK_SPACE - rvidx <= PLAYLIST_TRACK_SPACE:
            return False
    return True


# ── backend 1: flpkit (primary) ───────────────────────────────────────────────


def _parse_flpkit(path: Path,
                  overrides: Optional[Mapping[int, int]],
                  warnings: list[str]) -> FlpData:
    try:
        import flpkit
    except ImportError as exc:
        raise ImportError(
            "flpkit is not installed; `pip install flpkit` to use the primary "
            "backend") from exc

    project = flpkit.read(path, event_size_overrides=dict(overrides) if overrides
                          else None)
    version = getattr(project, "fl_version", "") or ""
    unicode_text = _version_uses_unicode(version)

    # flpkit 0.9.x does not surface pattern *names*; recover them with a
    # tolerant pass over the same event stream (id 65 opens a pattern, id 193
    # names it).  If that scan fails we still have "Pattern N" fallbacks.
    patterns: dict[int, str] = {}
    try:
        patterns = _scan_pattern_names(path.read_bytes(), unicode_text, overrides)
    except Exception as exc:  # augmentation must never fail the whole parse
        log.warning("could not recover pattern names: %s", exc)

    # Ensure every pattern referenced by a note has at least a fallback name.
    for note in project.notes:
        patterns.setdefault(note.pattern, f"Pattern {note.pattern + 1}")

    channels = [
        (ch.index, ch.name or f"Insert {ch.index + 1}")
        for ch in sorted(project.channels, key=lambda c: c.index)
    ]
    notes = [
        NoteEvent(pitch=n.key, start=n.position, length=n.length,
                  velocity=n.velocity, channel=n.channel, pattern=n.pattern)
        for n in project.notes
    ]
    playlist = [
        PlaylistItem(position=i.position, length=i.length, track=i.track,
                     pattern=i.pattern, channel=i.channel, group=i.group,
                     arrangement=i.arrangement)
        for i in project.playlist
    ]
    tempo = float(project.tempo) if project.tempo is not None else DEFAULT_TEMPO
    title = getattr(project, "title", "") or path.stem
    return FlpData(backend="flpkit", version=version, tempo=tempo,
                   ppq=int(project.ppq), title=title, channels=channels,
                   patterns=patterns, notes=notes, playlist=playlist,
                   warnings=warnings)


def _scan_pattern_names(data: bytes, unicode_text: bool,
                        overrides: Optional[Mapping[int, int]]) -> dict[int, str]:
    payload = _flp_payload(data)
    names: dict[int, str] = {}
    current: Optional[int] = None
    for event_id, value in _iter_events(payload, overrides):
        if event_id == EVT_PATTERN_NEW and len(value) == 2:
            current = int.from_bytes(value, "little")
            names.setdefault(current, f"Pattern {current + 1}")
        elif event_id == EVT_PATTERN_NAME and current is not None:
            names[current] = _decode_text(value, unicode_text) or names[current]
    return names


# ── backend 2: PyFLP (read-only fallback) ─────────────────────────────────────


def _parse_pyflp(path: Path, warnings: list[str]) -> FlpData:
    try:
        import pyflp
        from pyflp.arrangement import PatternPLItem
    except ImportError as exc:
        raise ImportError(
            "PyFLP is not installed; `pip install PyFLP` to use the read-only "
            "fallback backend") from exc

    project = pyflp.parse(path)
    version = str(project.version) if project.version is not None else ""
    tempo = float(project.tempo) if project.tempo is not None else DEFAULT_TEMPO
    ppq = int(project.ppq)
    title = getattr(project, "title", None) or path.stem

    channels: list[tuple[int, str]] = []
    try:
        for ch in project.channels:
            name = getattr(ch, "name", None)
            if not name:
                name = getattr(ch, "display_name", None)
            channels.append((int(ch.iid), name or f"Insert {int(ch.iid) + 1}"))
    except Exception as exc:
        warnings.append(f"PyFLP channel extraction failed: {exc}")

    patterns: dict[int, str] = {}
    notes: list[NoteEvent] = []
    try:
        for pat in project.patterns:
            idx = int(pat.iid)
            patterns[idx] = getattr(pat, "name", None) or f"Pattern {idx + 1}"
            for note in pat.notes:
                channel = getattr(note, "rack_channel", None)
                if channel is None:
                    channel = getattr(note, "midi_channel", 0)
                notes.append(NoteEvent(
                    pitch=int(note.key), start=int(note.position),
                    length=int(note.length), velocity=int(note.velocity),
                    channel=int(channel), pattern=idx))
    except Exception as exc:
        warnings.append(f"PyFLP pattern/note extraction failed: {exc}")

    playlist: list[PlaylistItem] = []
    try:
        for arr_idx, arr in enumerate(project.arrangements):
            for track_idx, track in enumerate(arr.tracks):
                for item in track:
                    pattern: Optional[int] = None
                    channel: Optional[int] = None
                    if isinstance(item, PatternPLItem):
                        pattern = int(item.pattern.iid)
                    elif hasattr(item, "channel"):
                        channel = int(item.channel.iid)
                    playlist.append(PlaylistItem(
                        position=int(item.position), length=int(item.length),
                        track=track_idx, pattern=pattern, channel=channel,
                        group=int(getattr(item, "group", 0)),
                        arrangement=arr_idx))
    except Exception as exc:
        warnings.append(f"PyFLP arrangement extraction failed: {exc}")

    return FlpData(backend="pyflp", version=version, tempo=tempo, ppq=ppq,
                   title=title, channels=channels, patterns=patterns,
                   notes=notes, playlist=playlist, warnings=warnings)


# ── backend 3: built-in raw event-stream parser ───────────────────────────────


def _parse_internal(path: Path,
                    overrides: Optional[Mapping[int, int]],
                    warnings: list[str]) -> FlpData:
    data = path.read_bytes()
    payload = _flp_payload(data)

    # Header PPQ lives in the FLhd chunk (bytes 12..14 of the file).
    hd_len = int.from_bytes(data[4:8], "little")
    header = data[8:8 + hd_len]
    ppq = int.from_bytes(header[4:6], "little") or DEFAULT_PPQ

    version = ""
    unicode_text = False
    tempo: Optional[float] = None
    coarse: Optional[int] = None
    fine = 0
    title = path.stem
    channels: list[tuple[int, str]] = []
    patterns: dict[int, str] = {}
    notes: list[NoteEvent] = []
    playlist: list[PlaylistItem] = []
    current_channel: Optional[int] = None
    current_pattern: Optional[int] = None
    current_arrangement = 0
    channel_names: dict[int, str] = {}

    for event_id, value in _iter_events(payload, overrides):
        if event_id == EVT_VERSION:
            version = value.decode("ascii", errors="replace").rstrip("\0")
            unicode_text = _version_uses_unicode(version)
        elif event_id == EVT_TEMPO and len(value) == 4:
            tempo = int.from_bytes(value, "little") / 1000.0
        elif event_id == EVT_TEMPO_COARSE and len(value) == 2:
            coarse = int.from_bytes(value, "little")
        elif event_id == EVT_TEMPO_FINE and len(value) == 2:
            fine = int.from_bytes(value, "little")
        elif event_id == EVT_CHANNEL_NEW and len(value) == 2:
            current_channel = int.from_bytes(value, "little")
            channel_names.setdefault(current_channel,
                                     f"Insert {current_channel + 1}")
        elif event_id in (EVT_NAME_LEGACY, EVT_NAME_INTERNAL, EVT_NAME_USER):
            if current_channel is not None:
                name = _decode_text(value, unicode_text)
                if name:
                    channel_names[current_channel] = name
        elif event_id == EVT_PATTERN_NEW and len(value) == 2:
            current_pattern = int.from_bytes(value, "little")
            patterns.setdefault(current_pattern,
                                f"Pattern {current_pattern + 1}")
        elif event_id == EVT_PATTERN_NAME and current_pattern is not None:
            name = _decode_text(value, unicode_text)
            if name:
                patterns[current_pattern] = name
        elif event_id == EVT_PATTERN_NOTES and current_pattern is not None:
            if len(value) % NOTE_SIZE:
                warnings.append(
                    f"notes event of size {len(value)} is not a multiple of "
                    f"{NOTE_SIZE}; skipping pattern {current_pattern} notes")
                continue
            for at in range(0, len(value), NOTE_SIZE):
                notes.append(_decode_note_record(value[at:at + NOTE_SIZE],
                                                 current_pattern))
        elif event_id == EVT_ARRANGEMENT_NEW and len(value) == 2:
            current_arrangement = int.from_bytes(value, "little")
        elif event_id == EVT_PLAYLIST:
            playlist.extend(_decode_playlist_blob(value, current_arrangement,
                                                  warnings))

    if tempo is None and coarse is not None:
        tempo = coarse + fine / 1000.0
    channels = sorted((iid, channel_names[iid]) for iid in channel_names)
    # Track any channel referenced by a note but never opened by an event.
    known = {iid for iid, _ in channels}
    for note in notes:
        if note.channel not in known:
            channels.append((note.channel, f"Insert {note.channel + 1}"))
            known.add(note.channel)
    if not version:
        warnings.append("no FL version event found — not an FL Studio .flp?")
    return FlpData(backend="internal", version=version,
                   tempo=tempo if tempo is not None else DEFAULT_TEMPO,
                   ppq=ppq, title=title, channels=channels, patterns=patterns,
                   notes=notes, playlist=playlist, warnings=warnings)


# ── public parsing API ────────────────────────────────────────────────────────


def parse_flp(path: str | Path,
              *,
              backend: str = "auto",
              event_size_overrides: Optional[Mapping[int, int]] = None
              ) -> FlpData:
    """Parse an FL Studio project into :class:`FlpData`.

    Parameters
    ----------
    path:
        The ``.flp`` file to parse.
    backend:
        ``"auto"`` (default) tries ``flpkit``, then ``PyFLP``, then the
        built-in raw parser.  Pass ``"flpkit"``, ``"pyflp"`` or ``"internal"``
        to require one specific backend.
    event_size_overrides:
        Optional mapping of event id → payload size for ids where a specific
        FL version breaks the classic range rule (for example ``{233: 60}``).

    Returns
    -------
    FlpData
        Normalised parse result.  Non-fatal problems are collected in
        ``FlpData.warnings`` rather than raised.

    Raises
    ------
    FlpUnsupportedBackendError
        When ``backend`` is not one of the supported names.
    FlpParseError
        When every configured backend fails; ``.backend_errors`` lists each
        backend's failure reason.
    """
    source = Path(path)
    if backend not in ("auto", *BACKEND_NAMES):
        raise FlpUnsupportedBackendError(
            f"unknown backend {backend!r} (expected auto, "
            f"{', '.join(BACKEND_NAMES)})")

    order = (list(BACKEND_NAMES) if backend == "auto" else [backend])
    errors: list[tuple[str, str]] = []
    for name in order:
        warnings: list[str] = []
        try:
            if name == "flpkit":
                return _parse_flpkit(source, event_size_overrides, warnings)
            if name == "pyflp":
                return _parse_pyflp(source, warnings)
            if name == "internal":
                return _parse_internal(source, event_size_overrides, warnings)
        except Exception as exc:  # try the next backend; keep the reason
            log.debug("backend %s failed", name, exc_info=True)
            errors.append((name, str(exc)))
    raise FlpParseError(
        "no FLP parser backend succeeded for "
        f"{source.name}. " + " | ".join(f"{n}: {e}" for n, e in errors),
        backend_errors=errors)


# ── arrangement → absolute notes ──────────────────────────────────────────────


def _arranged_notes(data: FlpData,
                    warnings: Optional[list[str]] = None) -> list[NoteEvent]:
    """Flatten playlist items × pattern notes into absolute-time notes.

    Playlist items place patterns on the timeline; each placement duplicates
    the pattern's notes at the item's position.  Patterns that never appear in
    the playlist are appended after the last item so no notes are dropped.
    """
    if warnings is None:
        warnings = []
    by_pattern: dict[int, list[NoteEvent]] = {}
    for note in data.notes:
        by_pattern.setdefault(note.pattern, []).append(note)

    out: list[NoteEvent] = []
    referenced: set[int] = set()
    max_end = 0
    for item in data.playlist:
        if item.pattern is None:
            continue
        referenced.add(item.pattern)
        for note in by_pattern.get(item.pattern, []):
            shifted = note.shifted(item.position)
            out.append(shifted)
            max_end = max(max_end, shifted.start + shifted.length)

    if not data.playlist:
        # Patterns-only project: lay patterns out sequentially so each pattern's
        # internal timing is preserved and nothing overlaps.
        offset = 0
        for pidx in sorted(by_pattern):
            group = by_pattern[pidx]
            for note in group:
                out.append(note.shifted(offset))
            if group:
                offset += max(n.start + n.length for n in group)
        return sorted(out, key=lambda n: (n.start, n.pitch))

    # Append patterns that never made it onto the playlist (keeps every note).
    missing = set(by_pattern) - referenced
    if missing:
        warnings.append(
            f"patterns {sorted(missing)} have notes but no playlist items; "
            f"appended after the arrangement")
        cursor = max_end
        for pidx in sorted(missing):
            group = by_pattern[pidx]
            for note in group:
                out.append(note.shifted(cursor))
            if group:
                cursor += max(n.start + n.length for n in group)
    return sorted(out, key=lambda n: (n.start, n.pitch))


# ── MIDI rendering (bytes in, bytes out — no filesystem side effects) ─────────


def _render_midi(data: FlpData, arranged: list[NoteEvent],
                 include_metadata: bool) -> bytes:
    try:
        import mido  # type: ignore  # noqa: F401
    except ImportError:
        return _render_midi_stdlib(data, arranged, include_metadata)
    return _render_midi_mido(data, arranged, include_metadata)


def _render_midi_mido(data: FlpData, arranged: list[NoteEvent],
                      include_metadata: bool) -> bytes:
    import mido  # type: ignore

    mid = mido.MidiFile(ticks_per_beat=data.ppq)

    # Track 0: conductor — tempo lives here so the whole file shares it.
    conductor = mido.MidiTrack()
    mid.tracks.append(conductor)
    conductor.append(mido.MetaMessage(
        "track_name", name=data.title or DEFAULT_TITLE, time=0))
    if data.tempo > 0:
        conductor.append(mido.MetaMessage(
            "set_tempo", tempo=mido.bpm2tempo(data.tempo), time=0))

    # Optional metadata track: FLP-only information the MIDI spec can carry as
    # text meta events (harmless to players, valuable for round-tripping).
    if include_metadata:
        meta = mido.MidiTrack()
        mid.tracks.append(meta)
        meta.append(mido.MetaMessage("track_name", name="FLP metadata", time=0))
        meta.append(mido.MetaMessage(
            "text", text=f"format version: {data.version}", time=0))
        meta.append(mido.MetaMessage("text", text=f"ppq: {data.ppq}", time=0))
        for iid, name in data.channels:
            meta.append(mido.MetaMessage(
                "text", text=f"channel {iid}: {name}", time=0))
        for pidx in sorted(data.patterns):
            meta.append(mido.MetaMessage(
                "text", text=f"pattern {pidx}: {data.patterns[pidx]}", time=0))
        for item in data.playlist:
            ref = (f"pattern {item.pattern}" if item.pattern is not None
                   else f"channel {item.channel}")
            meta.append(mido.MetaMessage(
                "text",
                text=(f"arrangement {item.arrangement} track {item.track}: "
                      f"{ref} @ {item.position} ticks, "
                      f"length {item.length} ticks"),
                time=0))

    _append_note_tracks_mido(mid, data, arranged)
    buffer = io.BytesIO()
    mid.save(file=buffer)
    return buffer.getvalue()


def _append_note_tracks_mido(mid, data: FlpData,
                             arranged: list[NoteEvent]) -> None:
    import mido  # type: ignore

    by_channel: dict[int, list[NoteEvent]] = {}
    for note in arranged:
        by_channel.setdefault(note.channel, []).append(note)

    for channel in sorted(by_channel):
        track = mido.MidiTrack()
        mid.tracks.append(track)
        track.append(mido.MetaMessage(
            "track_name", name=data.channel_name(channel), time=0))

        # Absolute-tick event list so delta times stay exact even with
        # overlapping or out-of-order notes.
        events: list[tuple[int, int, int, int]] = []  # (tick, on?, pitch, vel)
        for note in by_channel[channel]:
            pitch = max(0, min(127, note.pitch))
            velocity = max(1, min(127, note.velocity))
            events.append((note.start, 0, pitch, velocity))
            events.append((note.start + max(1, note.length), 1, pitch, 0))
        events.sort(key=lambda e: (e[0], e[1], e[2]))

        midi_channel = channel % 16
        last = 0
        for tick, is_off, pitch, velocity in events:
            delta = max(0, tick - last)
            msg_type = "note_off" if is_off else "note_on"
            track.append(mido.Message(msg_type, channel=midi_channel,
                                      note=pitch, velocity=velocity,
                                      time=delta))
            last = tick


# ── stdlib SMF writer (used only when mido is unavailable) ────────────────────


def _render_midi_stdlib(data: FlpData, arranged: list[NoteEvent],
                        include_metadata: bool) -> bytes:
    by_channel: dict[int, list[NoteEvent]] = {}
    for note in arranged:
        by_channel.setdefault(note.channel, []).append(note)

    tracks: list[bytes] = []

    # Conductor track.
    conductor = bytearray()
    conductor += _std_meta(0x03, data.title or DEFAULT_TITLE)   # track name
    if data.tempo > 0:
        usec = int(round(60_000_000 / data.tempo))
        conductor += _std_meta(0x51, usec.to_bytes(3, "big"))   # set tempo
    conductor += _std_eot()
    tracks.append(bytes(conductor))

    if include_metadata:
        meta = bytearray()
        meta += _std_meta(0x03, "FLP metadata")
        meta += _std_meta(0x01, f"format version: {data.version}")
        meta += _std_meta(0x01, f"ppq: {data.ppq}")
        for iid, name in data.channels:
            meta += _std_meta(0x01, f"channel {iid}: {name}")
        for pidx in sorted(data.patterns):
            meta += _std_meta(0x01, f"pattern {pidx}: {data.patterns[pidx]}")
        for item in data.playlist:
            ref = (f"pattern {item.pattern}" if item.pattern is not None
                   else f"channel {item.channel}")
            meta += _std_meta(
                0x01, f"arrangement {item.arrangement} track {item.track}: "
                      f"{ref} @ {item.position} ticks, "
                      f"length {item.length} ticks")
        meta += _std_eot()
        tracks.append(bytes(meta))

    for channel in sorted(by_channel):
        trk = bytearray()
        trk += _std_meta(0x03, data.channel_name(channel))
        events: list[tuple[int, int, int, int]] = []
        for note in by_channel[channel]:
            pitch = max(0, min(127, note.pitch))
            velocity = max(1, min(127, note.velocity))
            events.append((note.start, 0, pitch, velocity))
            events.append((note.start + max(1, note.length), 1, pitch, 0))
        events.sort(key=lambda e: (e[0], e[1], e[2]))
        midi_channel = channel % 16
        last = 0
        for tick, is_off, pitch, velocity in events:
            delta = max(0, tick - last)
            status = (0x80 if is_off else 0x90) | midi_channel
            trk += _vlq(delta)
            trk += bytes([status, pitch, velocity])
            last = tick
        trk += _std_eot()
        tracks.append(bytes(trk))

    division = data.ppq
    out = bytearray(b"MThd")
    out += struct.pack(">IHHH", 6, 1, len(tracks), division)
    for trk in tracks:
        out += b"MTrk" + struct.pack(">I", len(trk)) + trk
    return bytes(out)


def _vlq(value: int) -> bytes:
    buf = [value & 0x7F]
    value >>= 7
    while value:
        buf.append((value & 0x7F) | 0x80)
        value >>= 7
    return bytes(reversed(buf))


def _std_meta(meta_type: int, text: str) -> bytes:
    data = text.encode("utf-8", errors="replace")
    return bytes([0x00, 0xFF, meta_type]) + _vlq(len(data)) + data


def _std_eot() -> bytes:
    return bytes([0x00, 0xFF, 0x2F, 0x00])


# ── public conversion API ─────────────────────────────────────────────────────


def convert_flp_to_midi(path: str | Path,
                        output_path: Optional[str | Path] = None,
                        *,
                        backend: str = "auto",
                        event_size_overrides: Optional[Mapping[int, int]] = None,
                        include_metadata: bool = True) -> ConversionResult:
    """Convert an FL Studio project to a Standard MIDI File.

    This is the single entry point used by both the CLI and library callers.

    Parameters
    ----------
    path:
        The input ``.flp`` file.
    output_path:
        Where to write the ``.mid`` file.  When omitted (or ``None``) the
        function performs no filesystem write and the bytes are available as
        ``result.midi_bytes`` — useful for in-memory/agent use.
    backend:
        See :func:`parse_flp`.
    event_size_overrides:
        See :func:`parse_flp`.
    include_metadata:
        When true, include the FLP metadata track (channel/pattern names and
        playlist items as text meta events).

    Returns
    -------
    ConversionResult
        The parsed data, arranged notes, rendered MIDI bytes, the output path
        (or ``None``), and any non-fatal warnings.
    """
    data = parse_flp(path, backend=backend,
                     event_size_overrides=event_size_overrides)
    warnings = list(data.warnings)
    arranged = _arranged_notes(data, warnings)

    # Surface data-quality problems as warnings instead of silently clamping.
    for note in arranged:
        if not 0 <= note.pitch <= 127:
            warnings.append(
                f"note pitch {note.pitch} outside MIDI range; clamped to "
                f"{max(0, min(127, note.pitch))}")
        if not 1 <= note.velocity <= 127:
            warnings.append(
                f"note velocity {note.velocity} outside MIDI range; clamped to "
                f"{max(1, min(127, note.velocity))}")

    midi_bytes = _render_midi(data, arranged, include_metadata)

    result_path: Optional[Path] = None
    if output_path is not None:
        result_path = Path(output_path)
        parent = result_path.parent
        if str(parent) and not parent.exists():
            parent.mkdir(parents=True, exist_ok=True)
        result_path.write_bytes(midi_bytes)

    return ConversionResult(data=data, notes=arranged, midi_bytes=midi_bytes,
                            output_path=result_path, warnings=warnings)


# ── CLI (thin wrapper — argument parsing and printing only) ───────────────────


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="flp_to_midi.py",
        description="Convert an FL Studio project (.flp) into a Standard MIDI "
                    "File (.mid) containing the musical performance.")
    parser.add_argument("input", type=Path, help="input .flp project")
    parser.add_argument("output", type=Path, help="output .mid file")
    parser.add_argument("--backend", choices=["auto", "flpkit", "pyflp",
                                              "internal"], default="auto",
                        help="parser backend (default: try flpkit, then PyFLP, "
                             "then the built-in raw parser)")
    parser.add_argument("--event-size-override", action="append",
                        metavar="ID=SIZE", default=[],
                        help="override a payload size for one event id, e.g. "
                             "233=60 (repeatable; useful for version-specific "
                             "record-size changes)")
    parser.add_argument("--no-metadata", action="store_true",
                        help="omit the FLP metadata track (channel/pattern "
                             "names and playlist items)")
    parser.add_argument("--log-level", default="INFO",
                        choices=["DEBUG", "INFO", "WARNING", "ERROR"],
                        help="logging verbosity (default: INFO)")
    return parser


def _parse_overrides(specs: Sequence[str]) -> dict[int, int]:
    overrides: dict[int, int] = {}
    for spec in specs:
        try:
            id_text, size_text = spec.split("=", 1)
            overrides[int(id_text)] = int(size_text)
        except ValueError as exc:
            raise ValueError(
                f"bad --event-size-override {spec!r} (expected ID=SIZE)") from exc
    return overrides


def _summarise(result: ConversionResult) -> None:
    data = result.data
    print(f"wrote {result.output_path}" if result.output_path is not None
          else "rendered in memory (no output_path given)")
    print(f"  backend:        {data.backend}")
    print(f"  FL version:     {data.version or 'unknown'}")
    print(f"  tempo:          {data.tempo:g} BPM")
    print(f"  PPQ:            {data.ppq}")
    print(f"  channels:       {len(data.channels)}")
    print(f"  patterns:       {len(data.patterns)}")
    print(f"  notes:          {len(data.notes)} source "
          f"({len(result.notes)} arranged)")
    print(f"  playlist items: {len(data.playlist)}")
    for warning in result.warnings:
        print(f"  warning:        {warning}")


def main(argv: Optional[Sequence[str]] = None) -> int:
    """CLI entry point.  All real work is delegated to :func:`parse_flp` and
    :func:`convert_flp_to_midi`; this function only handles arguments, logging
    and error reporting."""
    parser = _build_parser()
    args = parser.parse_args(argv)

    logging.basicConfig(
        level=getattr(logging, args.log_level),
        format="%(levelname)s: %(message)s",
        stream=sys.stderr)

    if args.input.suffix.lower() != ".flp":
        log.error("input file %s is not a .flp file", args.input)
        return 2
    if not args.input.is_file():
        log.error("input file does not exist: %s", args.input)
        return 2

    try:
        overrides = _parse_overrides(args.event_size_override) or None
        result = convert_flp_to_midi(
            args.input, args.output,
            backend=args.backend,
            event_size_overrides=overrides,
            include_metadata=not args.no_metadata)
        if not result.notes:
            log.warning("no notes found; the MIDI file will contain only "
                        "metadata")
        _summarise(result)
        return 0
    except FlpError as exc:
        log.error("%s", exc)
        return 1
    except (OSError, ValueError) as exc:
        log.error("%s", exc)
        return 1
    except Exception:
        log.exception("unexpected failure during conversion")
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
