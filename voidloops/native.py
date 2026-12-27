"""
voidloops/native.py — the native audio library (vls_audio), from Python.

VLS is the family's audio library first (the author, 2026-11-22); this is how
Python reaches it: ctypes over the C ABI (`native/audio/include/vls/vls.h`),
the family's binding shape (Void Core, Void Jelly). The same verb table the
`vls` command line, the studio and a game use:

    from voidloops.native import NativeEngine
    with NativeEngine() as e:
        e("load", slot="music", snapshot=compile_render(proj))
        e("open")                  # the best device on this machine
        e("play")
        e("set", control="world:speed", value=0.8)
        e("event", name="land", velocity=0.7, pan=-0.2)

The library is found at $VLS_AUDIO_LIB, else beside a native build in this
checkout (`native/audio/build/bin`, `native/build/bin`). `available()` says
whether it was found, so callers (and the tests) can degrade honestly.
"""
from __future__ import annotations

import ctypes
import json
import os
from pathlib import Path
from typing import Any, Optional

_ROOT = Path(__file__).resolve().parents[1]
_NAMES = ["vls_audio.dll"] if os.name == "nt" else ["vls_audio.so", "libvls_audio.so", "vls_audio.dylib"]


class NativeError(RuntimeError):
    """A verb answered ok == false; the message is the library's sentence."""


def find_library() -> Optional[Path]:
    env = os.environ.get("VLS_AUDIO_LIB")
    if env and Path(env).is_file():
        return Path(env)
    for d in (_ROOT / "native" / "audio" / "build" / "bin", _ROOT / "native" / "build" / "bin"):
        for n in _NAMES:
            if (d / n).is_file():
                return d / n
    return None


_lib = None


def _load():
    global _lib
    if _lib is not None:
        return _lib
    path = find_library()
    if path is None:
        raise NativeError("vls_audio is not built: build native/audio (cmake) or set VLS_AUDIO_LIB")
    lib = ctypes.CDLL(str(path))
    lib.vls_engine_new.restype = ctypes.c_void_p
    lib.vls_engine_new.argtypes = [ctypes.c_char_p]
    lib.vls_engine_free.argtypes = [ctypes.c_void_p]
    lib.vls_dispatch.restype = ctypes.c_void_p
    lib.vls_dispatch.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    lib.vls_result_json.restype = ctypes.c_char_p
    lib.vls_result_json.argtypes = [ctypes.c_void_p]
    lib.vls_result_free.argtypes = [ctypes.c_void_p]
    lib.vls_control_id.restype = ctypes.c_int
    lib.vls_control_id.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    lib.vls_set_control.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_float]
    lib.vls_event_id.restype = ctypes.c_int
    lib.vls_event_id.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    lib.vls_send_event.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_float,
                                   ctypes.c_float, ctypes.c_float]
    lib.vls_process.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_float), ctypes.c_int]
    lib.vls_channels.restype = ctypes.c_int
    lib.vls_channels.argtypes = [ctypes.c_void_p]
    lib.vls_version.restype = ctypes.c_char_p
    _lib = lib
    return lib


def available() -> bool:
    try:
        _load()
        return True
    except (NativeError, OSError):
        return False


class NativeEngine:
    """One native session: an engine, its device, the verb table."""

    def __init__(self, sample_rate: int = 48000, channels: int = 2):
        self._lib = _load()
        self._e = self._lib.vls_engine_new(json.dumps({"sample_rate": sample_rate,
                                                       "channels": channels}).encode())
        if not self._e:
            raise NativeError("vls_engine_new failed (out of memory)")
        self.warnings: list[str] = []

    def __call__(self, verb: str, **args: Any) -> Any:
        """Dispatch one verb; returns its `data`, raises NativeError when not ok.
        Warnings (a silent VST, a missing sample) collect in `self.warnings`."""
        r = self._lib.vls_dispatch(self._e, verb.encode(), json.dumps(args).encode())
        try:
            env = json.loads(self._lib.vls_result_json(r).decode())
        finally:
            self._lib.vls_result_free(r)
        self.warnings.extend(env.get("warnings") or [])
        if not env.get("ok"):
            raise NativeError(f"{verb}: {env.get('error')}")
        return env.get("data")

    # the hot path, by id
    def control_id(self, name: str) -> int:
        return self._lib.vls_control_id(self._e, name.encode())

    def set_control(self, cid: int, value: float) -> None:
        self._lib.vls_set_control(self._e, cid, value)

    def event_id(self, name: str) -> int:
        return self._lib.vls_event_id(self._e, name.encode())

    def send_event(self, eid: int, velocity: float = -1, pitch: float = 0, pan: float = 0) -> None:
        self._lib.vls_send_event(self._e, eid, velocity, pitch, pan)

    def process(self, frames: int) -> list[float]:
        """Pull `frames` interleaved frames of `channels()` channels (a host that owns its device)."""
        buf = (ctypes.c_float * (self.channels() * frames))()
        self._lib.vls_process(self._e, buf, frames)
        return list(buf)

    def channels(self) -> int:
        return self._lib.vls_channels(self._e)

    def close(self) -> None:
        if self._e:
            self._lib.vls_engine_free(self._e)
            self._e = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


def render_wav(snapshot: dict, path: str | Path, *, loop: bool = False, seconds: float = 0,
               sample_rate: int = 44100) -> dict:
    """snapshot → WAV through the native engine (stereo, 16-bit)."""
    with NativeEngine(sample_rate) as e:
        e("load", slot="main", snapshot=snapshot)
        return e("render", path=str(path), loop=loop, seconds=seconds, sample_rate=sample_rate)


def version() -> str:
    return _load().vls_version().decode()
