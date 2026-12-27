"""
voidloops/importer/analysis.py — music-theoretic analysis of an imported project.

This is the semantic layer: it does NOT scan audio and does not treat the
project like an image. It reasons over notes, patterns, clips and routing as
*music* — pitch classes, intervals, meter, harmonic rhythm — and produces the
material the leitmotif database stores and the LLM tools reason over:

- **key / mode** estimation (Krumhansl–Schmuckler profiles over the
  duration-weighted pitch-class histogram),
- **chord / harmonic rhythm** per bar (triad template matching),
- **structural segmentation** into intro / verse / chorus / bridge / outro
  (feature novelty + recurrence, then role labelling),
- **motif detection**: repeated, transposition-invariant melodic interval
  sequences, repeated rhythmic (onset × duration) patterns, and repeated
  harmonic progressions.

Everything is deterministic, pure Python (stdlib only), and returns plain
dataclasses that serialize cleanly for the LLM tools.
"""
from __future__ import annotations

import math
from collections import Counter
from dataclasses import dataclass, field
from typing import Optional

from .ir import DAWProject, Note

# Krumhansl–Schmuckler key profiles (probe-tone ratings), pitch class 0..11.
_KS_MAJOR = [6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88]
_KS_MINOR = [6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17]
_PC_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]


@dataclass
class KeyEstimate:
    tonic: int                # pitch class 0..11
    mode: str                 # "major" | "minor"
    confidence: float         # 0..1 (normalised correlation margin)
    label: str                # "C major"

    @property
    def tonic_name(self) -> str:
        return _PC_NAMES[self.tonic]


@dataclass
class Chord:
    root: int                 # pitch class 0..11, or -1 when undetermined
    quality: str              # "major" | "minor" | "" (undetermined)
    confidence: float
    label: str


@dataclass
class Section:
    start_tick: int
    end_tick: int
    label: str                # intro | verse | chorus | bridge | outro | section
    start_bar: int
    end_bar: int              # exclusive
    confidence: float

    @property
    def duration_ticks(self) -> int:
        return self.end_tick - self.start_tick


@dataclass
class MotifCandidate:
    name: str
    kind: str                 # melodic | rhythmic | harmonic | mixed
    key: str                  # "C major"
    bpm: float
    beats_per_bar: int
    time_signature: str       # "4/4"
    instrumentation: list[str]
    notes: list[dict]         # {pitch, start, length, velocity} in BEATS
    start_tick: int
    end_tick: int
    section: str
    occurrences: int
    confidence: float
    description: str = ""


@dataclass
class AnalysisResult:
    key: KeyEstimate
    sections: list[Section]
    motifs: list[MotifCandidate]
    chords: list[tuple[int, int, Chord]]   # (start_bar, end_bar, Chord)
    bars: int = 0


# ── public entry point ───────────────────────────────────────────────────────────
def analyze(project: DAWProject, *, ppqn: Optional[int] = None) -> AnalysisResult:
    """Analyse an imported project: key, structure and leitmotif candidates."""
    ppqn = ppqn or project.ppqn
    arranged = project.arranged_notes()
    key = estimate_key([n["pitch"] for n in arranged],
                       [n["length"] for n in arranged])
    bars = _bar_count(project, arranged)
    chords = _chords_per_bar(project, arranged, bars)
    sections = _segment(project, arranged, chords, bars)
    motifs = _detect_motifs(project, arranged, key, sections, ppqn)
    return AnalysisResult(key=key, sections=sections, motifs=motifs,
                          chords=chords, bars=bars)


