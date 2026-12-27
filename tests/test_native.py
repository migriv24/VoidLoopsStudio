"""
tests/test_native.py — VLS as an audio library (2026-11-22).

Two halves. The REFERENCE half (always runs) pins the new vocabulary in the
Python implementation: the envelope, noise, the filters, world-in and event-in,
a mix's gain, per-output gains, the window, the loop render, the command line.
The PARITY half (skips when vls_audio is not built) holds the native engine to
the reference: the same snapshot, rendered both ways, must agree sample for
sample within 16-bit resolution — the reference is the spec, so the engine a
game links is the studio's sound, not an approximation of it.
"""
from __future__ import annotations

import json
import math
import subprocess
import sys
import wave
from pathlib import Path

import pytest

from voidloops import VoidLoopsProject, compile_render
from voidloops import native
from voidloops.backend import SAMPLE_RATE, render_samples

PPQN = 96
SR = SAMPLE_RATE


def rms(x, a=0, b=None):
    seg = x[a:b]
    return math.sqrt(sum(v * v for v in seg) / max(len(seg), 1))


def chain(proj, *, osc=None, effects=(), notes=((60, 0, PPQN),), out=None, seq=None):
    """sequencer → osc → effects… → output; returns the node names."""
    s = proj.add_node("sequencer", **(seq or {"repeat": 1}))
    o = proj.add_node("osc", **(osc or {"wave": "sine"}))
    proj.wire(s, o)
    prev = o
    names = []
    for fx in effects:
        e = proj.add_node("effect", **fx)
        proj.wire(prev, e)
        prev = e
        names.append(e)
    outn = proj.add_node("output", **(out or {"gain": 1}))
    proj.wire(prev, outn)
    for p, st, ln in notes:
        proj.add_note(p, st, ln, velocity=120, node=s)
    return s, o, names, outn


# ── the reference half ─────────────────────────────────────────────────────────

def test_adsr_release_rings_after_note_off(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, osc={"wave": "sine", "attack": 0.01, "release": 0.4})
        snap = compile_render(proj)
        x = render_samples(snap)
        note_end = int(0.5 * SR)                 # one beat at 120 BPM
        assert len(x) >= note_end + int(0.39 * SR), "the window holds the release"
        assert rms(x, note_end + 2000, note_end + 6000) > 0.02, "sounding after note-off"
        assert rms(x, 0, 200) < rms(x, 2000, 4000), "the attack rises"


def test_legacy_envelope_is_unchanged(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj)
        x = render_samples(compile_render(proj))
        assert len(x) == int(0.5 * SR), "no ADSR field set: the note's own length, as ever"


