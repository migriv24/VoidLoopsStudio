"""
voidloops.importer.__main__ — a small CLI for the import pipeline.

    python -m voidloops.importer song.mmpz [--db leitmotifs.sqlite3] [--no-convert]

Prints the import report (key, structure, leitmotifs, warnings). This is the
headless path until the VLS GUI grows an import surface.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

from . import import_project


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(prog="python -m voidloops.importer",
                                     description="Import an FL Studio or LMMS "
                                                 "project into Void Loops Studio.")
    parser.add_argument("project", help="a .flp, .mmp or .mmpz file")
    parser.add_argument("--db", default=None,
                        help="path for the leitmotif database (default: in-memory)")
    parser.add_argument("--no-convert", action="store_true",
                        help="analyse only; do not build the VLS object model")
    parser.add_argument("--json", action="store_true", dest="as_json",
                        help="print the report as JSON")
    args = parser.parse_args(argv)

    result = import_project(args.project, db_path=args.db,
                            convert_project=not args.no_convert)
    if args.as_json:
        report = {
            "project": result.project.to_dict(),
            "key": result.key.label if result.key else None,
            "sections": [{"label": s.label, "start_bar": s.start_bar,
                          "end_bar": s.end_bar, "confidence": s.confidence}
                         for s in result.sections],
            "motifs": result.motifs,
            "warnings": result.warnings,
        }
        print(json.dumps(report, indent=2))
    else:
        print(result.summary())
        if result.key:
            print(f"  key:      {result.key.label} "
                  f"(confidence {result.key.confidence:.0%})")
        for s in result.sections:
            print(f"  section:  {s.label:<8} bars {s.start_bar}-{s.end_bar}")
        for m in result.motifs[:12]:
            print(f"  motif:    {m['kind']:<9} {m['name']}  "
                  f"[{m['key']}]  {m['section'] or '-'}  "
                  f"conf {m['confidence']:.0%}")
        for w in result.warnings:
            print(f"  warning:  {w}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