# ── key estimation ───────────────────────────────────────────────────────────────
def estimate_key(pitches: list[int], weights: Optional[list[int]] = None) -> KeyEstimate:
    hist = [0.0] * 12
    if weights is None:
        weights = [1] * len(pitches)
    for p, w in zip(pitches, weights):
        hist[p % 12] += max(0, w)
    total = sum(hist)
    if total == 0:
        return KeyEstimate(0, "major", 0.0, "C major")
    hist = [h / total for h in hist]

    best = None
    for mode, profile in (("major", _KS_MAJOR), ("minor", _KS_MINOR)):
        for tonic in range(12):
            rotated = [profile[(pc - tonic) % 12] for pc in range(12)]
            corr = _pearson(hist, rotated)
            if best is None or corr > best[0]:
                best = (corr, tonic, mode)
    corr, tonic, mode = best
    # a rough 0..1 confidence from the correlation (correlations cluster ~0.6-0.9)
    confidence = max(0.0, min(1.0, (corr - 0.3) / 0.6))
    return KeyEstimate(tonic, mode, confidence, f"{_PC_NAMES[tonic]} {mode}")


def _pearson(a: list[float], b: list[float]) -> float:
    n = len(a)
    ma = sum(a) / n
    mb = sum(b) / n
    cov = sum((x - ma) * (y - mb) for x, y in zip(a, b))
    va = sum((x - ma) ** 2 for x in a)
    vb = sum((y - mb) ** 2 for y in b)
    if va == 0 or vb == 0:
        return 0.0
    return cov / math.sqrt(va * vb)


# ── harmony per bar ──────────────────────────────────────────────────────────────
_TRIADS = {}     # (root, quality) -> pitch classes


def _triad(root: int, quality: str) -> frozenset:
    if quality == "major":
        return frozenset({root % 12, (root + 4) % 12, (root + 7) % 12})
    return frozenset({root % 12, (root + 3) % 12, (root + 7) % 12})


def _chords_per_bar(project: DAWProject, arranged: list[dict], bars: int) -> list:
    tpb = project.ticks_per_bar()
    out = []
    for bar in range(bars):
        lo, hi = bar * tpb, (bar + 1) * tpb
        weights = [0.0] * 12
        for n in arranged:
            if n["start"] >= hi or n["start"] + n["length"] <= lo:
                continue
            overlap = max(0, min(n["start"] + n["length"], hi) - max(n["start"], lo))
            weights[n["pitch"] % 12] += overlap
        total = sum(weights)
        if total == 0:
            out.append((bar, bar + 1, Chord(-1, "", 0.0, "NC")))
            continue
        best = None
        for root in range(12):
            for quality in ("major", "minor"):
                tones = _triad(root, quality)
                score = sum(weights[t] for t in tones) / total
                if best is None or score > best[0]:
                    best = (score, root, quality)
        score, root, quality = best
        conf = max(0.0, min(1.0, score))
        out.append((bar, bar + 1, Chord(root, quality, conf,
                                        f"{_PC_NAMES[root]} {quality}")))
    return out


# ── segmentation ─────────────────────────────────────────────────────────────────
def _bar_count(project: DAWProject, arranged: list[dict]) -> int:
    end = max((n["start"] + n["length"] for n in arranged), default=0)
    tpb = project.ticks_per_bar()
    return max(1, math.ceil(end / tpb))


def _segment(project: DAWProject, arranged: list[dict], chords: list,
             bars: int) -> list[Section]:
    tpb = project.ticks_per_bar()
    feats = [_bar_feature(project, arranged, chords, b, tpb) for b in range(bars)]
    novelty = [0.0]
    for i in range(1, bars):
        novelty.append(1.0 - _cosine(feats[i], feats[i - 1]))
    threshold = _threshold(novelty)
    boundaries = {0, bars}
    for i in range(1, bars):
        if novelty[i] >= threshold:
            boundaries.add(i)

    # collapse boundaries into sections and label them
    bounds = sorted(boundaries)
    sections = []
    for a, b in zip(bounds, bounds[1:]):
        sections.append(_SectionRange(a, b))
    _label_sections(sections, feats)

    out = []
    for s in sections:
        out.append(Section(start_tick=s.start * tpb, end_tick=s.end * tpb,
                           label=s.label, start_bar=s.start, end_bar=s.end,
                           confidence=s.confidence))
    return out