def test_noise_and_the_lowpass(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("raw")
        chain(proj, osc={"wave": "noise"})
        raw = render_samples(compile_render(proj))
        proj.new_pattern("dark")
        chain(proj, osc={"wave": "noise"}, effects=[{"type": "lowpass", "amount": 300}])
        dark = render_samples(compile_render(proj))
    hf = lambda x: sum((x[i] - x[i - 1]) ** 2 for i in range(1000, 15000))
    assert rms(raw, 1000, 15000) > 0.1
    assert hf(dark) < 0.05 * hf(raw)


def test_mix_gain_is_heard_and_zero_is_silence(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        s = proj.add_node("sequencer", repeat=1)
        o = proj.add_node("osc", wave="sine")
        m = proj.add_node("mix", gain=0)
        out = proj.add_node("output", gain=1)
        proj.wire(s, o)
        proj.wire(o, m)
        proj.wire(m, out)
        proj.add_note(60, 0, PPQN, velocity=120, node=s)
        assert max(abs(v) for v in render_samples(compile_render(proj))) == 0.0
        proj.cmd(f"setjson {m} gain 0.5")
        assert max(abs(v) for v in render_samples(compile_render(proj))) > 0.1


def test_each_output_is_its_own_stem(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, out={"gain": 1})
        chain(proj, notes=((72, 0, PPQN),), out={"gain": 0})
        snap = compile_render(proj)
        x = render_samples(snap)
        # only C4 survives: the silent output does not silence the other one
        zc = sum(1 for i in range(1, len(x)) if (x[i - 1] < 0) != (x[i] < 0))
        assert abs(zc / 2 / (len(x) / SR) - 261.6) < 3


def test_the_window_counts_every_voice(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, notes=((60, 0, PPQN),))              # osc1: one beat
        chain(proj, notes=((64, 0, 4 * PPQN),))          # osc2: four beats
        x = render_samples(compile_render(proj))
        assert len(x) == int(2.0 * SR), f"{len(x) / SR:.2f} s: the longer voice is not cut"


def test_loop_render_wraps_the_tail(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, notes=((60, 0, PPQN // 2), (64, 3 * PPQN, PPQN // 2)),
              effects=[{"type": "delay", "amount": 0.3, "feedback": 0.6}],
              out={"gain": 1, "duration": 4 * PPQN})
        snap = compile_render(proj)
        once = render_samples(snap)
        loop = render_samples(snap, loop=True)
        assert len(loop) == int(2.0 * SR)
        a, b = int(0.26 * SR), int(0.29 * SR)
        assert rms(loop, a, b) > rms(once, a, b) + 1e-4, "the last note's echoes arrive at the top"


def test_world_in_offline_default_and_live_binding(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        _, _, _, outn = chain(proj)
        w = proj.add_node("world-in", name="world:level", default=0.25, min=0, max=1)
        proj.wire(w, outn, dst_port="p:gain")
        snap = compile_render(proj)
        assert snap["controls"] == [{"name": "world:level", "default": 0.25, "min": 0.0,
                                     "max": 1.0, "smooth": 0.05}]
        assert snap["bindings"][0]["node"] == outn
        assert snap["bindings"][0]["field"] == "gain"
        assert snap["bindings"][0]["expr"]["op"] == "world"
        quiet = max(abs(v) for v in render_samples(snap))
        assert 0.1 < quiet < 0.2, f"offline it reads its default (peak {quiet:.3f})"


def test_a_constant_graph_is_not_a_binding(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        _, _, _, outn = chain(proj)
        v = proj.add_node("value", value=0.5)
        proj.wire(v, outn, dst_port="p:gain")
        assert compile_render(proj)["bindings"] == [], "nothing live: folded at compile, as before"


def test_event_in_compiles_to_a_trigger(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("sfx")
        ev = proj.add_node("event-in", event="land", pitch=72, length=48, quantize="beat")
        o = proj.add_node("osc", wave="triangle", release=0.2)
        out = proj.add_node("output", gain=1)
        proj.wire(ev, o)
        proj.wire(o, out)
        snap = compile_render(proj)
        (v,) = snap["voices"]
        assert v["notes"] == []
        assert v["trigger"] == {"event": "land", "pitch": 72.0, "length_s": 0.25,
                                "velocity": 100.0, "quantize": "beat"}
        assert render_samples(snap) == [], "offline nobody sends the event: silence"


def test_command_line_snapshot_and_render(tmp_path: Path):
    proj_path = tmp_path / "song.vlp.json"
    with VoidLoopsProject(proj_path) as proj:
        proj.new_pattern("main")
        chain(proj, notes=((60, 0, PPQN), (67, PPQN, PPQN)))
        proj.save()
    snap = tmp_path / "s.json"
    wav = tmp_path / "s.wav"
    root = Path(__file__).resolve().parents[1]
    run = lambda *a: subprocess.run([sys.executable, "-m", "voidloops", *a], cwd=root,
                                    capture_output=True, text=True)
    r = run("snapshot", str(proj_path), "--patch", "main", "-o", str(snap))
    assert r.returncode == 0, r.stderr
    assert len(json.loads(snap.read_text())["voices"]) == 1
    r = run("render", str(proj_path), str(wav), "--patch", "main", "--loop")
    assert r.returncode == 0, r.stderr
    with wave.open(str(wav)) as w:
        assert w.getnframes() == SR                      # two beats at 120 BPM, one cycle


# ── the parity half: the native engine against the reference ──────────────────

needs_native = pytest.mark.skipif(not native.available(),
                                  reason="vls_audio is not built (cmake native/audio)")


def _native_left(snap: dict, tmp_path: Path, loop: bool = False) -> list[float]:
    wav = tmp_path / "native.wav"
    native.render_wav(snap, wav, loop=loop, sample_rate=SR)
    with wave.open(str(wav)) as w:
        raw = w.readframes(w.getnframes())
        ch = w.getnchannels()
    import struct
    ints = struct.unpack(f"<{len(raw) // 2}h", raw)
    return [ints[i] / 32767.0 for i in range(0, len(ints), ch)]


def _close(a: list[float], b: list[float], tol: float = 2e-4) -> float:
    assert abs(len(a) - len(b)) <= 1, f"lengths {len(a)} vs {len(b)}"
    n = min(len(a), len(b))
    worst = max(abs(a[i] - b[i]) for i in range(n))
    assert worst < tol, f"worst sample difference {worst:.2e}"
    return worst


@needs_native
def test_parity_the_starter_arpeggio(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, osc={"wave": "saw"},
              notes=((60, 0, PPQN), (64, PPQN, PPQN), (67, 2 * PPQN, PPQN), (72, 3 * PPQN, PPQN)))
        snap = compile_render(proj)
    _close(render_samples(snap), _native_left(snap, tmp_path))


@needs_native
def test_parity_envelope_filter_delay_reverb(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, osc={"wave": "square", "attack": 0.02, "decay": 0.1, "sustain": 0.6, "release": 0.25},
              effects=[{"type": "lowpass", "amount": 1200, "feedback": 0.5},
                       {"type": "delay", "amount": 0.2, "feedback": 0.5},
                       {"type": "reverb", "amount": 0.3},
                       {"type": "gain", "amount": 0.8}],
              notes=((57, 0, PPQN), (60, 2 * PPQN, PPQN // 2)))
        snap = compile_render(proj)
    _close(render_samples(snap), _native_left(snap, tmp_path), tol=5e-4)


@needs_native
def test_parity_loop_render(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("p")
        chain(proj, notes=((60, 0, PPQN // 2), (64, 3 * PPQN, PPQN // 2)),
              effects=[{"type": "delay", "amount": 0.3, "feedback": 0.3}],
              out={"gain": 1, "duration": 4 * PPQN})
        snap = compile_render(proj)
    # one fold (reference) vs one warm pass (engine) agree while tails die within a cycle
    _close(render_samples(snap, loop=True), _native_left(snap, tmp_path, loop=True), tol=2e-3)


@needs_native
def test_live_world_control_and_event_through_the_binding(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("bed")
        _, _, _, outn = chain(proj, notes=((48, 0, 8 * PPQN),), out={"gain": 1, "duration": 8 * PPQN})
        w = proj.add_node("world-in", name="world:height", default=0, smooth=0.01)
        proj.wire(w, outn, dst_port="p:gain")
        bed = compile_render(proj)
        proj.new_pattern("sfx")
        ev = proj.add_node("event-in", event="chime", pitch=84, length=24)
        o = proj.add_node("osc", wave="sine")
        out = proj.add_node("output", gain=1)
        proj.wire(ev, o)
        proj.wire(o, out)
        sfx = compile_render(proj)
    with native.NativeEngine(48000) as e:
        e("load", slot="bed", snapshot=bed)
        e("load", slot="sfx", snapshot=sfx)
        assert set(e("events")) == {"chime"}
        e("play")
        quiet = e.process(4800)
        assert max(abs(v) for v in quiet) < 1e-6, "height 0: the bed is silent"
        e.set_control(e.control_id("world:height"), 1.0)
        e.process(4800)
        loud = e.process(4800)
        assert max(abs(v) for v in loud) > 0.2, "height 1: the bed is heard"
        e("set", control="world:height", value=0)
        e.process(9600)
        e.send_event(e.event_id("chime"), 0.9)
        chime = e.process(4800)
        assert max(abs(v) for v in chime) > 0.2, "the world played the chime"


# ── the processor graph (2026-11-22): bus semantics and a sidechain, both ways ──

def _graph_snapshot(nodes, edges, voices, duration):
    return {"meta": {"ppqn": 96, "bpm": 120, "beats_per_bar": 4, "beat_unit": 4,
                     "duration_ticks": 0, "duration_s": duration},
            "voices": voices, "outputs": [],
            "graph": {"nodes": nodes, "edges": edges}}


def _v(gen, notes):
    return {"generator": gen, "kind": "osc", "content": {"wave": "sine"}, "sequencer": None,
            "clock": None, "sample": None, "effects": [], "route": [gen],
            "notes": [{"pitch": p, "velocity": 127, "start": 0, "length": 0,
                       "start_s": s, "length_s": ln} for p, s, ln in notes]}


def test_graph_a_limiter_after_a_mix_limits_the_sum():
    snap = _graph_snapshot(
        [{"id": "a", "kind": "osc", "params": {}}, {"id": "b", "kind": "osc", "params": {}},
         {"id": "m", "kind": "mix", "params": {}}, {"id": "lim", "kind": "limiter", "params": {"amount": 0.3}},
         {"id": "out", "kind": "output", "params": {}}],
        [{"from": "a", "to": "m"}, {"from": "b", "to": "m"}, {"from": "m", "to": "lim"},
         {"from": "lim", "to": "out"}],
        [_v("a", [(60, 0, 1)]), _v("b", [(67, 0, 1)])], 1.0)
    x = render_samples(snap)
    assert 0.29 < max(abs(s) for s in x) <= 0.3 + 1e-9, "the bus is limited once"


@needs_native
def test_parity_graph_bus_and_sidechain(tmp_path: Path):
    snap = _graph_snapshot(
        [{"id": "bed", "kind": "osc", "params": {}}, {"id": "vo", "kind": "osc", "params": {}},
         {"id": "m", "kind": "mix", "params": {"gain": 0.8}},
         {"id": "comp", "kind": "compressor",
          "params": {"threshold": -30, "ratio": 8, "attack": 0.005, "release": 0.1}},
         {"id": "lim", "kind": "limiter", "params": {"amount": 0.35}},
         {"id": "out", "kind": "output", "params": {}}],
        [{"from": "bed", "to": "m"}, {"from": "m", "to": "comp"}, {"from": "vo", "to": "comp", "port": "side"},
         {"from": "comp", "to": "lim"}, {"from": "lim", "to": "out"}],
        [_v("bed", [(48, 0, 2), (55, 0, 2)]), _v("vo", [(76, 1, 0.5)])], 2.0)
    ref = render_samples(snap)
    assert rms(ref, int(1.2 * SR), int(1.4 * SR)) < 0.5 * rms(ref, int(0.5 * SR), int(0.7 * SR)), "ducked"
    _close(ref, _native_left(snap, tmp_path), tol=5e-4)


def test_bus_in_compiles_to_an_input_node(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("room")
        b = proj.add_node("bus-in")
        rv = proj.add_node("effect", type="reverb", amount=1)
        out = proj.add_node("output", gain=1)
        proj.wire(b, rv)
        proj.wire(rv, out)
        snap = compile_render(proj)
    assert snap["voices"] == [], "a bus's entry is not a voice"
    kinds = {n["id"]: n["kind"] for n in snap["graph"]["nodes"]}
    assert kinds[b] == "input" and kinds[rv] == "reverb"
    assert {"from": b, "to": rv} in snap["graph"]["edges"]
    assert max([abs(s) for s in render_samples(snap)] or [0]) == 0.0, "offline nothing is sent"


@needs_native
def test_a_room_bus_from_the_model_rings_with_what_is_sent(tmp_path: Path):
    with VoidLoopsProject(tmp_path / "p.vlp.json") as proj:
        proj.new_pattern("room")
        b = proj.add_node("bus-in")
        rv = proj.add_node("effect", type="reverb", amount=1)
        out = proj.add_node("output", gain=1)
        proj.wire(b, rv)
        proj.wire(rv, out)
        room = compile_render(proj)
        proj.new_pattern("step")
        chain(proj, notes=((72, 0, PPQN // 4),), out={"gain": 1, "duration": 4 * PPQN})
        step = compile_render(proj)
    with native.NativeEngine(48000) as e:
        e("define", patch="room", snapshot=room)
        e("define", patch="step", snapshot=step)
        e("spawn", instance="room", patch="room", clock="free")
        e("spawn", instance="step", patch="step", clock="free")
        e("place", instance="step", gains=[0, 0, 0, 0])      # the dry step unplaced: only the room heard
        e("send", instance="step", bus="room", level=0.5)
        e.process(4800)
        x = e.process(9600)
        assert max(abs(v) for v in x) > 0.01, "the room rings with the step"


@needs_native
def test_theory_music_and_rules_through_the_c_abi():
    with native.NativeEngine(48000) as e:
        piece = e("theory.compose", mood="sad", bars=4, seed=3)
        assert piece["key"] == "A minor" and piece["mood"]["name"] == "sad"
        mel = piece["parts"]["melody"]
        assert mel and mel[-1]["name"].startswith("A"), "home on the tonic"
        chords = e("theory.progression", progression="I V vi IV", key="C")
        assert [c["names"] for c in chords][2] == ["A4", "C5", "E5"]
        assert {r["name"] for r in e("rules.defaults")} >= {"mood-music", "chime", "success", "failure"}
        e("rules.define", name="land-thud", on="event", event="land",
          do=[{"verb": "music.motif", "args": {"motif": "fall"}}])
        rules = {r["name"]: r for r in e("rules.list")}
        assert rules["land-thud"]["source"] == "client"
        e("event", name="land")                     # nobody's patch listens; the rule does
        assert {r["name"]: r for r in e("rules.list")}["land-thud"]["fired"] == 1
