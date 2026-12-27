"""
`python -m voidloops` — a tiny live demo of the project skeleton (build-order step 0).

Not the real CLI yet (that arrives with the model, step 1). This just proves the
foundation is wired: open a project, run a few dispatcher commands through the superset,
and round-trip the state through disk.
"""
from __future__ import annotations

import sys
import tempfile
from pathlib import Path

from voidloops import VoidLoopsProject, pitch_name


USAGE = """usage:
  python -m voidloops snapshot <project.vlp.json> [--patch NAME] [-o out.json]
      the compiled render snapshot (the realtime-boundary artifact) as JSON; sample
      references resolved to absolute paths so any engine can open it
  python -m voidloops render <project.vlp.json> <out.wav> [--patch NAME] [--loop]
                     [--engine python|native] [--rate HZ] [--seconds N]
      offline; --loop makes one seamless cycle (tails wrapped onto the start)
  python -m voidloops play <project.vlp.json> [--patch NAME] [--seconds N]
      live, through the native engine and this machine's output device
  python -m voidloops --ui | --play | (no arguments: the demo)"""


def _arg(args: list[str], flag: str, default=None):
    if flag in args:
        i = args.index(flag)
        if i + 1 < len(args):
            v = args[i + 1]
            del args[i:i + 2]
            return v
    return default


def _flag(args: list[str], flag: str) -> bool:
    if flag in args:
        args.remove(flag)
        return True
    return False


def _snapshot(project: str, patch) -> dict:
    """Compile a project's patch, with sample refs resolved for a foreign engine."""
    from voidloops import compile_render, library
    with VoidLoopsProject(project) as proj:
        snap = compile_render(proj, patch)
    for v in snap["voices"]:
        smp = v.get("sample") or {}
        path = smp.get("path")
        if path and not Path(path).exists():
            try:
                smp["path"] = str(library.resolve(str(path)))
            except (KeyError, ValueError, FileNotFoundError):
                pass                           # left as written; the engine says it's missing
    return snap


def cli(argv: list[str]) -> int:
    """The subcommands (the character studio's ask 4, 2026-11-21: render without importing
    the package's internals). Returns a process exit code."""
    import json
    args = list(argv)
    cmd = args.pop(0)
    patch = _arg(args, "--patch")
    if cmd == "snapshot":
        out = _arg(args, "-o")
        if not args:
            print(USAGE)
            return 2
        text = json.dumps(_snapshot(args[0], patch), indent=1)
        if out:
            Path(out).write_text(text, encoding="utf-8")
            print(f"snapshot -> {out}")
        else:
            print(text)
        return 0
    if cmd == "render":
        engine = _arg(args, "--engine", "python")
        rate = int(_arg(args, "--rate", "44100"))
        seconds = float(_arg(args, "--seconds", "0"))
        loop = _flag(args, "--loop")
        if len(args) < 2:
            print(USAGE)
            return 2
        snap = _snapshot(args[0], patch)
        if engine == "native":
            from voidloops import native
            data = native.render_wav(snap, args[1], loop=loop, seconds=seconds, sample_rate=rate)
            print(f"rendered (native) -> {data['path']}  {data['seconds']:.2f} s  peak {data['peak']:.3f}")
        else:
            from voidloops.backend import render_samples, write_wav
            samples = render_samples(snap, sample_rate=rate, loop=loop)
            if seconds:
                samples = samples[:int(seconds * rate)]
            write_wav(samples, args[1], sample_rate=rate)
            print(f"rendered (python) -> {args[1]}  {len(samples) / rate:.2f} s")
        return 0
    if cmd == "play":
        import time
        from voidloops import native
        seconds = float(_arg(args, "--seconds", "8"))
        if not args:
            print(USAGE)
            return 2
        with native.NativeEngine() as e:
            e("load", slot="main", snapshot=_snapshot(args[0], patch))
            dev = e("open")
            print(f"playing on {dev['backend']}: {dev['name']} @ {dev['sample_rate']} Hz")
            for w in e.warnings:
                print(f"  note: {w}")
            e("play")
            time.sleep(seconds)
            e("stop")
            time.sleep(0.3)
        return 0
    print(USAGE)
    return 2


