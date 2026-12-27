"""
voidloops/importer/convert.py — IR → VLS object model.

VLS is a node graph of coarse, looping musical units, not a timeline. The
conversion therefore does NOT attempt a literal drag-and-drop of a DAW timeline.
It maps the source project's *material* into the VLS vocabulary:

- every **DAW pattern** becomes a reusable VLS **mantle** (the Loop unit) with a
  ``midi`` node carrying its notes;
- every **instrument** becomes a generator node (``osc`` for synths, ``sampler``
  + ``sample-in`` for sample sources, ``vst-instrument`` for plugins);
- every **clip** on the source timeline becomes a concrete instance chain in the
  ``main`` patch — ``midi`` (offset = clip start, repeat = 1) → generator → the
  master ``mix`` → ``output`` — so the imported piece renders as an
  approximation of its arrangement;
- **mixer routing**, **automation**, **tempo/time-signature changes** and the
  full **arrangement table** are preserved as data in ``config.import`` (VLS has
  no timeline to hang them on yet; the data is there for the semantic layer and
  for later, manual wiring).

The report the converter returns lists every mapping and every caveat; the
pipeline treats conversion as a proposal for review rather than a finished
result (structural mismatches are expected and surfaced, not hidden).
"""
from __future__ import annotations

import json
from typing import Any, Optional

from .ir import DAWProject, Instrument, Pattern

# plugin → oscillator wave, for the synth instruments VLS can voice natively
_SYNTH_WAVES = {
    "kicker": "sine", "lb302": "sine", "bassbooster": "sine",
    "tripleoscillator": "triangle", "sfxr": "square", "nes": "square",
}
_DEFAULT_WAVE = "triangle"


def _slug(name: str, fallback: str) -> str:
    out = "".join(c if (c.isalnum() or c in "-_") else "-" for c in name).strip("-")
    return out or fallback


def convert(project: DAWProject, proj, *, active_patch: str = "main") -> dict[str, Any]:
    """Convert a parsed :class:`DAWProject` into `proj` (a
    :class:`~voidloops.project.VoidLoopsProject`). Returns a mapping report."""
    scale = proj.meta.ppqn / project.ppqn
    report: dict[str, Any] = {
        "format": project.format,
        "source": project.source_path,
        "mantles": [],
        "instruments": {},
        "clips": [],
        "warnings": list(project.warnings),
    }

    proj.set_meta(bpm=project.initial_bpm,
                  beats_per_bar=project.initial_numerator,
                  beat_unit=project.initial_denominator)

    # 1) reusable material: one mantle per DAW pattern
    pattern_mantles: dict[str, str] = {}
    for pat in project.patterns:
        mantle = _unique_mantle(proj, _slug(pat.name, "pattern"))
        proj.new_pattern(mantle)
        pattern_mantles[pat.id] = mantle
        report["mantles"].append({"mantle": mantle, "pattern": pat.id,
                                  "notes": len(pat.notes)})
        if not pat.notes:
            continue
        midi = proj.add_node("midi", name="midi1")
        for n in pat.notes:
            proj.add_note(n.pitch, int(round(n.start * scale)),
                          max(1, int(round(n.length * scale))),
                          n.velocity, node=midi)
        # a self-contained voice so the Loop renders on its own
        gen = _add_generator(proj, _instrument_for_pattern(project, pat))
        proj.wire(midi, gen)
        proj.cmd(f"setjson {midi} repeat 1")

    # 2) the arrangement, in the main patch
    proj.new_pattern(active_patch)
    mix = proj.add_node("mix", gain=1)
    out = proj.add_node("output", gain=1)
    proj.wire(mix, out)

    max_end = 0
    for i, clip in enumerate(project.clips):
        pat = project.pattern(clip.pattern_id)
        if pat is None:
            report["warnings"].append(f"clip references missing pattern "
                                      f"{clip.pattern_id!r}")
            continue
        track = project.track(clip.track_id) if clip.track_id else None
        inst = project.instrument(track.instrument_id) if track else None
        length_ticks = clip.length or pat.length_ticks
        start = int(round(clip.start * scale))
        length_scaled = int(round(length_ticks * scale))
        max_end = max(max_end, start + length_scaled)

        if not pat.notes:
            # an audio clip (sample): the sample source goes straight into the mix
            if inst is not None and inst.kind == "sample":
                src = proj.add_node("sample-in", path=inst.sample or "", gain=1)
                proj.wire(src, mix)
                report["clips"].append({"clip": i, "pattern": pat.id,
                                        "start_ticks": start,
                                        "length_ticks": length_scaled,
                                        "kind": "sample", "generator": src})
            else:
                report["warnings"].append(
                    f"clip {i} ({pat.id}) has no notes and no sample; skipped")
            continue

        gen = _add_generator(proj, inst)
        midi_kwargs: dict[str, Any] = {"offset": start, "repeat": 1}
        if length_scaled > 0:
            midi_kwargs["length"] = length_scaled
        midi = proj.add_node("midi", name=f"midi{i + 1}", **midi_kwargs)
        for n in pat.notes:
            proj.add_note(n.pitch, int(round(n.start * scale)),
                          max(1, int(round(n.length * scale))),
                          n.velocity, node=midi)
        proj.wire(midi, gen)
        proj.wire(gen, mix)
        report["clips"].append({"clip": i, "pattern": pat.id, "start_ticks": start,
                                "length_ticks": length_scaled,
                                "midi": midi, "generator": gen})

    if max_end:
        proj.cmd(f"setjson {out} duration {max_end}")

    # 3) the parts VLS has no timeline for: preserved as data for the semantic
    #    layer and for later manual wiring
    _record_import_config(proj, project, report, scale)
    report["max_end_ticks"] = max_end
    return report


