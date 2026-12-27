"""
tests/test_importer.py — the DAW import & conversion pipeline.

Covers the four layers end to end: parsing (LMMS .mmp/.mmpz and the FLP
structural reader), music-theoretic analysis, the searchable leitmotif
database, and the VLS object-model conversion (which needs the installed
`voidcore`, exactly like the rest of the suite).
"""
from __future__ import annotations

import json
import struct
import zlib
from pathlib import Path

import pytest

from voidloops import VoidLoopsProject
from voidloops.importer import import_project, parse_project
from voidloops.importer.analysis import analyze, estimate_key
from voidloops.importer.db import (LeitmotifDatabase, LeitmotifEntry,
                                   write_motif_to_project)
from voidloops.importer.flp import (EVT_INT, EVT_WORD, EVT_BYTE, EVT_TEXT,
                                    parse_flp)
from voidloops.importer.ir import (Clip, DAWProject, Instrument, MixerSend,
                                   Note, Pattern, Track)

# ── fixtures ─────────────────────────────────────────────────────────────────────
def _mmp_xml() -> str:
    return """<?xml version="1.0"?>
<lmms-project version="1.2.0">
  <head>
    <bpm value="128"/>
    <timesig numerator="4" denominator="4"/>
    <mastervol value="1"/>
  </head>
  <song type="song">
    <track type="0" name="Lead" muted="0" solo="0">
      <instrumenttrack>
        <instrument name="tripleoscillator"><tripleoscillator/></instrument>
      </instrumenttrack>
      <midiclip pos="0" len="384" name="verse" muted="0">
        <note key="60" vol="100" pan="0" len="48" pos="0"/>
        <note key="64" vol="100" pan="0" len="48" pos="48"/>
        <note key="67" vol="100" pan="0" len="48" pos="96"/>
      </midiclip>
      <midiclip pos="384" len="384" name="verse" muted="0">
        <note key="60" vol="100" pan="0" len="48" pos="0"/>
        <note key="64" vol="100" pan="0" len="48" pos="48"/>
        <note key="67" vol="100" pan="0" len="48" pos="96"/>
      </midiclip>
    </track>
    <mixerchannel num="0" name="Master"/>
    <mixerchannel num="1" name="FX"><send channel="0"><amount value="0.5"/></send></mixerchannel>
  </song>
</lmms-project>
"""


def _write(path: Path, text: str) -> Path:
    path.write_text(text, encoding="utf-8")
    return path


