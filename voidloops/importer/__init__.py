"""
voidloops.importer — import & conversion pipeline for Void Loops Studio.

Accepts FL Studio (``.flp``) and LMMS (``.mmp``/``.mmpz``) projects, parses their
native structures (patterns, playlist arrangement, mixer routing, automation,
tempo and time-signature changes, instrument and sample references), and
translates them into the VLS object model while preserving musical intent.

The pipeline is layered, and no layer is a black box:

    parse ──► IR ──► convert ──► VLS object model (VoidLoopsProject)
                   │
                   └──► analyze ──► key / structure / leitmotifs
                          │
                          └──► reason (offline or LLM) ──► LeitmotifDatabase
                                                          └──► project motif runes

Because VLS is a node graph, not a timeline, conversion is NOT a drag-and-drop:
it maps DAW material into VLS loops and preserves timeline data (arrangement,
automation, routing, tempo/meter changes) as structured data for the semantic
layer and later manual wiring. Conversion is a *proposal for review* — every
uncertainty is surfaced in ``ImportResult.warnings`` and written entries are
marked ``reviewed=False`` until confirmed.

Typical use:

    from voidloops.importer import import_project
    result = import_project("song.mmpz", db_path="leitmotifs.sqlite3")
    for m in result.motifs:
        print(m["name"], m["key"], m["kind"])

Or with an LLM backend (any callable ``model(messages, tools) -> dict`` returning
OpenAI-style tool calls):

    result = import_project("song.flp", db_path="leitmotifs.sqlite3", model=model)
"""
from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional

from ..project import VoidLoopsProject
from . import analysis, db, ir, llm, lmms, flp, convert
from .analysis import (AnalysisResult, Chord, KeyEstimate, MotifCandidate,
                       Section, analyze, describe)
from .db import (LeitmotifDatabase, LeitmotifEntry, entry_from_motif,
                 write_motif_to_project)
from .ir import DAWProject
from .llm import ImportReasoner

__all__ = [
    "import_project", "parse_project", "ImportResult",
    "DAWProject", "LeitmotifDatabase", "LeitmotifEntry", "ImportReasoner",
    "analysis", "analyze", "describe",
    "convert", "db", "ir", "llm", "lmms", "flp",
]


def parse_project(path: str | Path) -> DAWProject:
    """Parse a ``.flp`` / ``.mmp`` / ``.mmpz`` file into the import IR."""
    p = Path(path)
    suffix = p.suffix.lower()
    if suffix == ".flp":
        return flp.parse_flp(p)
    if suffix in (".mmp", ".mmpz"):
        return lmms.parse_lmms(p)
    raise ValueError(f"unsupported project format {p.suffix!r} "
                     f"(expected .flp, .mmp or .mmpz)")


@dataclass
class ImportResult:
    """Everything the pipeline produced, in one place."""
    project: DAWProject
    analysis: Optional[AnalysisResult] = None
    conversion: Optional[dict] = None
    db: Optional[LeitmotifDatabase] = None
    reason: Optional[dict] = None
    warnings: list[str] = field(default_factory=list)

    @property
    def motifs(self) -> list[dict]:
        return self.db.list_all(500) if self.db is not None else []

    @property
    def sections(self) -> list[Section]:
        return self.analysis.sections if self.analysis else []

    @property
    def key(self) -> Optional[KeyEstimate]:
        return self.analysis.key if self.analysis else None

    def summary(self) -> str:
        parts = [f"imported {self.project.format.upper()} '{self.project.name}'"]
        if self.key:
            parts.append(f"key {self.key.label}")
        if self.analysis:
            parts.append(f"{len(self.analysis.sections)} section(s)")
            parts.append(f"{len(self.analysis.motifs)} leitmotif candidate(s)")
        if self.db:
            parts.append(f"{len(self.db.list_all(500))} written to database")
        if self.warnings:
            parts.append(f"{len(self.warnings)} warning(s)")
        return "; ".join(parts) + "."


def import_project(path: str | Path, *, proj: Optional[VoidLoopsProject] = None,
                   db: Optional[LeitmotifDatabase] = None,
                   db_path: Optional[str | Path] = None,
                   model=None, convert_project: bool = True,
                   write: bool = True) -> ImportResult:
    """The full import pipeline.

    :param path: source ``.flp`` / ``.mmp`` / ``.mmpz`` file.
    :param proj: an existing :class:`~voidloops.project.VoidLoopsProject` to
        convert into (created fresh when omitted and ``convert_project``).
    :param db: an existing :class:`LeitmotifDatabase` (created when omitted;
        ``db_path`` gives it a file, otherwise in-memory).
    :param model: an optional LLM backend (``model(messages, tools) -> dict``).
    :param convert_project: build the VLS object model (True) or only analyse
        and mine leitmotifs (False).
    :param write: persist leitmotif entries into the database (True) or only
        analyse and report (False).
    """
    project = parse_project(path)
    if db is None:
        db = LeitmotifDatabase(db_path or ":memory:")

    conversion = None
    vls_proj = proj
    if convert_project:
        if vls_proj is None:
            vls_proj = VoidLoopsProject()
        conversion = convert.convert(project, vls_proj)

    reasoner = ImportReasoner(project, db, proj=vls_proj, model=model)
    reason = reasoner.run(write=write)

    result = ImportResult(project=project, analysis=reasoner.analysis,
                          conversion=conversion, db=db, reason=reason,
                          warnings=list(project.warnings))
    return result