class _SectionRange:
    def __init__(self, start: int, end: int):
        self.start = start
        self.end = end
        self.label = "section"
        self.confidence = 0.5
        self.centroid: list[float] = []


def _bar_feature(project: DAWProject, arranged: list[dict], chords: list,
                 bar: int, tpb: int) -> list[float]:
    lo, hi = bar * tpb, (bar + 1) * tpb
    onsets = 0
    pitches = []
    instruments: set[str] = set()
    for n in arranged:
        if lo <= n["start"] < hi:
            onsets += 1
            pitches.append(n["pitch"])
            if n["instrument"]:
                instruments.add(n["instrument"])
    if pitches:
        mean_pitch = sum(pitches) / len(pitches)
        spread = (max(pitches) - min(pitches)) / 60.0
        pc_entropy = _pitch_class_entropy(pitches)
    else:
        mean_pitch, spread, pc_entropy = 0.0, 0.0, 0.0
    root = chords[bar][2].root if bar < len(chords) else -1
    root_norm = root / 11.0 if root >= 0 else 0.0
    return [min(1.0, onsets / 32.0), mean_pitch / 127.0, spread, pc_entropy,
            root_norm, min(1.0, len(instruments) / 8.0)]


def _pitch_class_entropy(pitches: list[int]) -> float:
    hist = Counter(p % 12 for p in pitches)
    total = len(pitches)
    ent = 0.0
    for c in hist.values():
        p = c / total
        ent -= p * math.log2(p)
    return ent / math.log2(12)      # normalise to 0..1


def _cosine(a: list[float], b: list[float]) -> float:
    dot = sum(x * y for x, y in zip(a, b))
    na = math.sqrt(sum(x * x for x in a))
    nb = math.sqrt(sum(y * y for y in b))
    if na == 0 or nb == 0:
        return 1.0
    return dot / (na * nb)


def _threshold(novelty: list[float]) -> float:
    mean = sum(novelty) / len(novelty)
    var = sum((v - mean) ** 2 for v in novelty) / len(novelty)
    return max(0.45, mean + 0.6 * math.sqrt(var))


def _label_sections(sections: list[_SectionRange], feats: list[list[float]]) -> None:
    if not sections:
        return
    for s in sections:
        seg = feats[s.start:s.end]
        n = len(seg)
        s.centroid = [sum(f[i] for f in seg) / n for i in range(len(seg[0]))]

    # repeated sections (chorus candidates): highest mutual similarity
    sim = [[_cosine(a.centroid, b.centroid) for b in sections] for a in sections]
    repeat_score = []
    for i, s in enumerate(sections):
        others = [sim[i][j] for j in range(len(sections)) if j != i]
        repeat_score.append(max(others) if others else 0.0)
    chorus_idx = repeat_score.index(max(repeat_score)) if repeat_score else 0

    n = len(sections)
    for i, s in enumerate(sections):
        length = s.end - s.start
        if i == chorus_idx and n > 1:
            s.label = "chorus"
        elif i == 0:
            s.label = "intro" if length <= 2 or n == 1 else "verse"
        elif i == n - 1:
            s.label = "outro" if length <= 2 else "verse"
        else:
            # a lone, dissimilar, short section between repeats = bridge
            if repeat_score[i] < 0.85 * repeat_score[chorus_idx] and length <= 4:
                s.label = "bridge"
            else:
                s.label = "verse"
        s.confidence = min(1.0, 0.5 + 0.5 * repeat_score[i])


