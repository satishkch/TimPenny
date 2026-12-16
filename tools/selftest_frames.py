#!/usr/bin/env python3
"""Check the Python stream decoder against the real C encoder.

Compiles common/tp_frame.c with common/test/gen_frames.c using the host C
compiler, runs it, and parses the output with tp_stream.py.

    python3 tools/selftest_frames.py
"""

from __future__ import annotations

import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from tp_stream import FrameParser, Hit, Info, Marker, Sample, Stats, Text, Unwrapper  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent


def main() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        exe = pathlib.Path(tmp) / "gen_frames"
        subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", str(ROOT / "common/include"),
                        str(ROOT / "common/tp_frame.c"), str(ROOT / "common/test/gen_frames.c"),
                        "-o", str(exe)], check=True)
        raw = subprocess.run([str(exe)], check=True, capture_output=True).stdout

    # Feed in awkward chunk sizes to exercise frames split across reads.
    p = FrameParser()
    frames = []
    for i in range(0, len(raw), 7):
        frames += p.feed(raw[i:i + 7])

    infos = [f for f in frames if isinstance(f, Info)]
    samples = [f for f in frames if isinstance(f, Sample)]
    markers = [f for f in frames if isinstance(f, Marker)]
    stats = [f for f in frames if isinstance(f, Stats)]
    texts = [f.text for f in frames if isinstance(f, Text)]

    assert len(infos) == 1, infos
    i = infos[0]
    assert (i.name, i.fw, i.odr_hz, i.acc_lsb_per_g, i.gyr_lsb_per_dps, i.stick_id) == \
        ("TimPenny Penny", "0.4.0", 896.8, 2048, 16, 1), i
    assert len(samples) == 100, len(samples)
    for k, s in enumerate(samples):
        assert s.acc == (k, -2048, -k) and s.gyr == (16, k * 3, -32768), (k, s)
    unwrap = Unwrapper(24)
    ts = [unwrap(s.imu_ts) for s in samples]
    assert ts == list(range(ts[0], ts[0] + 100)), "24-bit counter unwrap failed"
    assert len(markers) == 1 and markers[0].value == 4321 and markers[0].kind == 1, markers
    assert len(stats) == 1 and stats[0].max_read_us == 555 and stats[0].dup_polls == 39 and stats[0].ts_glitches == 7, stats
    hits = [f for f in frames if isinstance(f, Hit)]
    assert hits == [Hit(3000000, 1, 99, 1234, 7654, -12.3, 45.6, -179.9, 65535)], hits
    assert any("ESP-ROM boot junk" in t for t in texts), texts
    assert "I (123) imu: hello" in texts, texts
    print(f"OK: {len(raw)} bytes -> {len(samples)} samples, {len(markers)} marker, "
          f"{len(stats)} stats, {len(texts)} text chunks, {p.crc_errors} crc errors")
    return 0


if __name__ == "__main__":
    sys.exit(main())
