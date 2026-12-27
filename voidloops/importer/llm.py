"""
voidloops/importer/llm.py — the LLM-assisted reasoning sub-library.

VLS's import pipeline has a deterministic, music-theoretic core
(:mod:`voidloops.importer.analysis`) and an optional LLM layer on top. This
module is that layer: it exposes the parsed project, the analysis results and
the leitmotif database as **tools**, and lets an LLM drive them.

Two ways to use it:

- **Offline (no model):** :meth:`ImportReasoner.run` runs the deterministic
  pipeline — analyse, describe, identify leitmotifs, write them into the
  database — and returns everything the LLM would have been asked to do.
- **With a model:** pass ``model``, a callable with the signature
  ``model(messages, tools) -> dict`` returning OpenAI-style tool calls:

      {"content": "…",            # optional assistant text
       "tool_calls": [{"type": "function",
                        "function": {"name": "…", "arguments": "{…}"}}]}

  The reasoner loops: it hands the model the system prompt + tool schemas,
  executes any tool calls, feeds the results back, and stops when the model
  returns content with no further tool calls.

Every tool returns plain JSON-able dicts. Writing into the VLS leitmotif
database is a tool call too (``write_results``), so the LLM's proposals become
persisted, reviewable rows — never unmediated edits: entries are written with
``reviewed=False`` until a human (or an explicit later call) confirms them.
"""
from __future__ import annotations

import json
from dataclasses import dataclass, field
from typing import Any, Callable, Optional

from .analysis import AnalysisResult, analyze, describe
from .db import LeitmotifDatabase, LeitmotifEntry, entry_from_motif, write_motif_to_project
from .ir import DAWProject

ModelFn = Callable[[list[dict], list[dict]], dict]

_SYSTEM_PROMPT = (
    "You are the semantic import assistant for Void Loops Studio. You reason over a "
    "parsed DAW project (patterns, playlist arrangement, mixer routing, automation, "
    "tempo and time-signature changes, instruments and samples) that has already been "
    "translated into VLS's object model. Use the provided tools to describe the "
    "project, propose a structural segmentation, identify leitmotifs (recurring "
    "melodic, harmonic and rhythmic motifs), generate descriptions, and write the "
    "results into the VLS leitmotif database. Work musically, not as image analysis: "
    "reason about keys, intervals, meter and form. Prefer the analysis tools over "
    "guessing. Remember that conversion is a proposal for human review — flag "
    "uncertainty rather than hiding it."
)


@dataclass
class Tool:
    name: str
    description: str
    parameters: dict
    fn: Callable[..., Any]

    def schema(self) -> dict:
        return {"type": "function",
                "function": {"name": self.name,
                             "description": self.description,
                             "parameters": self.parameters}}


