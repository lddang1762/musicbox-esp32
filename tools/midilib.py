"""Shared MIDI file reading/writing and timing for the tools/ scripts.

Standard library only. Not a full MIDI library: just enough to read a
Standard MIDI File, edit its events, and write it back out.
"""

import bisect
import math
import os
import re
import struct
from collections import defaultdict
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

DATA_LEN = {0x80: 2, 0x90: 2, 0xA0: 2, 0xB0: 2, 0xC0: 1, 0xD0: 1, 0xE0: 2}
SKETCH_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

# Kept in sync with config.h; used only if config.h can't be read.
FALLBACK_NOTE_MIDI = [
    53, 55, 60, 62, 64, 65, 67, 69, 70, 71,
    72, 73, 74, 75, 76, 77, 78, 79, 80, 81,
    82, 83, 84, 85, 86, 87, 88, 89, 91, 93,
]
DRUM_CHANNEL = 9  # MIDI channel 10, skipped by the firmware

Event = Tuple[int, int, bytes]  # (absolute tick, status, payload); meta payload = type byte + data


class MidiError(Exception):
    pass


# ---------------------------------------------------------------- config.h

@dataclass
class BoxConfig:
    """The firmware settings the scripts mirror. Defaults match config.h at the
    time of writing; load_config() reads the real values."""
    notes: List[int]
    source: str
    servo_offset: int = -50
    auto_speed: bool = True
    slowest: int = -30
    fastest: int = -60
    deg_per_sec: float = 400.0
    deadband: int = 8
    prime_deg: float = 180.0
    headroom_ms: int = 50
    min_repeat_ms: int = 30

    # Same model as servo.h (driveDegPerSec / driveHalfTurnMs / driveMagForMs).
    def deg_per_sec_at(self, mag: int) -> float:
        return self.deg_per_sec * (mag - self.deadband) / (abs(self.servo_offset) - self.deadband)

    def half_turn_ms(self, mag: int) -> int:
        return math.ceil(self.prime_deg * 1000.0 / self.deg_per_sec_at(mag))

    def mag_for_ms(self, ms: float) -> int:
        need = self.prime_deg * 1000.0 / ms
        return math.ceil(self.deadband + (abs(self.servo_offset) - self.deadband) * need / self.deg_per_sec)


CONFIG_DEFINES = {
    "SERVO_OFFSET": "servo_offset", "DRIVE_AUTO_SPEED": "auto_speed",
    "DRIVE_OFFSET_SLOWEST": "slowest", "DRIVE_OFFSET_FASTEST": "fastest",
    "DRIVE_DEG_PER_SEC": "deg_per_sec", "DRIVE_DEADBAND": "deadband",
    "DRIVE_PRIME_DEG": "prime_deg", "DRIVE_HEADROOM_MS": "headroom_ms",
    "DRIVE_MIN_REPEAT_MS": "min_repeat_ms",
}


def load_config(path: str) -> BoxConfig:
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return BoxConfig(FALLBACK_NOTE_MIDI, "built-in defaults (config.h not found)")

    m = re.search(r"NOTE_MIDI\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}", text)
    notes = [int(x) for x in re.findall(r"\d+", m.group(1))] if m else []
    if notes:
        cfg = BoxConfig(notes, os.path.relpath(path))
    else:
        cfg = BoxConfig(FALLBACK_NOTE_MIDI, "built-in table (NOTE_MIDI not found in config.h)")

    defines = dict(re.findall(r"^\s*#define\s+(\w+)\s+(-?\d+(?:\.\d+)?)f?", text, re.M))
    for name, field in CONFIG_DEFINES.items():
        if name in defines:
            kind = type(getattr(cfg, field))
            value = float(defines[name])
            setattr(cfg, field, bool(value) if kind is bool else kind(value))
    return cfg


# ---------------------------------------------------------------- MIDI I/O

def read_var(data: bytes, pos: int) -> Tuple[int, int]:
    value = 0
    for _ in range(4):
        if pos >= len(data):
            raise MidiError("truncated variable-length value")
        b = data[pos]
        pos += 1
        value = (value << 7) | (b & 0x7F)
        if not b & 0x80:
            return value, pos
    raise MidiError("variable-length value longer than 4 bytes")


def write_var(value: int) -> bytes:
    out = [value & 0x7F]
    value >>= 7
    while value:
        out.append((value & 0x7F) | 0x80)
        value >>= 7
    return bytes(reversed(out))


