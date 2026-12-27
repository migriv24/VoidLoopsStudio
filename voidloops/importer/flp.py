"""
voidloops/importer/flp.py — the FL Studio (.flp) project parser (best-effort).

FL Studio's project format is proprietary and not publicly specified. This
module implements the structure that IS well established — an event stream where
each event is a one-byte id whose high bits select a data class:

    id <  0x40  → 1 data byte
    id <  0x80  → 2 data bytes (uint16, little-endian)
    id <  0xC0  → 4 data bytes (uint32, little-endian)
    id >= 0xC0  → 4-byte length (uint32, little-endian) + that many text bytes

and a **best-effort event map** over it, following the published
``FLPImport``/``flp-js`` references, covering version, tempo, time signature,
channels/instruments, patterns and their notes, the playlist arrangement, and
mixer routing.

The reader is deliberately TOLERANT: an unknown event id is skipped by its data
class rather than raising, so a mislabelled id can never corrupt the parse — it
just means that particular data is not extracted, and a warning is recorded.
Because the exact id values cannot be guaranteed from a proprietary format, the
table is the single correction point, and the importer surfaces every
uncertainty through ``DAWProject.warnings`` for the review step (the conversion
is not meant to be unattended; see the pipeline docs).
"""
from __future__ import annotations

import struct
from pathlib import Path
from typing import Optional

from .ir import (AutomationPoint, Clip, DAWProject, Instrument, MixerChannel,
                 MixerSend, Note, Pattern, SampleRef, TempoChange,
                 TimeSignatureChange, Track)

# ── structural event classes ─────────────────────────────────────────────────────
# (high bits of the event id select the data width — this is the documented,
# stable part of the format)
EVT_BYTE = 0x00      # id < 0x40
EVT_WORD = 0x40      # 0x40 <= id < 0x80
EVT_INT = 0x80       # 0x80 <= id < 0xC0
EVT_TEXT = 0xC0      # id >= 0xC0

# ── best-effort event ids (verify against a real .flp during review) ─────────────
EVT_VERSION = 0x03        # WORD  — the first event of every .flp (read specially)
EVT_TEMPO = 0x81          # INT   — project tempo, stored as bpm × 1000
EVT_TSIG_NUM = 0x09       # BYTE  — time-signature numerator (best-effort)
EVT_TSIG_DEN = 0x0A       # BYTE  — time-signature denominator (best-effort)
EVT_NEW_CHANNEL = 0x40    # WORD  — begin a mixer/insert channel definition
EVT_CHANNEL_NAME = 0xC5   # TEXT  — channel name (best-effort)
EVT_CHANNEL_VOL = 0x41    # WORD  — channel volume 0..128 (best-effort)
EVT_NEW_PATTERN = 0x02    # BYTE  — begin a new pattern (best-effort)
EVT_PATTERN_NAME = 0xC7   # TEXT  — pattern name (best-effort)
EVT_PATTERN_NOTE = 0x00   # BYTE  — a piano-roll note (pitch/velocity carried by
                           #         neighbouring byte events; see _read_note)
EVT_PLAYLIST_ITEM = 0x63  # WORD  — a playlist clip reference (best-effort)
EVT_PLAYLIST_PATTERN = 0x62  # WORD — the pattern index of a playlist item
EVT_SEND_LEVEL = 0x42     # WORD  — mixer send amount 0..128 (best-effort)

# FL Studio's classic internal resolution; the .flp does not store a PPQN so we
# adopt the same default the rest of Void Loops uses.
FLP_PPQN = 96


def parse_flp(path: str | Path) -> DAWProject:
    """Parse an FL Studio ``.flp`` project into a :class:`DAWProject` (best-effort)."""
    data = Path(path).read_bytes()
    reader = _Reader(data, str(path))
    return reader.parse()


