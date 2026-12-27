"""
voidloops/importer/ir.py — the import intermediate representation (IR).

Both native parsers (FL Studio `.flp`, LMMS `.mmp`/`.mmpz`) reduce their very
different on-disk shapes into this one, source-agnostic structure. Everything
downstream — the VLS converter, the music-theoretic analysis, the leitmotif
database, the LLM tools — reads the IR and never touches a `.flp`/`.mmp` byte.

Design decisions:

- **Time is integer ticks.** Both source formats are tick-based (FL Studio PPQ
  per project; LMMS 192 ticks per 4/4 bar). The IR keeps source ticks and a
  `ppqn` so converters can rescale to the VLS project PPQN without float drift.
- **Patterns and clips are separated**, mirroring every DAW: a *pattern* holds
  notes relative to its own zero; a *clip* places a pattern on the timeline at
  an absolute tick. The same pattern may appear in many clips (that is exactly
  the repetition the leitmotif analysis looks for).
- **Arranged notes are derived, not stored.** `DAWProject.arranged_notes()`
  flattens clips × patterns into absolute-time notes for segmentation, key
  detection and motif mining. It is a pure function of the stored fields.

The IR is deliberately plain (`dataclass`s): it must round-trip through JSON for
the LLM tools and serialize cleanly for tests, so no exotic types.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Optional

# LMMS stores time in ticks where one 4/4 bar = 192 ticks (48 ticks per quarter
# note); FL Studio stores its own project PPQN (classically 96). Both are
# preserved here as "source ticks" and rescaled at the conversion boundary.
LMMS_TICKS_PER_BAR = 192
LMMS_PPQN = 48          # 192 ticks / 4 quarter notes


@dataclass
class Note:
    """One note, in source ticks, inside its pattern."""
    pitch: int              # MIDI note number (60 = C4)
    start: int              # ticks from the pattern's own zero
    length: int             # ticks
    velocity: int = 100     # 1..127
    channel: int = 0        # MIDI channel, when the source distinguishes one
    pan: int = 0            # -100..100, when the source provides it

    def shifted(self, delta: int) -> "Note":
        return Note(self.pitch, self.start + delta, self.length,
                    self.velocity, self.channel, self.pan)


@dataclass
class TempoChange:
    start: int      # absolute ticks
    bpm: float


@dataclass
class TimeSignatureChange:
    start: int          # absolute ticks
    numerator: int
    denominator: int


@dataclass
class AutomationPoint:
    target: str     # a stable target name, e.g. "master:volume", "track:lead:pan"
    start: int      # absolute ticks
    value: float


@dataclass
class SampleRef:
    """A referenced audio file (a sample clip or a sampler's source)."""
    path: str
    name: str = ""


@dataclass
class Instrument:
    """A sound source. `kind` is one of: synth, sampler, vst, sample, unknown."""
    id: str
    name: str = ""
    kind: str = "unknown"       # synth | sampler | vst | sample | unknown
    plugin: str = ""            # the original plugin name (TripleOscillator, Fruity…)
    sample: Optional[str] = None  # sample path for samplers
    preset: str = ""            # VST preset name, when known
    params: dict = field(default_factory=dict)

    @property
    def timbre_label(self) -> str:
        """A human-readable voice description for motif metadata."""
        if self.sample:
            return self.sample
        if self.plugin:
            return self.plugin
        return self.name or self.id


@dataclass
class Pattern:
    id: str
    name: str = ""
    notes: list[Note] = field(default_factory=list)

    @property
    def length_ticks(self) -> int:
        return max((n.start + n.length for n in self.notes), default=0)


@dataclass
class Clip:
    """One placement of a pattern (or a one-off clip) on the timeline."""
    pattern_id: str
    start: int                  # absolute ticks
    length: int = 0             # 0 = the pattern's own length
    track_id: str = ""
    name: str = ""


@dataclass
class Track:
    """A timeline lane. `kind` mirrors LMMS: instrument, sample, pattern,
    automation. It carries a reference to an instrument and a mixer channel."""
    id: str
    name: str = ""
    kind: str = "instrument"    # instrument | sample | pattern | automation
    instrument_id: Optional[str] = None
    mixer_channel: int = -1     # -1 = default/master


@dataclass
class MixerSend:
    """A send from one mixer channel to another (routing *is* the graph)."""
    source: int
    destination: int
    amount: float = 0.0


@dataclass
class MixerChannel:
    index: int
    name: str = ""
    volume: float = 1.0
    muted: bool = False
    effects: list[str] = field(default_factory=list)  # plugin names, in order


@dataclass
class DAWProject:
    """The whole parsed source project."""
    format: str                      # "flp" | "lmms"
    name: str = ""
    source_path: str = ""
    ppqn: int = 96                   # source ticks per quarter note
    initial_bpm: float = 120.0
    initial_numerator: int = 4
    initial_denominator: int = 4
    tempo_changes: list[TempoChange] = field(default_factory=list)
    time_signature_changes: list[TimeSignatureChange] = field(default_factory=list)
    patterns: list[Pattern] = field(default_factory=list)
    clips: list[Clip] = field(default_factory=list)
    tracks: list[Track] = field(default_factory=list)
    instruments: list[Instrument] = field(default_factory=list)
    samples: list[SampleRef] = field(default_factory=list)
    mixer_channels: list[MixerChannel] = field(default_factory=list)
    mixer_sends: list[MixerSend] = field(default_factory=list)
    automation: list[AutomationPoint] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)

    # ── helpers used by the analysis layer ────────────────────────────────────────
    def instrument(self, instrument_id: Optional[str]) -> Optional[Instrument]:
        if not instrument_id:
            return None
        for inst in self.instruments:
            if inst.id == instrument_id:
                return inst
        return None

    def track(self, track_id: str) -> Optional[Track]:
        for t in self.tracks:
            if t.id == track_id:
                return t
        return None

    def pattern(self, pattern_id: str) -> Optional[Pattern]:
        for p in self.patterns:
            if p.id == pattern_id:
                return p
        return None

    def arranged_notes(self) -> list[dict]:
        """Flatten clips × patterns into absolute-time notes, each annotated with
        its track, instrument and clip origin. Sorted by (start, pitch)."""
        out: list[dict] = []
        for clip in self.clips:
            pat = self.pattern(clip.pattern_id)
            if pat is None:
                continue
            track = self.track(clip.track_id) if clip.track_id else None
            inst = self.instrument(track.instrument_id) if track else None
            for note in pat.notes:
                out.append({
                    "pitch": note.pitch,
                    "start": clip.start + note.start,
                    "length": note.length,
                    "velocity": note.velocity,
                    "channel": note.channel,
                    "track": track.name if track else "",
                    "track_id": clip.track_id,
                    "instrument": inst.timbre_label if inst else "",
                    "pattern": pat.name or pat.id,
                    "pattern_id": clip.pattern_id,
                })
        return sorted(out, key=lambda n: (n["start"], n["pitch"]))

    def ticks_per_bar(self, *, at_tick: int = 0) -> int:
        """Source ticks per bar at a given position (honours time-signature
        changes; the last change at or before `at_tick` wins)."""
        num, den = self.initial_numerator, self.initial_denominator
        for tsc in self.time_signature_changes:
            if tsc.start <= at_tick:
                num, den = tsc.numerator, tsc.denominator
        return self.ppqn * 4 * num // den

    def bpm_at(self, at_tick: int) -> float:
        """The tempo at a given position (last tempo change at or before it)."""
        bpm = self.initial_bpm
        for tc in self.tempo_changes:
            if tc.start <= at_tick:
                bpm = tc.bpm
        return bpm

    def to_dict(self) -> dict:
        """A JSON-safe snapshot for the LLM tools (dates/objects are plain)."""
        from dataclasses import asdict
        return asdict(self)