# ── motif detection ──────────────────────────────────────────────────────────────
def _detect_motifs(project: DAWProject, arranged: list[dict], key: KeyEstimate,
                   sections: list[Section], ppqn: int) -> list[MotifCandidate]:
    motifs: list[MotifCandidate] = []
    motifs.extend(_melodic_motifs(project, arranged, key, sections, ppqn))
    motifs.extend(_rhythmic_motifs(project, arranged, key, sections, ppqn))
    motifs.extend(_harmonic_motifs(project, key, sections, ppqn))
    return motifs[:24]


def _section_at(sections: list[Section], tick: int) -> str:
    for s in sections:
        if s.start_tick <= tick < s.end_tick:
            return s.label
    return "section"


def _to_beats(notes: list[dict], ppqn: int, start_tick: int) -> list[dict]:
    out = []
    for n in notes:
        out.append({"pitch": n["pitch"],
                    "start": (n["start"] - start_tick) / ppqn,
                    "length": n["length"] / ppqn,
                    "velocity": n["velocity"]})
    return out


def _melodic_motifs(project: DAWProject, arranged: list[dict], key: KeyEstimate,
                    sections: list[Section], ppqn: int) -> list[MotifCandidate]:
    # group notes by voice (instrument + track), then mine interval n-grams
    voices: dict[str, list[dict]] = {}
    for n in arranged:
        voice = f"{n['instrument']}|{n['track_id']}"
        voices.setdefault(voice, []).append(n)

    candidates = []
    for voice, notes in voices.items():
        notes = sorted(notes, key=lambda x: (x["start"], x["pitch"]))
        for size in (3, 4, 5):
            grams = Counter()
            occ: dict[tuple, list[int]] = {}
            for i in range(len(notes) - size + 1):
                window = notes[i:i + size]
                intervals = tuple(window[j + 1]["pitch"] - window[j]["pitch"]
                                  for j in range(size - 1))
                grams[intervals] += 1
                occ.setdefault(intervals, []).append(i)
            for intervals, count in grams.most_common(12):
                if count < 2 or len(set(intervals)) == 0:
                    continue
                idx = occ[intervals][0]
                rep = notes[idx:idx + size]
                start_tick = rep[0]["start"]
                end_tick = rep[-1]["start"] + rep[-1]["length"]
                inst = sorted({n["instrument"] for n in rep if n["instrument"]})
                candidates.append(MotifCandidate(
                    name=f"mel-{key.tonic_name}-{_sig(intervals)}",
                    kind="melodic",
                    key=key.label, bpm=project.bpm_at(start_tick),
                    beats_per_bar=project.initial_numerator,
                    time_signature=f"{project.initial_numerator}/{project.initial_denominator}",
                    instrumentation=inst,
                    notes=_to_beats(rep, ppqn, start_tick),
                    start_tick=start_tick, end_tick=end_tick,
                    section=_section_at(sections, start_tick),
                    occurrences=count,
                    confidence=min(1.0, count / 4.0),
                    description=f"a {size}-note interval sequence "
                                f"{_intervals_label(intervals)} repeated {count}×"))
    return candidates


def _intervals_label(intervals: tuple[int, ...]) -> str:
    words = []
    for d in intervals:
        if d == 0:
            words.append("unison")
        else:
            words.append(f"{'+' if d > 0 else ''}{d}")
    return " ".join(words)