# ── instruments → generator nodes ─────────────────────────────────────────────────
def _instrument_for_pattern(project: DAWProject, pat: Pattern) -> Optional[Instrument]:
    """The first instrument whose track carries this pattern (best-effort voice)."""
    for clip in project.clips:
        if clip.pattern_id != pat.id:
            continue
        track = project.track(clip.track_id) if clip.track_id else None
        inst = project.instrument(track.instrument_id) if track else None
        if inst is not None:
            return inst
    return None


def _add_generator(proj, inst: Optional[Instrument]) -> Optional[str]:
    if inst is None:
        return proj.add_node("osc", wave=_DEFAULT_WAVE)
    if inst.kind == "sampler" and inst.sample:
        src = proj.add_node("sample-in", path=inst.sample, gain=1)
        smp = proj.add_node("sampler", root=60)
        proj.wire(src, smp, dst_port="sample")
        return smp
    if inst.kind == "sample":
        return proj.add_node("sample-in", path=inst.sample or "", gain=1)
    if inst.kind == "vst":
        return proj.add_node("vst-instrument", plugin=inst.plugin or "plugin",
                             preset=inst.preset or "")
    wave = _SYNTH_WAVES.get(inst.plugin.lower(), _DEFAULT_WAVE)
    return proj.add_node("osc", wave=wave)


def _unique_mantle(proj, base: str) -> str:
    existing = set(proj.cmd("mantles")["data"] or [])
    if base not in existing:
        return base
    i = 1
    while f"{base}-{i}" in existing:
        i += 1
    return f"{base}-{i}"


def _record_import_config(proj, project: DAWProject, report: dict, scale: float) -> None:
    """Persist the source metadata and the arrangement table into config.import."""
    arrangement = [
        {"pattern": clip.pattern_id, "track": clip.track_id,
         "start": int(round(clip.start * scale)),
         "length": int(round((clip.length or 0) * scale))}
        for clip in project.clips
    ]
    data = {
        "format": project.format,
        "source": project.source_path,
        "name": project.name,
        "ppqn_scale": scale,
        "initial_bpm": project.initial_bpm,
        "initial_time_signature": [project.initial_numerator,
                                   project.initial_denominator],
        "tempo_changes": [{"start": int(round(t.start * scale)), "bpm": t.bpm}
                          for t in project.tempo_changes],
        "time_signature_changes": [
            {"start": int(round(t.start * scale)), "numerator": t.numerator,
             "denominator": t.denominator}
            for t in project.time_signature_changes],
        "mixer_sends": [{"source": s.source, "destination": s.destination,
                         "amount": s.amount} for s in project.mixer_sends],
        "automation": [{"target": a.target, "start": int(round(a.start * scale)),
                        "value": a.value} for a in project.automation],
        "arrangement": arrangement,
        "warnings": report["warnings"],
    }
    blob = json.dumps(data, separators=(",", ":"))
    res = proj.cmd(f"config set import '{blob}'")
    if not res["ok"]:
        report["warnings"].append(f"could not persist config.import: {res['lines']}")
