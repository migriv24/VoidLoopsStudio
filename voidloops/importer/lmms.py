"""
voidloops/importer/lmms.py — the LMMS project (.mmp / .mmpz) parser.

Reads LMMS's XML project format into the import IR. The format is understood
from LMMS's own serializer (``src/core/DataFile.cpp``, ``Song::saveProjectFile``,
``Track::saveTrack`` and the per-track ``saveState`` methods), so the mapping is
authoritative rather than reverse-engineered:

- ``<lmms-project version=…>`` wraps ``<head>`` (tempo, time signature, master
  volume/pitch) and ``<song>`` (the track list).
- Each ``<track type name muted solo>`` holds one track-specific child —
  ``<instrumenttrack>``, ``<patterntrack>``, ``<sampletrack>`` or
  ``<automationtrack>`` — followed by its clips (``<midiclip>``,
  ``<patternclip>``, ``<sampleclip>``, ``<automationclip>``).
- ``.mmp`` is plain XML; ``.mmpz`` is the same XML through Qt's ``qCompress``
  (a 4-byte big-endian length followed by a zlib deflate stream).

Time: LMMS stores positions and lengths in ticks with **192 ticks per 4/4 bar**
(48 ticks per quarter note). The IR keeps those source ticks and the caller
rescales to the VLS project PPQN at the conversion boundary.
"""
from __future__ import annotations

import zlib
from pathlib import Path
from typing import Optional
from xml.etree import ElementTree as ET

from .ir import (LMMS_PPQN, AutomationPoint, Clip, DAWProject, Instrument,
                 MixerChannel, MixerSend, Note, Pattern, SampleRef, TempoChange,
                 TimeSignatureChange, Track)

# LMMS note volume is 0..100 (DefaultVolume); its MIDI output scales to 0..127.
_LMMS_DEFAULT_VOLUME = 100


def parse_lmms(path: str | Path) -> DAWProject:
    """Parse an LMMS ``.mmp`` or ``.mmpz`` project into a :class:`DAWProject`."""
    p = Path(path)
    data = p.read_bytes()
    xml = _decode(data, p)
    root = ET.fromstring(xml)
    return _Parser(root, str(p)).parse()


def _decode(data: bytes, path: Path) -> bytes:
    stripped = data.lstrip()
    if stripped.startswith(b"<"):
        return data
    # .mmpz: qCompress = 4-byte big-endian length + zlib stream.
    for attempt in (lambda: zlib.decompress(data),
                    lambda: zlib.decompress(data[4:])):
        try:
            return attempt()
        except zlib.error:
            continue
    raise ValueError(f"{path.name}: not valid LMMS XML (bad .mmpz stream)")