def _rhythmic_motifs(project: DAWProject, arranged: list[dict], key: KeyEstimate,
                     sections: list[Section], ppqn: int) -> list[MotifCandidate]:
    sixteenth = ppqn / 4
    voices: dict[str, list[dict]] = {}
    for n in arranged:
        voices.setdefault(f"{n['instrument']}|{n['track_id']}", []).append(n)

    candidates = []
    for voice, notes in voices.items():
        notes = sorted(notes, key=lambda x: x["start"])
        cells = []
        for n in notes:
            cells.append((round(n["start"] / sixteenth),
                          round(n["length"] / sixteenth)))
        for size in (2, 3, 4):
            grams = Counter()
            occ = {}
            for i in range(len(cells) - size + 1):
                gram = tuple(cells[i:i + size])
                grams[gram] += 1
                occ.setdefault(gram, []).append(i)
            for gram, count in grams.most_common(8):
                if count < 2:
                    continue
                idx = occ[gram][0]
                rep = notes[idx:idx + size]
                start_tick = rep[0]["start"]
                end_tick = rep[-1]["start"] + rep[-1]["length"]
                inst = sorted({n["instrument"] for n in rep if n["instrument"]})
                candidates.append(MotifCandidate(
                    name=f"rhy-{_sig(gram)}",
                    kind="rhythmic",
                    key=key.label, bpm=project.bpm_at(start_tick),
                    beats_per_bar=project.initial_numerator,
                    time_signature=f"{project.initial_numerator}/{project.initial_denominator}",
                    instrumentation=inst,
                    notes=_to_beats(rep, ppqn, start_tick),
                    start_tick=start_tick, end_tick=end_tick,
                    section=_section_at(sections, start_tick),
                    occurrences=count,
                    confidence=min(1.0, count / 4.0),
                    description=f"a {size}-event onset/duration rhythm repeated {count}×"))
    return candidates


def _harmonic_motifs(project: DAWProject, key: KeyEstimate,
                     sections: list[Section], ppqn: int) -> list[MotifCandidate]:
    arranged = project.arranged_notes()
    chords = _chords_per_bar(project, arranged, _bar_count(project, arranged))
    prog = [f"{c.root}:{c.quality}" if c.root >= 0 else "NC" for _, _, c in chords]
    tpb = project.ticks_per_bar()
    candidates = []
    for size in (2, 4):
        grams = Counter()
        occ = {}
        for i in range(len(prog) - size + 1):
            gram = tuple(prog[i:i + size])
            if all(x == "NC" for x in gram):
                continue
            grams[gram] += 1
            occ.setdefault(gram, []).append(i)
        for gram, count in grams.most_common(8):
            if count < 2:
                continue
            start_bar = occ[gram][0]
            start_tick = start_bar * tpb
            candidates.append(MotifCandidate(
                name=f"harm-{'-'.join(gram)}",
                kind="harmonic",
                key=key.label, bpm=project.bpm_at(start_tick),
                beats_per_bar=project.initial_numerator,
                time_signature=f"{project.initial_numerator}/{project.initial_denominator}",
                instrumentation=[],
                notes=[],
                start_tick=start_tick, end_tick=(start_bar + size) * tpb,
                section=_section_at(sections, start_tick),
                occurrences=count,
                confidence=min(1.0, count / 4.0),
                description=f"the chord progression {' → '.join(gram)} repeated {count}×"))
    return candidates


def _sig(seq) -> str:
    """A compact, deterministic, human-readable signature for naming motifs."""
    if not seq:
        return "0"
    if all(isinstance(x, int) for x in seq):
        return "".join(f"{'+' if x > 0 else ''}{x}" for x in seq)
    return "-".join(f"{a}:{b}" for a, b in seq)


# ── description generation (shared with the LLM layer) ───────────────────────────
def describe(project: DAWProject, result: AnalysisResult) -> str:
    """A plain-language summary of the analysis (offline; the LLM expands it)."""
    lines = [
        f"Imported {project.format.upper()} project '{project.name}' "
        f"at {project.initial_bpm:g} BPM in "
        f"{project.initial_numerator}/{project.initial_denominator}.",
        f"Estimated key: {result.key.label} "
        f"(confidence {result.key.confidence:.0%}).",
        f"Structure ({len(result.sections)} sections): "
        + ", ".join(f"{s.label}[{s.start_bar}:{s.end_bar}]"
                    for s in result.sections) + ".",
        f"Detected {len(result.motifs)} leitmotif candidate(s): "
        + ", ".join(f"{m.kind}:{m.name}" for m in result.motifs[:8]) + ".",
    ]
    return "\n".join(lines)
