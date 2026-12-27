"""
voidloops/importer/db.py — the searchable leitmotif database.

Two persistence surfaces, one record shape:

- **SQLite** (``LeitmotifDatabase``) is the *searchable* store. It holds every
  piece of import metadata the task asks for — name, key, tempo, time signature,
  instrumentation, source project, timestamps, description, confidence — and is
  queried across projects (``source_project`` is a first-class column).
- **The VLS project state document** is the *native* database
  (``write_motif_to_project``): a motif is written as a declared-``motif``-glyph
  rune with the same fields the native layer (``native/src/motif_db.cpp``) uses,
  so a saved VLS project round-trips the motif through the studio and remains
  Rancho-compatible (okf/concepts/project-database.md). Extended metadata that
  has no native column (instrumentation, source, timestamps, description) rides
  along as tags on the rune and lives fully in SQLite.

Notes are stored in **beats** (the leitmotif engine's unit), matching
``DbMotif`` and the ``leitmotif.*`` verb schema.
"""
from __future__ import annotations

import json
import sqlite3
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Optional

from .analysis import MotifCandidate
from .ir import DAWProject


@dataclass
class LeitmotifEntry:
    name: str
    kind: str = "melodic"               # melodic | rhythmic | harmonic | mixed
    tonic: str = "C"
    mode: str = "major"
    bpm: float = 120.0
    beats_per_bar: int = 4
    numerator: int = 4
    denominator: int = 4
    instrumentation: list[str] = field(default_factory=list)
    source_project: str = ""
    source_format: str = ""
    source_path: str = ""
    section: str = ""
    description: str = ""
    confidence: float = 0.0
    occurrences: int = 1
    notes: list[dict] = field(default_factory=list)     # {pitch,start,length,velocity} beats
    transforms: list[str] = field(default_factory=list)
    start_tick: int = 0
    end_tick: int = 0
    start_seconds: float = 0.0
    end_seconds: float = 0.0
    reviewed: bool = False
    timbre: str = "triangle"

    @property
    def key(self) -> str:
        return f"{self.tonic} {self.mode}"

    def as_dict(self) -> dict:
        return {
            "name": self.name, "kind": self.kind, "key": self.key,
            "tonic": self.tonic, "mode": self.mode, "bpm": self.bpm,
            "beats_per_bar": self.beats_per_bar,
            "time_signature": f"{self.numerator}/{self.denominator}",
            "instrumentation": self.instrumentation,
            "source_project": self.source_project,
            "source_format": self.source_format,
            "source_path": self.source_path,
            "section": self.section, "description": self.description,
            "confidence": self.confidence, "occurrences": self.occurrences,
            "notes": self.notes, "transforms": self.transforms,
            "start_tick": self.start_tick, "end_tick": self.end_tick,
            "start_seconds": self.start_seconds, "end_seconds": self.end_seconds,
            "reviewed": self.reviewed, "timbre": self.timbre,
        }


def entry_from_motif(m: MotifCandidate, project: DAWProject, *,
                     name: str, tonic: str = "C", mode: str = "major") -> LeitmotifEntry:
    """Build a database entry from an analysed motif candidate, computing the
    timestamps from the source project's PPQN and tempo."""
    ppqn = project.ppqn
    bpm = m.bpm or project.bpm_at(m.start_tick)
    return LeitmotifEntry(
        name=name, kind=m.kind, tonic=tonic, mode=mode, bpm=bpm,
        beats_per_bar=m.beats_per_bar, numerator=project.initial_numerator,
        denominator=project.initial_denominator,
        instrumentation=list(m.instrumentation),
        source_project=project.name, source_format=project.format,
        source_path=project.source_path, section=m.section,
        description=m.description, confidence=m.confidence,
        occurrences=m.occurrences, notes=m.notes,
        start_tick=m.start_tick, end_tick=m.end_tick,
        start_seconds=m.start_tick / ppqn * 60.0 / bpm,
        end_seconds=m.end_tick / ppqn * 60.0 / bpm,
    )