class _Parser:
    def __init__(self, root: ET.Element, source_path: str):
        self.root = root
        self.source_path = source_path
        self.project = DAWProject(format="lmms", source_path=source_path,
                                  ppqn=LMMS_PPQN)
        self._warn = self.project.warnings

    def parse(self) -> DAWProject:
        self.project.name = Path(self.source_path).stem
        self._parse_head()
        song = self.root.find("song")
        if song is None:
            song = self.root.find("songtemplate")
        if song is None:
            # find the content element by its `type` attribute
            for child in self.root:
                if child.get("type") == "song":
                    song = child
                    break
        if song is not None:
            self._parse_song(song)
        return self.project

    # ── head: tempo / meter / master ─────────────────────────────────────────────
    def _parse_head(self) -> None:
        head = self.root.find("head")
        if head is None:
            return
        bpm = head.find("bpm")
        if bpm is not None and bpm.get("value"):
            self.project.initial_bpm = _float(bpm.get("value"), self.project.initial_bpm)
        ts = head.find("timesig")
        if ts is not None:
            self.project.initial_numerator = _int(ts.get("numerator"), 4)
            self.project.initial_denominator = _int(ts.get("denominator"), 4)

    # ── song: tracks + mixer ─────────────────────────────────────────────────────
    def _parse_song(self, song: ET.Element) -> None:
        # The first patterntrack owns the shared <patterncontainer>; collect all
        # patterns once, in document order, then hand pattern indices to the
        # patterntracks in their own document order.
        pattern_store = self._collect_patterns(song)
        pattern_track_index = 0

        for i, track_el in enumerate(_children(song, "track")):
            track = self._parse_track(track_el, pattern_store, pattern_track_index, i)
            if track is not None and track.kind == "pattern":
                pattern_track_index += 1

        # Mixer channels are direct children of <song> too.
        for mix_el in _children(song, "mixerchannel"):
            self._parse_mixer_channel(mix_el)

    def _collect_patterns(self, song: ET.Element) -> list[Pattern]:
        patterns: list[Pattern] = []
        for container in song.iter("patterncontainer"):
            for i, pel in enumerate(_children(container, "pattern")):
                patterns.append(self._parse_pattern(pel, i))
        # Some files nest <pattern> directly under the first <patterntrack>
        # without a <patterncontainer> (pre-rename files).
        if not patterns:
            for pel in song.iter("pattern"):
                patterns.append(self._parse_pattern(pel, len(patterns)))
        return patterns

    def _parse_pattern(self, pel: ET.Element, index: int) -> Pattern:
        notes = [self._parse_note(nel) for nel in _children(pel, "note")]
        name = pel.get("name") or f"pattern{index + 1}"
        return Pattern(id=f"pattern:{index}", name=name, notes=notes)

    def _parse_track(self, el: ET.Element, pattern_store: list[Pattern],
                     pattern_track_index: int, index: int) -> Optional[Track]:
        name = el.get("name") or ""
        track_id = f"track:{index}"
        kind = _track_kind(el)
        if kind is None:
            self._warn.append(f"unknown track type in {name or 'track'}")
            return None
        track = Track(id=track_id, name=name, kind=kind)
        self.project.tracks.append(track)

        specific = el.find(kind + "track")
        if kind == "instrument" and specific is not None:
            inst = self._parse_instrument(specific, track_id, name)
            if inst is not None:
                self.project.instruments.append(inst)
                track.instrument_id = inst.id

        # clips
        for clip_el in list(el):
            tag = clip_el.tag
            if tag == "midiclip":
                self._parse_midi_clip(clip_el, track)
            elif tag == "sampleclip":
                self._parse_sample_clip(clip_el, track)
            elif tag == "patternclip":
                self._parse_pattern_clip(clip_el, track, pattern_store,
                                         pattern_track_index)
            elif tag == "automationclip":
                self._parse_automation_clip(clip_el, track)
        return track

    # ── instruments ──────────────────────────────────────────────────────────────
    def _parse_instrument(self, specific: ET.Element, track_id: str,
                          track_name: str) -> Optional[Instrument]:
        inst_el = specific.find("instrument")
        if inst_el is None:
            return None
        inst_name = inst_el.get("name") or track_name or track_id
        plugin_el = _first_element_child(inst_el)
        plugin = plugin_el.tag if plugin_el is not None else ""
        sample = None
        if plugin_el is not None:
            sample = plugin_el.get("src") or plugin_el.get("file") or None
        kind = _instrument_kind(plugin, sample)
        inst = Instrument(id=f"{track_id}:inst", name=inst_name, kind=kind,
                          plugin=plugin, sample=sample)
        if plugin_el is not None:
            inst.params = {k: v for k, v in plugin_el.attrib.items()
                           if k not in ("src", "file", "name")}
        return inst

    # ── clips ────────────────────────────────────────────────────────────────────
    def _parse_midi_clip(self, el: ET.Element, track: Track) -> None:
        pos = _int(el.get("pos"), 0)
        notes = [self._parse_note(nel) for nel in _children(el, "note")]
        pid = f"{track.id}:midi:{len(self.project.patterns)}"
        self.project.patterns.append(Pattern(id=pid, name=el.get("name") or track.name,
                                             notes=notes))
        self.project.clips.append(Clip(pattern_id=pid, start=pos,
                                       length=_int(el.get("len"), 0),
                                       track_id=track.id, name=el.get("name") or ""))

    def _parse_sample_clip(self, el: ET.Element, track: Track) -> None:
        src = el.get("src") or ""
        pos = _int(el.get("pos"), 0)
        inst_id = f"{track.id}:inst"
        inst = Instrument(id=inst_id, name=el.get("name") or track.name,
                          kind="sample", plugin="sampleclip", sample=src)
        self.project.instruments.append(inst)
        track.instrument_id = inst_id
        self.project.samples.append(SampleRef(path=src, name=el.get("name") or ""))
        pid = f"{track.id}:sample:{len(self.project.patterns)}"
        # A sample clip is audio, not notes; it still becomes a Loop carrying the
        # sample-in node. The empty pattern marks its timeline placement.
        self.project.patterns.append(Pattern(id=pid, name=el.get("name") or track.name,
                                             notes=[]))
        self.project.clips.append(Clip(pattern_id=pid, start=pos,
                                       length=_int(el.get("len"), 0),
                                       track_id=track.id, name=el.get("name") or ""))

    def _parse_pattern_clip(self, el: ET.Element, track: Track,
                            pattern_store: list[Pattern],
                            pattern_track_index: int) -> None:
        if pattern_track_index >= len(pattern_store):
            self._warn.append(f"patternclip on {track.name or track.id} references "
                              f"a missing pattern")
            return
        pid = pattern_store[pattern_track_index].id
        pos = _int(el.get("pos"), 0)
        off = _int(el.get("off"), 0)
        self.project.clips.append(Clip(pattern_id=pid, start=pos - off,
                                       length=_int(el.get("len"), 0),
                                       track_id=track.id, name=el.get("name") or ""))

    def _parse_automation_clip(self, el: ET.Element, track: Track) -> None:
        pos = _int(el.get("pos"), 0)
        name = el.get("name") or ""
        target = f"{track.name or track.id}:{name or 'value'}"
        for tel in _children(el, "time"):
            value = _float(tel.get("value"), 0.0)
            if tel.get("outValue") is not None:
                value = _float(tel.get("outValue"), value)
            self.project.automation.append(
                AutomationPoint(target=target,
                                start=pos + _int(tel.get("pos"), 0),
                                value=value))

    # ── mixer ────────────────────────────────────────────────────────────────────
    def _parse_mixer_channel(self, el: ET.Element) -> None:
        idx = _int(el.get("num"), len(self.project.mixer_channels))
        ch = MixerChannel(index=idx, name=el.get("name") or "",
                          muted=_bool(el.get("muted")))
        for model in el:
            if model.tag == "volume":
                ch.volume = _float(model.get("value"), 1.0)
        # sends: <send channel="N"><amount value="…"/></send>
        for send in _children(el, "send"):
            dst = _int(send.get("channel"), 0)
            amount = 0.0
            amount_el = send.find("amount")
            if amount_el is not None:
                amount = _float(amount_el.get("value"), 0.0)
            self.project.mixer_sends.append(MixerSend(source=idx, destination=dst,
                                                      amount=amount))
        self.project.mixer_channels.append(ch)

    # ── notes ────────────────────────────────────────────────────────────────────
    @staticmethod
    def _parse_note(el: ET.Element) -> Note:
        vol = _int(el.get("vol"), _LMMS_DEFAULT_VOLUME)
        velocity = max(1, min(127, round(vol * 127 / _LMMS_DEFAULT_VOLUME)))
        return Note(pitch=_int(el.get("key"), 60),
                    start=_int(el.get("pos"), 0),
                    length=max(1, _int(el.get("len"), 1)),
                    velocity=velocity,
                    pan=_int(el.get("pan"), 0))