def main() -> None:
    if len(sys.argv) > 1 and sys.argv[1] in ("snapshot", "render", "play", "help", "-h", "--help"):
        sys.exit(cli(sys.argv[1:]))
    with VoidLoopsProject() as proj:
        m = proj.meta
        print(f"Void Loops Studio (step 1) - on Void Core {proj.version}")
        print(f"project: {m.ppqn} PPQN, {m.bpm:g} BPM, {m.beats_per_bar}/{m.beat_unit}\n")

        # build a one-bar C-major arpeggio: four quarter notes, lead track
        proj.new_pattern("c-major-arp")
        for i, note in enumerate(["C4", "E4", "G4", "C5"]):
            proj.add_note(note, start=i * m.ppqn, length=m.ppqn, velocity=90, track="lead")

        print("pattern 'c-major-arp':")
        for n in proj.notes():
            beat = n["start"] / m.ppqn
            secs = n["start"] / m.ppqn * 60 / m.bpm
            print(f"  {n['name']:>3}  {pitch_name(n['pitch']):<3} "
                  f"start={n['start']:>3}t (beat {beat:g}, {secs:.2f}s)  "
                  f"len={n['length']}t  vel={n['velocity']}")

        # build the first-sound topology as a node graph: clock → sequencer → osc → output,
        # with the melody held INSIDE the sequencer node (step 2)
        proj.new_pattern("first-sound")
        clk = proj.add_node("clock", rate=m.ppqn)
        seq = proj.add_node("sequencer", length=4 * m.ppqn)
        osc = proj.add_node("osc", wave="saw", tuning=0)
        outn = proj.add_node("output", gain=1)
        proj.wire(clk, seq)          # clock  → sequencer   (clock)
        proj.wire(seq, osc)          # events → oscillator  (events)
        proj.wire(osc, outn)         # audio  → output      (audio)
        for i, note in enumerate(["C4", "E4", "G4", "C5"]):
            proj.add_note(note, start=i * m.ppqn, length=m.ppqn, velocity=90, node=seq)

        print("\npatch 'first-sound' (node graph):")
        for n in proj.nodes():
            print(f"  {n['name']:<10} {n['kind']:<9} {n['content']}")
        for w in proj.wires():
            print(f"  {w['from']}.{w['src_port']} --{w['signal']}--> "
                  f"{w['to']}.{w['dst_port']}")
        held = [pitch_name(n["pitch"]) for n in proj.notes(node=seq)]
        print(f"  {seq} holds: {held}")

        v = proj.cmd("validate")
        print(f"\nvalidate: {'ok' if v['ok'] else 'FAIL'} - {'; '.join(v['lines'])}")

        # FIRST SOUND (step 4): compile → render mantle → snapshot → WAV, across the seam
        proj.attach_trivial_backend()
        wav = Path(tempfile.gettempdir()) / "voidloops-first-sound.wav"
        res = proj.cmd(f"deploy {wav}")
        print(f"deploy:   {'ok' if res['ok'] else 'FAIL'} - {res['data']}")
        print("          (run `python -m voidloops --play` to hear it)")

        out = Path(tempfile.gettempdir()) / "voidloops-demo.vlp.json"
        proj.save(out)
        print(f"saved -> {out}")

    # reopen from disk and confirm the pattern survived the round-trip
    with VoidLoopsProject(out) as reopened:
        reopened.cmd("use c-major-arp")
        pitches = [pitch_name(n["pitch"]) for n in reopened.notes()]
        print(f"reopened -> {pitches}")

    if "--play" in sys.argv:
        from voidloops.backend import play_wav
        print("playing...")
        play_wav(Path(tempfile.gettempdir()) / "voidloops-first-sound.wav")

    if "--ui" in sys.argv:
        ui()


def ui() -> None:
    """Open the editor on the user's own project (the desktop icon's path):
    ~/Documents/VoidLoopsProjects/default.vlp.json, created with a starter patch
    the first time."""
    from voidloops.ui import serve

    home = Path.home() / "Documents" / "VoidLoopsProjects"
    path = home / "default.vlp.json"
    fresh = not path.exists()
    with VoidLoopsProject(path) as proj:
        if fresh:
            m = proj.meta
            proj.new_pattern("main")
            clk = proj.add_node("clock", rate=m.ppqn)
            seq = proj.add_node("sequence", length=4 * m.ppqn)
            osc = proj.add_node("osc", wave="saw", tuning=0)
            outn = proj.add_node("output", gain=1)
            proj.wire(clk, seq, dst_port="clk")   # sequence also has an `arr` inlet
            proj.wire(seq, osc)
            proj.wire(osc, outn)
            for i, note in enumerate(["C4", "E4", "G4", "C5"]):
                proj.add_note(note, start=i * m.ppqn, length=m.ppqn,
                              velocity=90, node=seq)
            proj.save()
            print(f"created starter project: {path}")
        else:
            proj.cmd("use main")
        proj.attach_trivial_backend()
        proj.echo = True          # every editor click shows as CLI in this terminal

        # persist on exit too — the icon's project survives the session
        try:
            serve(proj)
        finally:
            proj.save()
            print(f"saved: {path}")


if __name__ == "__main__":
    if "--ui" in sys.argv and len(sys.argv) == 2:
        ui()                      # icon path: straight to the editor, no demo
    else:
        main()