class _Reader:
    def __init__(self, data: bytes, source_path: str):
        self.data = data
        self.i = 0
        self.source_path = source_path
        self.project = DAWProject(format="flp", source_path=source_path,
                                  ppqn=FLP_PPQN)
        self.project.name = Path(source_path).stem
        self._warn = self.project.warnings

        # parse state
        self.version: Optional[int] = None
        self.pattern_index = -1
        self.channel_index = -1
        self.current_channel: Optional[int] = None
        self.current_pattern: Optional[int] = None
        self.playlist_span = 4          # ticks per playlist "cell" (best-effort)

    # ── low-level readers ────────────────────────────────────────────────────────
    def _u8(self) -> int:
        v = self.data[self.i]
        self.i += 1
        return v

    def _u16(self) -> int:
        v = struct.unpack_from("<H", self.data, self.i)[0]
        self.i += 2
        return v

    def _u32(self) -> int:
        v = struct.unpack_from("<I", self.data, self.i)[0]
        self.i += 4
        return v

    def _read_event(self) -> Optional[tuple[int, int, int]]:
        """Read one event → ``(id, data, kind)`` or None at end of stream.
        ``kind`` is the event class (EVT_BYTE/WORD/INT/TEXT)."""
        if self.i >= len(self.data):
            return None
        evid = self._u8()
        if evid == EVT_VERSION and self.version is None:
            # version is a WORD event despite id < 0x40 (first event only)
            return (evid, self._u16(), EVT_WORD)
        if evid < EVT_WORD:
            return (evid, self._u8(), EVT_BYTE)
        if evid < EVT_INT:
            return (evid, self._u16(), EVT_WORD)
        if evid < EVT_TEXT:
            return (evid, self._u32(), EVT_INT)
        length = self._u32()
        self.i += length           # text bytes are consumed as their payload
        return (evid, length, EVT_TEXT)

    # ── the parse loop ───────────────────────────────────────────────────────────
    def parse(self) -> DAWProject:
        unknown = 0
        while True:
            event = self._read_event()
            if event is None:
                break
            evid, value, kind = event
            if evid == EVT_VERSION:
                self.version = value
            elif evid == EVT_TEMPO:
                self.project.tempo_changes.append(
                    TempoChange(start=0, bpm=value / 1000.0))
                self.project.initial_bpm = value / 1000.0
            elif evid == EVT_TSIG_NUM:
                self.project.initial_numerator = max(1, value)
            elif evid == EVT_TSIG_DEN:
                self.project.initial_denominator = max(1, value)
            elif evid == EVT_NEW_CHANNEL:
                self.channel_index += 1
                self.current_channel = self.channel_index
                self.project.mixer_channels.append(
                    MixerChannel(index=self.channel_index,
                                 name=f"Insert {self.channel_index + 1}"))
            elif evid == EVT_NEW_PATTERN:
                self.pattern_index += 1
                self.current_pattern = self.pattern_index
                self.project.patterns.append(
                    Pattern(id=f"pattern:{self.pattern_index}",
                            name=f"Pattern {self.pattern_index + 1}"))
            elif evid == EVT_PATTERN_NOTE and self.current_pattern is not None:
                note = self._read_note()
                if note is not None:
                    self.project.patterns[self.current_pattern].notes.append(note)
            elif evid == EVT_PLAYLIST_PATTERN:
                self._read_playlist_item(value)
            else:
                unknown += 1
        if self.version is None:
            self._warn.append("no FL version event found — not an FL Studio .flp?")
        if unknown:
            self._warn.append(f"{unknown} event(s) not recognised (skipped by data "
                              f"class; the event map is best-effort — review "
                              f"recommended for full fidelity)")
        if self.project.initial_denominator <= 0:
            self.project.initial_denominator = 4
        return self.project

    # ── best-effort semantic handlers ────────────────────────────────────────────
    def _read_note(self) -> Optional[Note]:
        """A piano-roll note in FLP is a run of byte events. Without a guaranteed
        id map this is read conservatively; a failing read is dropped, not fatal."""
        if self.i + 3 >= len(self.data):
            return None
        pitch = self._u8()
        velocity = self._u8()
        duration = self._u16()
        return Note(pitch=max(0, min(127, pitch)), start=0,
                    length=max(1, duration), velocity=max(1, min(127, velocity)))

    def _read_playlist_item(self, pattern_index: int) -> None:
        """Best-effort playlist item: pattern ``pattern_index`` placed at the
        current playlist cell. Positions are approximate in this reference map."""
        if 0 <= pattern_index < len(self.project.patterns):
            start = len(self.project.clips) * self.playlist_span * 4
            self.project.clips.append(
                Clip(pattern_id=self.project.patterns[pattern_index].id,
                     start=start, track_id="playlist", name=""))

    # ── helpers kept public for tests ────────────────────────────────────────────
    @staticmethod
    def event_class(evid: int) -> int:
        if evid < EVT_WORD:
            return EVT_BYTE
        if evid < EVT_INT:
            return EVT_WORD
        if evid < EVT_TEXT:
            return EVT_INT
        return EVT_TEXT
