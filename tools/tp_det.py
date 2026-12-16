"""Host build of the stick's hit detector (common/tp_hitdet.c) via ctypes.

The C file is compiled once into tools/.build/ (rebuilt when it changes), so
replaying a capture runs exactly the code the stick runs.
"""

from __future__ import annotations

import ctypes
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "common" / "tp_hitdet.c"
HDR = ROOT / "common" / "include" / "tp_hitdet.h"
LIB = ROOT / "tools" / ".build" / ("libtpdet.dylib" if sys.platform == "darwin" else "libtpdet.so")

EV_HIT, EV_CALIBRATED, EV_DAMP = 0x01, 0x02, 0x04
ANGLE_NAMES = ("roll", "pitch", "yaw")


class HitStruct(ctypes.Structure):       # tp_det_hit_t, packed
    _pack_ = 1
    _fields_ = [("t_us", ctypes.c_uint32), ("drum", ctypes.c_uint8), ("velocity", ctypes.c_uint8),
                ("swing_dps", ctypes.c_uint16), ("impact_mg", ctypes.c_uint16),
                ("roll_ddeg", ctypes.c_int16), ("pitch_ddeg", ctypes.c_int16),
                ("yaw_ddeg", ctypes.c_int16), ("since_last_ms", ctypes.c_uint16)]


def _load() -> ctypes.CDLL:
    newest = max(SRC.stat().st_mtime, HDR.stat().st_mtime)
    if not LIB.exists() or LIB.stat().st_mtime < newest:
        LIB.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["cc", "-O2", "-shared", "-fPIC", "-I", str(HDR.parent), str(SRC),
                        "-o", str(LIB), "-lm"], check=True)
    lib = ctypes.CDLL(str(LIB))
    lib.tp_det_sizeof.restype = ctypes.c_size_t
    lib.tp_det_cfg_name.restype = ctypes.c_char_p
    lib.tp_det_cfg_name.argtypes = [ctypes.c_int]
    lib.tp_det_cfg_set.restype = ctypes.c_bool
    lib.tp_det_cfg_set.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
    lib.tp_det_cfg_get.restype = ctypes.c_bool
    lib.tp_det_cfg_get.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
    lib.tp_det_init.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_float, ctypes.c_float,
                                ctypes.c_float]
    lib.tp_det_feed.restype = ctypes.c_int
    lib.tp_det_feed.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int16),
                                ctypes.POINTER(ctypes.c_int16), ctypes.c_uint32, ctypes.POINTER(HitStruct)]
    lib.tp_det_angles.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_float)]
    lib.tp_det_up.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_float)]
    return lib


_lib = _load()


def config_names() -> list[str]:
    names, i = [], 0
    while (n := _lib.tp_det_cfg_name(i)) is not None:
        names.append(n.decode())
        i += 1
    return names


class Detector:
    def __init__(self, odr_hz: float, settings: dict[str, int] | None = None,
                 acc_lsb_per_g: float = 2048, gyr_lsb_per_dps: float = 16) -> None:
        self._cfg = (ctypes.c_int * 64)()
        _lib.tp_det_cfg_default(self._cfg)
        for k, v in (settings or {}).items():
            if not _lib.tp_det_cfg_set(self._cfg, k.encode(), int(v)):
                raise ValueError(f"bad detector setting {k}={v} (names: {', '.join(config_names())})")
        self._state = ctypes.create_string_buffer(_lib.tp_det_sizeof())
        _lib.tp_det_init(self._state, self._cfg, odr_hz, acc_lsb_per_g, gyr_lsb_per_dps)
        self._acc = (ctypes.c_int16 * 3)()
        self._gyr = (ctypes.c_int16 * 3)()
        self._hit = HitStruct()
        self._ang = (ctypes.c_float * 3)()

    def config(self) -> dict[str, int]:
        out = {}
        v = ctypes.c_int()
        for n in config_names():
            _lib.tp_det_cfg_get(self._cfg, n.encode(), ctypes.byref(v))
            out[n] = v.value
        return out

    def feed(self, acc_raw, gyr_raw, t_us: int):
        """Returns (event bits, hit dict or None). A damp gives {"damp": True, "t_us", "drum"}."""
        self._acc[:] = acc_raw
        self._gyr[:] = gyr_raw
        ev = _lib.tp_det_feed(self._state, self._acc, self._gyr, t_us & 0xFFFFFFFF, ctypes.byref(self._hit))
        h = self._hit
        if ev & EV_DAMP:
            return ev, {"damp": True, "t_us": h.t_us, "drum": h.drum}
        if not ev & EV_HIT:
            return ev, None
        return ev, {"t_us": h.t_us, "drum": h.drum, "velocity": h.velocity, "swing_dps": h.swing_dps,
                    "impact_mg": h.impact_mg, "roll_deg": h.roll_ddeg / 10, "pitch_deg": h.pitch_ddeg / 10,
                    "yaw_deg": h.yaw_ddeg / 10, "since_last_ms": h.since_last_ms}

    def up(self) -> tuple[float, float, float]:
        _lib.tp_det_up(self._state, self._ang)
        return tuple(self._ang)

    def angles(self) -> tuple[float, float, float]:
        _lib.tp_det_angles(self._state, self._ang)
        return tuple(self._ang)