def _qcompress(data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + zlib.compress(data)


# ── LMMS parsing ─────────────────────────────────────────────────────────────────
def test_lmms_parse_mmp(tmp_path: Path):
    proj = parse_project(_write(tmp_path / "song.mmp", _mmp_xml()))
    assert proj.format == "lmms"
    assert proj.initial_bpm == 128.0
    assert proj.initial_numerator == 4
    assert proj.initial_denominator == 4
    assert len(proj.tracks) == 1
    assert proj.tracks[0].kind == "instrument"
    assert proj.tracks[0].instrument_id is not None
    assert len(proj.patterns) == 2
    assert all(len(p.notes) == 3 for p in proj.patterns)
    assert len(proj.clips) == 2
    # notes are in source ticks (LMMS: 192/bar); velocities scale vol 100 → 127
    assert proj.patterns[0].notes[0].pitch == 60
    assert proj.patterns[0].notes[0].velocity == 127
    # mixer routing
    assert len(proj.mixer_channels) == 2
    assert proj.mixer_sends == [MixerSend(source=1, destination=0, amount=0.5)]


def test_lmms_parse_mmpz(tmp_path: Path):
    raw = _mmpz_bytes()
    p = tmp_path / "song.mmpz"
    p.write_bytes(raw)
    proj = parse_project(p)
    assert proj.format == "lmms"
    assert proj.initial_bpm == 128.0
    assert len(proj.patterns) == 2


def _mmpz_bytes() -> bytes:
    return _qcompress(_mmp_xml().encode("utf-8"))


def test_lmms_sample_track_and_automation(tmp_path: Path):
    xml = """<?xml version="1.0"?>
<lmms-project version="1.2.0">
  <head><bpm value="100"/><timesig numerator="3" denominator="4"/></head>
  <song type="song">
    <track type="3" name="Loop">
      <sampletrack/>
      <sampleclip src="drums/loop01.ogg" pos="0" len="384" name="loop"/>
    </track>
    <track type="5" name="Fade">
      <automationtrack/>
      <automationclip pos="0" len="384" name="Fade">
        <time pos="0" value="0.0" outValue="0.0"/>
        <time pos="192" value="1.0" outValue="1.0"/>
      </automationclip>
    </track>
  </song>
</lmms-project>
"""
    proj = parse_project(_write(tmp_path / "samples.mmp", xml))
    assert proj.initial_numerator == 3
    assert any(t.kind == "sample" for t in proj.tracks)
    assert any(s.path == "drums/loop01.ogg" for s in proj.samples)
    assert len(proj.automation) == 2
    assert proj.automation[0].target


# ── FLP structural reader (best-effort, tolerant) ────────────────────────────────
def _flp_bytes() -> bytes:
    out = bytearray()
    out += bytes([0x03]) + struct.pack("<H", 0x0C00)     # version (word)
    out += bytes([0x81]) + struct.pack("<I", 128000)     # tempo 128 bpm (int)
    out += bytes([0x40]) + struct.pack("<H", 0)          # new channel (word)
    out += bytes([0x30, 0x01])                           # unknown byte event
    out += bytes([0x50]) + struct.pack("<H", 7)          # unknown word event
    out += bytes([0x90]) + struct.pack("<I", 9)          # unknown int event
    out += bytes([0xC0]) + struct.pack("<I", 3) + b"abc"  # unknown text event
    return bytes(out)


def test_flp_reader_classes():
    from voidloops.importer.flp import _Reader
    r = _Reader(b"", "")
    assert r.event_class(0x03) == EVT_BYTE
    assert r.event_class(0x40) == EVT_WORD
    assert r.event_class(0x81) == EVT_INT
    assert r.event_class(0xC0) == EVT_TEXT


def test_flp_parse_is_tolerant(tmp_path: Path):
    p = tmp_path / "song.flp"
    p.write_bytes(_flp_bytes())
    proj = parse_project(p)
    assert proj.format == "flp"
    assert proj.initial_bpm == 128.0
    assert len(proj.mixer_channels) == 1
    assert proj.warnings, "unknown events must be surfaced for review"


# ── analysis ─────────────────────────────────────────────────────────────────────
def _analysis_project() -> DAWProject:
    proj = DAWProject(format="lmms", name="demo", ppqn=96, initial_bpm=120)
    proj.instruments.append(Instrument(id="t0:inst", name="lead", kind="synth",
                                       plugin="tripleoscillator"))
    proj.tracks.append(Track(id="track:0", name="Lead", kind="instrument",
                             instrument_id="t0:inst"))
    notes = [Note(60, 0, 48, 100), Note(64, 48, 48, 100), Note(67, 96, 48, 100)]
    proj.patterns.append(Pattern(id="pattern:0", name="verse", notes=notes))
    proj.clips.append(Clip(pattern_id="pattern:0", start=0, track_id="track:0"))
    proj.clips.append(Clip(pattern_id="pattern:0", start=384, track_id="track:0"))
    return proj


def test_estimate_key_c_major():
    k = estimate_key([60, 64, 67, 72, 76, 79])
    assert k.label == "C major"
    assert k.confidence > 0.5


def test_analysis_finds_structure_and_motifs():
    result = analyze(_analysis_project())
    assert result.key.label == "C major"
    assert len(result.sections) >= 1
    melodic = [m for m in result.motifs if m.kind == "melodic" and m.occurrences >= 2]
    assert melodic, "the repeated C-E-G motif must be detected"
    assert melodic[0].notes[0]["pitch"] == 60
    # notes are in beats (ppqn 96 → 48 ticks = 0.5 beats)
    assert melodic[0].notes[1]["start"] == 0.5


# ── leitmotif database ───────────────────────────────────────────────────────────
def test_database_insert_search_review(tmp_path: Path):
    db = LeitmotifDatabase(tmp_path / "leitmotifs.sqlite3")
    e = LeitmotifEntry(name="hero", kind="melodic", tonic="G", mode="major",
                       bpm=120, instrumentation=["lead"], source_project="demo",
                       section="chorus", description="rising arpeggio",
                       confidence=0.8, notes=[{"pitch": 67, "start": 0.0,
                                               "length": 1.0, "velocity": 100}])
    eid = db.insert(e)
    assert db.get(eid)["key"] == "G major"
    assert db.search("rising")[0]["name"] == "hero"
    assert db.search("", key="G major", source_project="demo")
    assert not db.search("", kind="rhythmic")
    db.mark_reviewed(eid)
    assert db.get(eid)["reviewed"] is True
    assert db.search("", reviewed=True)[0]["name"] == "hero"


def test_write_motif_to_project(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        entry = LeitmotifEntry(name="hero", kind="melodic", tonic="G",
                               mode="major", bpm=120, beats_per_bar=4,
                               notes=[{"pitch": 67, "start": 0.0, "length": 1.0,
                                       "velocity": 100}],
                               section="chorus", source_project="demo")
        rune = write_motif_to_project(proj, entry)
        assert rune == "hero"
        motifs = proj.cmd("ls --tag motif")["data"] or []
        assert "hero" in motifs


# ── end-to-end ───────────────────────────────────────────────────────────────────
def test_import_project_end_to_end(tmp_path: Path):
    src = _write(tmp_path / "song.mmp", _mmp_xml())
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        result = import_project(src, proj=proj,
                                db_path=tmp_path / "leitmotifs.sqlite3")
        # the source timeline data is preserved for later manual wiring
        cfg = proj.export()["config"]
        assert "import" in cfg
        assert json.loads(cfg["import"])["initial_bpm"] == 128.0
        # motif runes land in the project state document (the native database)
        assert (proj.cmd("ls --tag motif")["data"] or [])
    assert result.project.format == "lmms"
    assert result.key is not None
    assert result.key.label == "C major"
    assert result.conversion is not None
    assert len(result.motifs) >= 1