def take(data: bytes, pos: int, n: int) -> Tuple[bytes, int]:
    if pos + n > len(data):
        raise MidiError("truncated event")
    return data[pos:pos + n], pos + n


def parse_track(data: bytes) -> List[Event]:
    events: List[Event] = []
    pos = tick = 0
    running: Optional[int] = None

    while pos < len(data):
        delta, pos = read_var(data, pos)
        tick += delta
        if pos >= len(data):
            raise MidiError("truncated event")

        if data[pos] < 0x80:  # running status
            if running is None:
                raise MidiError("data byte with no running status")
            status = running
        else:
            status = data[pos]
            pos += 1

        if status == 0xFF:
            mtype, pos = take(data, pos, 1)
            length, pos = read_var(data, pos)
            body, pos = take(data, pos, length)
            events.append((tick, 0xFF, mtype + body))
            if mtype[0] == 0x2F:
                break
        elif status in (0xF0, 0xF7):
            length, pos = read_var(data, pos)
            body, pos = take(data, pos, length)
            events.append((tick, status, body))
        elif status > 0xF0:
            raise MidiError(f"unexpected status byte 0x{status:02X}")
        else:
            running = status
            body, pos = take(data, pos, DATA_LEN[status & 0xF0])
            events.append((tick, status, body))

    return events


def read_midi(path: str) -> Tuple[int, int, List[List[Event]]]:
    with open(path, "rb") as f:
        data = f.read()

    if data[:4] != b"MThd" or len(data) < 14:
        raise MidiError("not a MIDI file (no MThd header)")
    hlen, fmt, _ntrk, division = struct.unpack(">IHHH", data[4:14])
    if division & 0x8000:
        raise MidiError("SMPTE time division isn't supported (the box doesn't play it either)")
    if division == 0:
        raise MidiError("invalid time division 0")

    tracks = []
    pos = 8 + hlen
    while pos + 8 <= len(data):
        cid = data[pos:pos + 4]
        (clen,) = struct.unpack(">I", data[pos + 4:pos + 8])
        body = data[pos + 8:pos + 8 + clen]
        pos += 8 + clen
        if cid == b"MTrk":
            tracks.append(parse_track(body))
    if not tracks:
        raise MidiError("no tracks")
    return fmt, division, tracks


def write_midi(path: str, fmt: int, division: int, tracks: List[List[Event]]) -> None:
    out = bytearray(b"MThd" + struct.pack(">IHHH", 6, fmt, len(tracks), division))
    for events in tracks:
        body = bytearray()
        last = 0
        ended = False
        for tick, status, payload in events:
            body += write_var(tick - last)
            last = tick
            if status == 0xFF:
                body += bytes([0xFF, payload[0]]) + write_var(len(payload) - 1) + payload[1:]
                if payload[0] == 0x2F:
                    ended = True
                    break
            elif status in (0xF0, 0xF7):
                body += bytes([status]) + write_var(len(payload)) + payload
            else:
                body += bytes([status]) + payload
        if not ended:
            body += write_var(0) + b"\xFF\x2F\x00"
        out += b"MTrk" + struct.pack(">I", len(body)) + body
    with open(path, "wb") as f:
        f.write(out)


# ---------------------------------------------------------------- timing

