"""
tests/test_flp_to_midi.py — the FL Studio → Standard MIDI converter.

Builds a small but *real* .flp binary (FLhd + FLdt event stream) so all three
parser backends — flpkit, PyFLP and the built-in raw parser — are exercised
against the same bytes, and verifies the CLI writes a playable SMF.
"""

from __future__ import annotations

import struct
from pathlib import Path

import pytest

import flp_to_midi
from flp_to_midi import (EVT_ARRANGEMENT_NEW, EVT_CHANNEL_NEW, EVT_CHANNEL_TYPE,
                         EVT_NAME_USER, EVT_PATTERN_NAME, EVT_PATTERN_NEW,
                         EVT_PATTERN_NOTES, EVT_PLAYLIST, EVT_TEMPO,
                         EVT_VERSION, NOTE_STRUCT, PLAYLIST_BASE,
                         PLAYLIST_TRACK_SPACE, ConversionResult, FlpData,
                         FlpParseError, FlpUnsupportedBackendError,
                         _arranged_notes, backend_status, convert_flp_to_midi,
                         parse_flp)
from voidloops.midi import read_midi_notes


# ── .flp synthesis (authoritative framing, per the FLhd/FLdt layout) ─────────
def _vlq(value: int) -> bytes:
    out = [value & 0x7F]
    value >>= 7
    while value:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    return bytes(reversed(out))


def _frame(event_id: int, payload: bytes) -> bytes:
    if event_id < 192:
        return bytes([event_id]) + payload
    return bytes([event_id]) + _vlq(len(payload)) + payload


def _text_frame(event_id: int, text: str, *, unicode_text: bool) -> bytes:
    if unicode_text:
        payload = text.encode("utf-16-le") + b"\x00\x00"
    else:
        payload = text.encode("latin-1") + b"\x00"
    return _frame(event_id, payload)


def _notes_blob(notes: list[tuple[int, int, int, int, int]]) -> bytes:
    """notes: (pattern, channel, pitch, start, length); velocity fixed 100."""
    out = bytearray()
    for _pattern, channel, pitch, start, length in notes:
        out += NOTE_STRUCT.pack(start, 0, channel, length, pitch, 0,
                                0, 0, 0, 0, 64, 100, 0, 0)
    return bytes(out)


def _playlist_blob(items: list[tuple[int, int, int]]) -> bytes:
    """items: (pattern, position, track); one 32-byte classic record each."""
    out = bytearray()
    for pattern, position, track in items:
        record = struct.pack(
            "<IHHIHH",
            position,             # position (ticks)
            PLAYLIST_BASE,        # discriminator
            PLAYLIST_BASE + pattern,
            96,                   # length = one bar of 4/4 at PPQ 96
            PLAYLIST_TRACK_SPACE - track,
            0,                    # group
        )
        record += b"\x00" * (32 - len(record))
        out += record
    return bytes(out)


def _make_flp(tmp_path: Path) -> Path:
    version = "12.5.1"
    ppq = 96
    channels = [(0, "Kick"), (1, "Lead")]
    patterns = {
        0: ("Drums", [(0, 0, 60, 0, 24), (0, 0, 60, 96, 24)]),
        1: ("Melody", [(1, 1, 67, 0, 48), (1, 1, 72, 48, 48)]),
    }
    playlist = [(0, 0, 0), (1, 0, 1), (0, 384, 0)]  # pattern, pos, track

    events = bytearray()
    events += _frame(EVT_VERSION, version.encode("ascii") + b"\x00")
    events += _frame(EVT_TEMPO, struct.pack("<I", int(128 * 1000)))

    n_channels = len(channels)
    for iid, name in channels:
        events += _frame(EVT_CHANNEL_NEW, struct.pack("<H", iid))
        events += _frame(EVT_CHANNEL_TYPE, bytes([2]))      # native channel
        events += _frame(145, struct.pack("<I", 0))         # display group
        events += _text_frame(EVT_NAME_USER, name, unicode_text=True)

    for pidx, (name, notes) in patterns.items():
        events += _frame(EVT_PATTERN_NEW, struct.pack("<H", pidx))
        events += _text_frame(EVT_PATTERN_NAME, name, unicode_text=True)
        events += _frame(EVT_PATTERN_NOTES, _notes_blob(notes))

    events += _frame(EVT_ARRANGEMENT_NEW, struct.pack("<H", 0))
    for track in (0, 1):                       # PyFLP needs one TrackData event
        events += _frame(238, struct.pack("<i", track))
    events += _frame(EVT_PLAYLIST, _playlist_blob(playlist))

    header = (b"FLhd" + struct.pack("<I", 6)
              + struct.pack("<hHH", 0, n_channels, ppq))
    data = header + b"FLdt" + struct.pack("<I", len(events)) + bytes(events)
    path = tmp_path / "song.flp"
    path.write_bytes(data)
    return path