# ── small helpers ────────────────────────────────────────────────────────────────
def _track_kind(el: ET.Element) -> Optional[str]:
    for kind in ("instrument", "sample", "pattern", "automation"):
        if el.find(kind + "track") is not None:
            return kind
    return None


def _children(el: ET.Element, tag: str) -> list[ET.Element]:
    return [c for c in el if c.tag == tag]


def _first_element_child(el: ET.Element) -> Optional[ET.Element]:
    for c in el:
        if isinstance(c.tag, str):
            return c
    return None


def _instrument_kind(plugin: str, sample: Optional[str]) -> str:
    if plugin == "audiofileprocessor":
        return "sampler"
    if plugin in ("sf2player", "gigplayer", "patman"):
        return "sampler"
    if plugin in ("vestige", "carla", "lv2instrument", "ladspa", "vst"):
        return "vst"
    if plugin == "sampleclip":
        return "sample"
    if plugin:
        return "synth"
    return "unknown"


def _int(value: Optional[str], default: int) -> int:
    try:
        return int(value) if value is not None else default
    except ValueError:
        return default


def _float(value: Optional[str], default: float) -> float:
    try:
        return float(value) if value is not None else default
    except ValueError:
        return default


def _bool(value: Optional[str]) -> bool:
    if value is None:
        return False
    return value.strip().lower() in ("1", "true", "yes", "on")