class TimeMap:
    """Ticks -> seconds (file tempo) and ticks -> bar/beat (time signatures)."""

    def __init__(self, tracks: List[List[Event]], tpq: int):
        self.tpq = tpq
        metas = [(t, p) for tr in tracks for (t, s, p) in tr if s == 0xFF]

        self.t_ticks, self.t_us, self.t_base = [0], [500000], [0.0]  # default 120 BPM
        for tick, p in sorted((t, p) for t, p in metas if p[0] == 0x51 and len(p) == 4):
            us = int.from_bytes(p[1:4], "big")
            if us <= 0:
                continue
            if tick == self.t_ticks[-1]:
                self.t_us[-1] = us
                continue
            self.t_base.append(self.seconds(tick))
            self.t_ticks.append(tick)
            self.t_us.append(us)

        # (tick, numerator, denominator, bar index at tick)
        self.sigs = [(0, 4, 4, 0)]
        for tick, p in sorted((t, p) for t, p in metas if p[0] == 0x58 and len(p) >= 3):
            num, den = p[1], 2 ** p[2]
            if num == 0:
                continue
            t0, n0, d0, b0 = self.sigs[-1]
            if tick == t0:
                self.sigs[-1] = (t0, num, den, b0)
                continue
            bars = (tick - t0) / (tpq * 4 / d0 * n0)
            self.sigs.append((tick, num, den, b0 + math.ceil(bars - 1e-9)))
        self.sig_ticks = [s[0] for s in self.sigs]

    def seconds(self, tick: int) -> float:
        i = bisect.bisect_right(self.t_ticks, tick) - 1
        return self.t_base[i] + (tick - self.t_ticks[i]) * self.t_us[i] / self.tpq / 1e6

    def bpm(self, tick: int = 0) -> float:
        return 60e6 / self.t_us[bisect.bisect_right(self.t_ticks, tick) - 1]

    def position(self, tick: int) -> str:
        t0, num, den, b0 = self.sigs[bisect.bisect_right(self.sig_ticks, tick) - 1]
        beat_ticks = self.tpq * 4 / den
        bar_ticks = beat_ticks * num
        bars = int((tick - t0) // bar_ticks)
        beat = (tick - t0 - bars * bar_ticks) / beat_ticks + 1
        beat_s = f"{beat:.2f}".rstrip("0").rstrip(".")
        secs = self.seconds(tick)
        return f"bar {b0 + bars + 1} beat {beat_s} ({int(secs // 60)}:{secs % 60:06.3f})"


def last_tick(tracks: List[List[Event]]) -> int:
    """Tick of the last channel event (where the music ends)."""
    return max((t for tr in tracks for (t, s, _p) in tr if s < 0xF0), default=0)


def fmt_secs(secs: float) -> str:
    return f"{int(secs // 60)}:{secs % 60:04.1f}"


# ---------------------------------------------------------------- box playback

@dataclass
class BoxPlan:
    gap_ms: int        # closest same-note repeat at the written tempo, 0 = none
    gap_tick: int      # where it starts
    offset: int        # drive offset the box will use
    rate: float        # playback speed vs. as written (1.0 = as written)


def box_plan(tracks: List[List[Event]], tpq: int, cfg: BoxConfig) -> BoxPlan:
    """What the firmware will do with this file (mirrors loadMidiSong + planDrive)."""
    tm = TimeMap(tracks, tpq)
    table = set(cfg.notes)
    hits: Dict[int, List[int]] = defaultdict(list)
    for events in tracks:
        for t, s, p in events:
            if s < 0xF0 and (s & 0xF0) == 0x90 and p[1] > 0 and (s & 0x0F) != DRUM_CHANNEL and p[0] in table:
                hits[p[0]].append(t)

    gap_ms, gap_tick = 0, 0
    for ticks in hits.values():
        ticks.sort()
        ms = [int(tm.seconds(t) * 1000) for t in ticks]
        for (t0, m0), m1 in zip(zip(ticks, ms), ms[1:]):
            g = m1 - m0
            if g >= cfg.min_repeat_ms and (gap_ms == 0 or g < gap_ms):
                gap_ms, gap_tick = g, t0

    slowest = abs(cfg.slowest if cfg.auto_speed else cfg.servo_offset)
    fastest = abs(cfg.fastest if cfg.auto_speed else cfg.servo_offset)
    mag, rate = slowest, 1.0
    if gap_ms:
        need = cfg.half_turn_ms(fastest) + cfg.headroom_ms
        if gap_ms < need:
            mag, rate = fastest, gap_ms / need
        else:
            mag = min(max(cfg.mag_for_ms(gap_ms - cfg.headroom_ms), slowest), fastest)
    sign = -1 if cfg.servo_offset < 0 else 1
    return BoxPlan(gap_ms, gap_tick, sign * mag, rate)


def describe_box_plan(plan: BoxPlan, tracks: List[List[Event]], tpq: int) -> List[str]:
    tm = TimeMap(tracks, tpq)
    if plan.gap_ms:
        where = f"closest same-note repeat {plan.gap_ms} ms at {tm.position(plan.gap_tick)}"
    else:
        where = "no repeated notes"
    if plan.rate >= 1.0:
        return [f"On the box: {where} -> drive {plan.offset}, plays as written."]
    return [
        f"On the box: {where} is too fast for the drive even at {plan.offset}.",
        f"  The box will play this song at {plan.rate * 100:.1f}% speed "
        f"({tm.bpm() * plan.rate:.1f} BPM instead of {tm.bpm():.1f}).",
    ]