# ── backends ──────────────────────────────────────────────────────────────────
def test_internal_backend_extracts_everything(tmp_path: Path):
    path = _make_flp(tmp_path)
    data = parse_flp(path, backend="internal")
    assert data.backend == "internal"
    assert data.version == "12.5.1"
    assert data.tempo == pytest.approx(128.0)
    assert data.ppq == 96
    assert data.channels == [(0, "Kick"), (1, "Lead")]
    assert data.patterns[0] == "Drums"
    assert data.patterns[1] == "Melody"
    assert len(data.notes) == 4
    assert len(data.playlist) == 3
    arranged = _arranged_notes(data)
    # pattern 0 (2 drums) appears twice, pattern 1 (2 notes) appears once
    assert len(arranged) == 6


def test_flpkit_backend_matches_internal(tmp_path: Path):
    flpkit = pytest.importorskip("flpkit")
    path = _make_flp(tmp_path)
    data = parse_flp(path, backend="flpkit")
    assert data.backend == "flpkit"
    assert data.version == "12.5.1"
    assert data.tempo == pytest.approx(128.0)
    assert data.ppq == 96
    assert len(data.notes) == 4
    # flpkit does not surface pattern names; the augmentation scan recovers them.
    assert data.patterns[0] == "Drums"
    assert data.patterns[1] == "Melody"
    assert len(data.playlist) == 3


def test_auto_prefers_flpkit(tmp_path: Path):
    pytest.importorskip("flpkit")
    path = _make_flp(tmp_path)
    data = parse_flp(path)
    assert data.backend == "flpkit"


def test_pyflp_backend_reads_notes(tmp_path: Path):
    pyflp = pytest.importorskip("pyflp")
    path = _make_flp(tmp_path)
    # PyFLP 2.2.1 is known-broken on Python 3.14 (its empty base EventEnum
    # cannot construct unknown members).  On those interpreters the backend is
    # skipped here; the converter itself degrades to the next backend instead.
    try:
        pyflp.parse(path)
    except Exception as exc:  # noqa: BLE001 — environment capability probe
        pytest.skip(f"PyFLP cannot parse on this interpreter: {exc}")
    data = parse_flp(path, backend="pyflp")
    assert data.backend == "pyflp"
    assert data.version == "12.5.1"
    assert data.tempo == pytest.approx(128.0)
    assert data.ppq == 96
    # Pattern and note extraction is the read-only strength of PyFLP.
    assert data.patterns[0] == "Drums"
    assert data.patterns[1] == "Melody"
    assert len(data.notes) == 4


# ── library API: in-memory conversion, capabilities, structured errors ────────
def test_convert_flp_to_midi_in_memory(tmp_path: Path):
    path = _make_flp(tmp_path)
    result = convert_flp_to_midi(path, backend="internal")
    assert isinstance(result, ConversionResult)
    assert result.output_path is None
    assert result.midi_bytes[:4] == b"MThd"
    assert result.backend == "internal"
    assert len(result.notes) == 6
    # No file was written: the library function is side-effect-free when
    # output_path is omitted.
    assert not (tmp_path / "song.mid").exists()


def test_convert_flp_to_midi_writes_file(tmp_path: Path):
    path = _make_flp(tmp_path)
    out = tmp_path / "out.mid"
    result = convert_flp_to_midi(path, out, backend="internal")
    assert result.output_path == out
    assert out.read_bytes() == result.midi_bytes


def test_backend_status_reports_capabilities():
    statuses = {s.name: s for s in backend_status()}
    assert statuses["internal"].available is True
    assert statuses["flpkit"].name == "flpkit"
    assert statuses["pyflp"].name == "pyflp"


def test_unknown_backend_raises_structured_error(tmp_path: Path):
    path = _make_flp(tmp_path)
    with pytest.raises(FlpUnsupportedBackendError):
        parse_flp(path, backend="not-a-backend")


def test_parse_error_carries_backend_errors(tmp_path: Path):
    bad = tmp_path / "bad.flp"
    bad.write_bytes(b"not really an flp")
    with pytest.raises(FlpParseError) as exc_info:
        parse_flp(bad, backend="internal")
    assert exc_info.value.backend_errors
    assert exc_info.value.backend_errors[0][0] == "internal"


# ── CLI + MIDI output ─────────────────────────────────────────────────────────
def test_cli_writes_midi(tmp_path: Path, capsys):
    path = _make_flp(tmp_path)
    out = tmp_path / "song.mid"
    rc = flp_to_midi.main([str(path), str(out), "--backend", "internal"])
    assert rc == 0
    assert out.read_bytes()[:4] == b"MThd"
    notes = read_midi_notes(out)          # PPQ 96 in, PPQ 96 out → no rescale
    assert len(notes) == 6
    pitches = sorted(n["pitch"] for n in notes)
    assert pitches.count(60) == 4
    assert pitches.count(67) == 1
    assert pitches.count(72) == 1
    captured = capsys.readouterr().out
    assert "backend:        internal" in captured
    assert "tempo:          128 BPM" in captured


def test_cli_rejects_non_flp(tmp_path: Path):
    txt = tmp_path / "song.txt"
    txt.write_text("not a project")
    out = tmp_path / "song.mid"
    rc = flp_to_midi.main([str(txt), str(out)])
    assert rc == 2
    assert not out.exists()
