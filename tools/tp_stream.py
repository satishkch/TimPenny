"""Decoder for the TimPenny stick's binary log stream.

Mirrors common/include/tp_frame.h; keep the two in sync.

    0xA5 0x5A | type:u8 | len:u8 | payload | crc16 (CCITT-FALSE, LE)
"""

from __future__ import annotations

import binascii
import glob
import struct
from dataclasses import dataclass

SYNC = b"\xA5\x5A"
OVERHEAD = 6

T_SAMPLE, T_MARKER, T_TEXT, T_INFO, T_STATS, T_HIT = 1, 2, 3, 4, 5, 6
MARK_HIT, MARK_BUTTON, MARK_DAMP = 1, 2, 3
MARK_NAMES = {MARK_HIT: "hit", MARK_BUTTON: "button", MARK_DAMP: "damp"}

_SAMPLE = struct.Struct("<II3h3h")
_MARKER = struct.Struct("<IBBH")
_INFO = struct.Struct("<BBHHHHHH16s8s")
_STATS = struct.Struct("<IIIIIIHH")
_HIT = struct.Struct("<IBBHHhhhH")      # tp_det_hit_t (common/include/tp_hitdet.h)
_FIXED_LEN = {T_SAMPLE: _SAMPLE.size, T_MARKER: _MARKER.size,
              T_INFO: _INFO.size, T_STATS: _STATS.size, T_HIT: _HIT.size}


@dataclass
class Sample:
    t_us: int
    imu_ts: int
    acc: tuple[int, int, int]
    gyr: tuple[int, int, int]


@dataclass
class Marker:
    t_us: int
    kind: int
    value: int


@dataclass
class Info:
    proto_version: int
    stick_id: int
    odr_hz: float
    acc_lsb_per_g: int
    gyr_lsb_per_dps: int
    poll_us: int
    hit_thr_mg: int
    refractory_ms: int
    name: str
    fw: str


@dataclass
class Stats:
    t_us: int
    samples: int
    dup_polls: int
    gaps: int
    i2c_errors: int
    stream_drops: int
    max_read_us: int
    ts_glitches: int


@dataclass
class Hit:
    t_us: int
    drum: int
    velocity: int
    swing_dps: int
    impact_mg: int
    roll_deg: float
    pitch_deg: float
    yaw_deg: float
    since_last_ms: int


@dataclass
class Text:
    text: str


def _cstr(b: bytes) -> str:
    return b.split(b"\0", 1)[0].decode("utf-8", "replace")


def decode(ftype: int, p: bytes):
    if ftype == T_SAMPLE:
        t, ts, ax, ay, az, gx, gy, gz = _SAMPLE.unpack(p)
        return Sample(t, ts, (ax, ay, az), (gx, gy, gz))
    if ftype == T_MARKER:
        t, kind, _, value = _MARKER.unpack(p)
        return Marker(t, kind, value)
    if ftype == T_INFO:
        v, sid, odr, acc, gyr, poll, thr, refr, name, fw = _INFO.unpack(p)
        return Info(v, sid, odr / 10.0, acc, gyr, poll, thr, refr, _cstr(name), _cstr(fw))
    if ftype == T_STATS:
        return Stats(*_STATS.unpack(p))
    if ftype == T_HIT:
        t, drum, vel, swing, impact, roll, pitch, yaw, since = _HIT.unpack(p)
        return Hit(t, drum, vel, swing, impact, roll / 10, pitch / 10, yaw / 10, since)
    if ftype == T_TEXT:
        return Text(p.decode("utf-8", "replace"))
    return None


class FrameParser:
    """Incremental parser. feed() returns decoded frames; bytes outside frames
    (boot ROM output, a reset mid-stream) are returned as Text so nothing is
    silently lost. Bad CRCs are counted and skipped by resyncing."""

    def __init__(self) -> None:
        self.buf = bytearray()
        self.crc_errors = 0
        self._junkbuf = bytearray()

    def feed(self, data: bytes) -> list:
        self.buf += data
        out = []
        while True:
            i = self.buf.find(SYNC)
            if i < 0:
                # keep a trailing 0xA5 in case the next read starts with 0x5A
                keep = 1 if self.buf.endswith(SYNC[:1]) else 0
                junk = bytes(self.buf[: len(self.buf) - keep])
                del self.buf[: len(self.buf) - keep]
                self._junk(junk, out)
                return out
            if i:
                self._junk(bytes(self.buf[:i]), out)
                del self.buf[:i]
            if len(self.buf) < 4:
                return out
            ftype, n = self.buf[2], self.buf[3]
            expected = _FIXED_LEN.get(ftype)
            if (expected is not None and n != expected) or ftype not in (*_FIXED_LEN, T_TEXT):
                del self.buf[:1]          # not a real frame start
                continue
            if len(self.buf) < n + OVERHEAD:
                return out
            body = bytes(self.buf[2:4 + n])
            crc = self.buf[4 + n] | (self.buf[5 + n] << 8)
            if binascii.crc_hqx(body, 0xFFFF) != crc:
                self.crc_errors += 1
                del self.buf[:1]
                continue
            self._flush_junk(out)
            out.append(decode(ftype, body[2:]))
            del self.buf[: n + OVERHEAD]

    def _junk(self, b: bytes, out: list) -> None:
        # Collect stray bytes into whole lines before reporting them.
        self._junkbuf += b
        while (nl := self._junkbuf.find(b"\n")) >= 0:
            self._emit(bytes(self._junkbuf[:nl]), out)
            del self._junkbuf[: nl + 1]

    def _flush_junk(self, out: list) -> None:
        if self._junkbuf:
            self._emit(bytes(self._junkbuf), out)
            self._junkbuf.clear()

    @staticmethod
    def _emit(b: bytes, out: list) -> None:
        text = b.decode("utf-8", "replace").strip()
        if text:
            out.append(Text(text))


class Unwrapper:
    """Turns a wrapping unsigned counter into a monotonic one."""

    def __init__(self, bits: int) -> None:
        self.mod = 1 << bits
        self.last = None
        self.offset = 0

    def __call__(self, v: int) -> int:
        if self.last is not None and v < self.last and self.last - v > self.mod // 2:
            self.offset += self.mod
        self.last = v
        return v + self.offset


def find_port() -> str:
    """A stick's USB-Serial-JTAG port (303A:1001). The Hub's port is never picked."""
    from serial.tools import list_ports
    found = list(list_ports.comports())
    ports = sorted(p.device for p in found if (p.vid, p.pid) == (0x303A, 0x1001))
    if not ports:
        hub = [p.device for p in found if p.vid == 0x303A and (p.product or "").startswith("TimPenny")]
        other = sorted(set(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*")) - set(hub))
        msg = ("No stick on USB. Captures need the stick plugged in with its USB cable "
               "(raw motion data only goes over USB; the radio only carries hits).")
        if hub:
            msg += f" Found the Hub at {hub[0]}, which isn't a stick."
        if other:
            msg += f" Other ports: {', '.join(other)} (pass --port if one is a stick)."
        raise SystemExit(msg)
    if len(ports) > 1:
        print(f"Several sticks found, using {ports[0]} (pass --port for another): {', '.join(ports)}")
    return ports[0]