class ImportReasoner:
    """The LLM (or offline) reasoning surface over one imported project."""

    def __init__(self, project: DAWProject, db: LeitmotifDatabase, *,
                 proj=None, model: Optional[ModelFn] = None):
        self.project = project
        self.db = db
        self.proj = proj
        self.model = model
        self.analysis: Optional[AnalysisResult] = None
        self.entries: dict[str, LeitmotifEntry] = {}
        self._tools = self._build_tools()

    # ── the tool set ──────────────────────────────────────────────────────────────
    def _build_tools(self) -> dict[str, Tool]:
        def describe_project(args: dict) -> dict:
            result = self._ensure_analysis()
            arranged = self.project.arranged_notes()
            instruments = sorted({n["instrument"] for n in arranged if n["instrument"]})
            return {"description": describe(self.project, result),
                    "stats": {"notes": len(arranged),
                              "patterns": len(self.project.patterns),
                              "clips": len(self.project.clips),
                              "tracks": len(self.project.tracks),
                              "instruments": instruments,
                              "bars": result.bars,
                              "key": result.key.label}}

        def propose_segmentation(args: dict) -> dict:
            result = self._ensure_analysis()
            return {"sections": [{"label": s.label, "start_bar": s.start_bar,
                                  "end_bar": s.end_bar,
                                  "start_tick": s.start_tick,
                                  "end_tick": s.end_tick,
                                  "confidence": s.confidence}
                                 for s in result.sections]}

        def identify_leitmotifs(args: dict) -> dict:
            result = self._ensure_analysis()
            min_conf = float(args.get("min_confidence", 0.25))
            motifs = [m for m in result.motifs if m.confidence >= min_conf]
            return {"motifs": [{"name": m.name, "kind": m.kind, "key": m.key,
                                "section": m.section, "occurrences": m.occurrences,
                                "confidence": m.confidence,
                                "description": m.description,
                                "notes": m.notes} for m in motifs]}

        def generate_description(args: dict) -> dict:
            result = self._ensure_analysis()
            motif_name = str(args.get("motif", ""))
            for m in result.motifs:
                if m.name == motif_name:
                    return {"motif": motif_name,
                            "description": m.description or describe(self.project, result)}
            return {"motif": motif_name, "description": "", "error": "not found"}

        def write_results(args: dict) -> dict:
            result = self._ensure_analysis()
            names = args.get("motifs") or [m.name for m in result.motifs]
            if not isinstance(names, list):
                names = [names]
            ids = []
            for m in result.motifs:
                if m.name not in names or m.confidence < float(args.get("min_confidence", 0.0)):
                    continue
                entry = self._entry_for(m)
                eid = self.db.insert(entry)
                ids.append({"id": eid, "name": entry.name, "kind": entry.kind,
                            "key": entry.key, "section": entry.section})
                if self.proj is not None and bool(args.get("write_to_project", True)):
                    write_motif_to_project(self.proj, entry)
            return {"written": ids, "count": len(ids)}

        def search_motifs(args: dict) -> dict:
            rows = self.db.search(str(args.get("query", "")),
                                  kind=args.get("kind") or None,
                                  key=args.get("key") or None,
                                  source_project=args.get("source_project") or None,
                                  limit=int(args.get("limit", 50)))
            return {"motifs": rows, "count": len(rows)}

        tools = [
            Tool("describe_project",
                 "Summarise the imported project: key, structure, instruments, counts.",
                 {"type": "object", "properties": {}, "additionalProperties": False},
                 describe_project),
            Tool("propose_segmentation",
                 "Propose structural sections (intro, verse, chorus, bridge, outro).",
                 {"type": "object", "properties": {}, "additionalProperties": False},
                 propose_segmentation),
            Tool("identify_leitmotifs",
                 "Return detected recurring melodic/harmonic/rhythmic motifs.",
                 {"type": "object",
                  "properties": {"min_confidence": {"type": "number"}},
                  "additionalProperties": False},
                 identify_leitmotifs),
            Tool("generate_description",
                 "Generate a prose description for one motif by name.",
                 {"type": "object",
                  "properties": {"motif": {"type": "string"}},
                  "required": ["motif"], "additionalProperties": False},
                 generate_description),
            Tool("write_results",
                 "Write analysed leitmotifs into the VLS leitmotif database (and "
                 "optionally the project state document).",
                 {"type": "object",
                  "properties": {"motifs": {"type": "array", "items": {"type": "string"}},
                                 "min_confidence": {"type": "number"},
                                 "write_to_project": {"type": "boolean"}},
                  "additionalProperties": False},
                 write_results),
            Tool("search_motifs",
                 "Search the leitmotif database.",
                 {"type": "object",
                  "properties": {"query": {"type": "string"},
                                 "kind": {"type": "string"},
                                 "key": {"type": "string"},
                                 "source_project": {"type": "string"},
                                 "limit": {"type": "integer"}},
                  "additionalProperties": False},
                 search_motifs),
        ]
        return {t.name: t for t in tools}

    def tool_schemas(self) -> list[dict]:
        return [t.schema() for t in self._tools.values()]

    def call_tool(self, name: str, arguments: dict | str) -> dict:
        tool = self._tools.get(name)
        if tool is None:
            return {"error": f"unknown tool {name!r}"}
        if isinstance(arguments, str):
            arguments = json.loads(arguments or "{}")
        try:
            result = tool.fn(arguments or {})
            return {"tool": name, "result": result}
        except Exception as exc:                       # noqa: BLE001 — the LLM loop
            return {"tool": name, "error": str(exc)}   # must never crash on bad args

    # ── orchestration ─────────────────────────────────────────────────────────────
    def run(self, prompt: Optional[str] = None, *, write: bool = True) -> dict:
        """Run the pipeline. Offline: deterministic analysis + (optionally) write.
        With a model: let the model drive the tools."""
        if self.model is None:
            return self._run_offline(prompt, write)
        return self._run_llm(prompt)

    def _ensure_analysis(self) -> AnalysisResult:
        if self.analysis is None:
            self.analysis = analyze(self.project)
        return self.analysis

    def _entry_for(self, m) -> LeitmotifEntry:
        if m.name not in self.entries:
            tonic, mode = (self._ensure_analysis().key.tonic_name,
                           self._ensure_analysis().key.mode)
            self.entries[m.name] = entry_from_motif(
                m, self.project, name=self._unique_name(m.name),
                tonic=tonic, mode=mode)
        return self.entries[m.name]

    def _unique_name(self, base: str) -> str:
        taken = {row["name"] for row in self.db.list_all(10000)}
        name = base
        i = 2
        while name in taken:
            name = f"{base}-{i}"
            i += 1
        return name

    def _run_offline(self, prompt: Optional[str], write: bool) -> dict:
        result = self._ensure_analysis()
        written = []
        if write:
            written = self.call_tool("write_results", {"write_to_project": self.proj is not None})
        return {"mode": "offline",
                "description": describe(self.project, result),
                "key": result.key.label,
                "sections": self.call_tool("propose_segmentation", {}),
                "motif_count": len(result.motifs),
                "written": written}

    def _run_llm(self, prompt: Optional[str]) -> dict:
        messages = [{"role": "system", "content": _SYSTEM_PROMPT},
                    {"role": "user",
                     "content": prompt or _default_prompt(self.project)}]
        calls = []
        for _ in range(8):
            reply = self.model(messages, self.tool_schemas())
            tool_calls = reply.get("tool_calls") or []
            content = reply.get("content") or ""
            if tool_calls:
                messages.append({"role": "assistant", "content": content,
                                 "tool_calls": tool_calls})
                for tc in tool_calls:
                    fn = tc.get("function") or tc
                    name = fn.get("name", "")
                    args = fn.get("arguments", "{}")
                    outcome = self.call_tool(name, args)
                    calls.append(outcome)
                    messages.append({"role": "tool",
                                     "tool_call_id": tc.get("id", name),
                                     "content": json.dumps(outcome)})
            else:
                return {"mode": "llm", "content": content, "tool_calls": calls}
        return {"mode": "llm", "content": "", "tool_calls": calls,
                "warning": "reasoning stopped after 8 tool-call rounds"}


def _default_prompt(project: DAWProject) -> str:
    return (f"Analyse the imported {project.format.upper()} project "
            f"'{project.name}', propose its structure, identify its leitmotifs, "
            f"generate descriptions, and write the results into the database.")