class LeitmotifDatabase:
    """A searchable SQLite database of leitmotif entries."""

    def __init__(self, path: str | Path = ":memory:"):
        self.conn = sqlite3.connect(str(path))
        self.conn.row_factory = sqlite3.Row
        self._create_schema()

    def _create_schema(self) -> None:
        self.conn.execute(
            """CREATE TABLE IF NOT EXISTS leitmotifs (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                name TEXT NOT NULL,
                kind TEXT NOT NULL DEFAULT 'melodic',
                tonic TEXT NOT NULL DEFAULT 'C',
                mode TEXT NOT NULL DEFAULT 'major',
                bpm REAL NOT NULL DEFAULT 120,
                beats_per_bar INTEGER NOT NULL DEFAULT 4,
                numerator INTEGER NOT NULL DEFAULT 4,
                denominator INTEGER NOT NULL DEFAULT 4,
                instrumentation TEXT NOT NULL DEFAULT '[]',
                source_project TEXT NOT NULL DEFAULT '',
                source_format TEXT NOT NULL DEFAULT '',
                source_path TEXT NOT NULL DEFAULT '',
                section TEXT NOT NULL DEFAULT '',
                description TEXT NOT NULL DEFAULT '',
                confidence REAL NOT NULL DEFAULT 0,
                occurrences INTEGER NOT NULL DEFAULT 1,
                notes TEXT NOT NULL DEFAULT '[]',
                transforms TEXT NOT NULL DEFAULT '[]',
                timbre TEXT NOT NULL DEFAULT 'triangle',
                start_tick INTEGER NOT NULL DEFAULT 0,
                end_tick INTEGER NOT NULL DEFAULT 0,
                start_seconds REAL NOT NULL DEFAULT 0,
                end_seconds REAL NOT NULL DEFAULT 0,
                reviewed INTEGER NOT NULL DEFAULT 0,
                created_at TEXT NOT NULL DEFAULT (datetime('now'))
            )"""
        )
        self.conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_leitmotifs_name ON leitmotifs(name)")
        self.conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_leitmotifs_source ON leitmotifs(source_project)")
        self.conn.commit()

    # ── writes ────────────────────────────────────────────────────────────────────
    def insert(self, e: LeitmotifEntry) -> int:
        cur = self.conn.execute(
            """INSERT INTO leitmotifs
               (name, kind, tonic, mode, bpm, beats_per_bar, numerator, denominator,
                instrumentation, source_project, source_format, source_path, section,
                description, confidence, occurrences, notes, transforms, timbre,
                start_tick, end_tick, start_seconds, end_seconds, reviewed)
               VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
            (e.name, e.kind, e.tonic, e.mode, e.bpm, e.beats_per_bar,
             e.numerator, e.denominator, json.dumps(e.instrumentation),
             e.source_project, e.source_format, e.source_path, e.section,
             e.description, e.confidence, e.occurrences, json.dumps(e.notes),
             json.dumps(e.transforms), e.timbre, e.start_tick, e.end_tick,
             e.start_seconds, e.end_seconds, int(e.reviewed)))
        self.conn.commit()
        return cur.lastrowid

    # ── reads ─────────────────────────────────────────────────────────────────────
    def get(self, entry_id: int) -> Optional[dict]:
        row = self.conn.execute(
            "SELECT * FROM leitmotifs WHERE id = ?", (entry_id,)).fetchone()
        return _row_to_dict(row) if row else None

    def list_all(self, limit: int = 100) -> list[dict]:
        rows = self.conn.execute(
            "SELECT * FROM leitmotifs ORDER BY id LIMIT ?", (limit,)).fetchall()
        return [_row_to_dict(r) for r in rows]

    def search(self, query: str = "", *, kind: Optional[str] = None,
               key: Optional[str] = None, source_project: Optional[str] = None,
               reviewed: Optional[bool] = None, limit: int = 50) -> list[dict]:
        """Search by free text (name/description/instrumentation) plus filters."""
        sql = "SELECT * FROM leitmotifs WHERE 1=1"
        args: list[Any] = []
        if query:
            sql += " AND (name LIKE ? OR description LIKE ? OR instrumentation LIKE ?)"
            like = f"%{query}%"
            args += [like, like, like]
        if kind:
            sql += " AND kind = ?"
            args.append(kind)
        if key:
            sql += " AND tonic || ' ' || mode = ?"
            args.append(key)
        if source_project:
            sql += " AND source_project = ?"
            args.append(source_project)
        if reviewed is not None:
            sql += " AND reviewed = ?"
            args.append(int(reviewed))
        sql += " ORDER BY confidence DESC LIMIT ?"
        args.append(limit)
        return [_row_to_dict(r) for r in self.conn.execute(sql, args).fetchall()]

    # ── updates ───────────────────────────────────────────────────────────────────
    def mark_reviewed(self, entry_id: int, reviewed: bool = True) -> None:
        self.conn.execute("UPDATE leitmotifs SET reviewed = ? WHERE id = ?",
                          (int(reviewed), entry_id))
        self.conn.commit()

    def delete(self, entry_id: int) -> None:
        self.conn.execute("DELETE FROM leitmotifs WHERE id = ?", (entry_id,))
        self.conn.commit()

    def close(self) -> None:
        self.conn.close()

    def __enter__(self) -> "LeitmotifDatabase":
        return self

    def __exit__(self, *exc) -> None:
        self.close()


def _row_to_dict(row: sqlite3.Row) -> dict:
    d = dict(row)
    d["instrumentation"] = json.loads(d.get("instrumentation") or "[]")
    d["notes"] = json.loads(d.get("notes") or "[]")
    d["transforms"] = json.loads(d.get("transforms") or "[]")
    d["reviewed"] = bool(d.get("reviewed"))
    d["key"] = f"{d.get('tonic', 'C')} {d.get('mode', 'major')}"
    d["time_signature"] = f"{d.get('numerator', 4)}/{d.get('denominator', 4)}"
    return d


# ── VLS project write-back (the native database) ──────────────────────────────────
def _hex_encode(text: str) -> str:
    return text.encode("utf-8").hex()


def _rune_name(name: str) -> str:
    out = "".join(c if (c.isalnum() or c in "-_") else "-" for c in name).strip("-")
    return out or "motif"


def write_motif_to_project(proj, e: LeitmotifEntry) -> str:
    """Write a leitmotif entry as a `motif`-glyph rune into a VLS project state
    document, using the same field layout and hex encoding as
    ``native/src/motif_db.cpp``. Returns the rune name."""
    rn = _rune_name(e.name)
    proj.cmd(f"rm {rn}")
    res = proj.cmd(f"rune new motif {rn}")
    if not res["ok"]:
        raise RuntimeError(f"cannot create motif rune {rn!r}: {res['lines']}")

    def set_field(field: str, value: str) -> None:
        proj.cmd(f"set {rn} {field} {value}")

    set_field("name", e.name if " " not in e.name else _rune_name(e.name))
    set_field("kind", e.kind or "melodic")
    set_field("tonic", e.tonic or "C")
    set_field("mode", e.mode or "major")
    set_field("timbre", e.timbre or "triangle")
    proj.cmd(f"setjson {rn} bpm {json.dumps(e.bpm)}")
    proj.cmd(f"setjson {rn} beats_per_bar {json.dumps(e.beats_per_bar)}")
    set_field("notes", _hex_encode(json.dumps(e.notes, separators=(",", ":"))))
    set_field("transforms", _hex_encode(json.dumps(e.transforms, separators=(",", ":"))))
    tags = [f"+motif", f"+kind:{e.kind or 'melodic'}"]
    if e.section:
        tags.append(f"+section:{_rune_name(e.section)}")
    if e.source_project:
        tags.append(f"+source:{_rune_name(e.source_project)}")
    proj.cmd(f"tag {rn} {' '.join(tags)}")
    return rn
