"""Confirm a fresh, physical NanoPi R76S K1 press and release on Linux/arm64."""
from contextlib import contextmanager
import fcntl
import math
import os
from pathlib import Path
import re
import select
import stat
import struct
import time

# Linux arm64 input.h. Use the kernel's monotonic event stamps, not wall time
# or the length of time the process happened to be asleep between reads.
_EVENT = struct.Struct("@llHHi")
_EV_KEY, _KEY_RESTART = 1, 0x198
_EVIOCGRAB, _EVIOCSCLOCKID = 0x40044590, 0x400445A0
_EVIOCGNAME64 = 0x80404506
_EVIOCGBIT_KEY96, _EVIOCGKEY96 = 0x80604521, 0x80604518


def _require(ok):
    if not ok:
        raise ValueError("K1 unavailable or event sequence invalid")


def _device():
    matches = []
    for event in Path("/sys/class/input").glob("event[0-9]*"):
        if not re.fullmatch(r"event[0-9]+", event.name):
            continue
        parent = (event / "device").resolve(strict=True)
        if not re.fullmatch(r"/sys/devices/platform/gpio-keys/input/input[0-9]+", str(parent)):
            continue
        _require(event.resolve(strict=True) == parent / event.name)
        _require((parent / "name").read_text().strip() == "gpio-keys")
        dev = (event / "dev").read_text().strip()
        _require(re.fullmatch(r"13:[0-9]+", dev))
        matches.append(("/dev/input/" + event.name, os.makedev(13, int(dev[3:]))))
    _require(len(matches) == 1)
    return matches[0]


def _io(fd, code, n):
    buf = bytearray(n)
    count = fcntl.ioctl(fd, code, buf)
    _require(count == n or (code == _EVIOCGNAME64 and 0 < count < n))
    return bytes(buf)


def _released(fd):
    return not any(_io(fd, _EVIOCGKEY96, 96))


@contextmanager
def _claim():
    name, device = _device()
    fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
    try:
        info = os.fstat(fd)
        _require(stat.S_ISCHR(info.st_mode) and info.st_rdev == device)
        _require(_io(fd, _EVIOCGNAME64, 64).rstrip(b"\0") == b"gpio-keys")
        caps = _io(fd, _EVIOCGBIT_KEY96, 96)
        _require(int.from_bytes(caps, "little") == 1 << _KEY_RESTART)
        _require(_EVENT.size == 24)
        # An exclusive evdev grab prevents one press approving two callers.
        fcntl.ioctl(fd, _EVIOCGRAB, 1)
        fcntl.ioctl(fd, _EVIOCSCLOCKID, struct.pack("i", time.CLOCK_MONOTONIC))
        _require(_released(fd))
        yield fd
    finally:
        os.close(fd)  # Also releases EVIOCGRAB on every exit.


def ready() -> bool:
    """True only for a unique, available on-board gpio-keys K1, initially up."""
    try:
        with _claim():
            return True
    except Exception:
        return False


def _now():
    return time.monotonic_ns() // 1000


def _wait(fd, hold, deadline):
    poll = select.poll()
    poll.register(fd, select.POLLIN)
    first = last = _now()
    down = None
    released = False
    max_hold = hold + 10_000_000
    while True:
        stop = deadline if down is None else min(deadline, down + max_hold)
        remaining = stop - _now()
        if remaining <= 0:
            return False
        flags = poll.poll((remaining + 999) // 1000)
        if not flags:
            return False
        _require(flags == [(fd, select.POLLIN)])
        buf = os.read(fd, _EVENT.size * 32)
        now = _now()
        _require(buf and len(buf) % _EVENT.size == 0 and now <= stop)
        for pos, (sec, usec, kind, code, value) in enumerate(_EVENT.iter_unpack(buf), start=1):
            stamp = sec * 1_000_000 + usec
            _require(0 <= usec < 1_000_000 and first <= last <= stamp <= now)
            _require(now - stamp <= 2_000_000)
            last = stamp
            if kind == 0:
                # Only SYN_REPORT is valid. Fail on SYN_DROPPED or any gap.
                _require(code == 0 and value == 0)
                if released:
                    return pos * _EVENT.size == len(buf) and _released(fd)
                continue
            _require(kind == _EV_KEY and code == _KEY_RESTART and not released)
            if value == 1:
                _require(down is None)
                down = stamp
            elif value == 2:
                _require(down is not None)  # A repeat never starts a press.
            else:
                _require(value == 0 and down is not None)
                duration = stamp - down
                _require(0 <= duration <= max_hold)
                released = duration >= hold
                down = None  # A short tap cannot contribute to the next hold.


def wait_for_press(hold_seconds=5.0, timeout=120.0) -> bool:
    """Require one new K1 hold followed by release, all within the deadline."""
    try:
        start = _now()
        _require(0 < hold_seconds < timeout <= 120.0)
        deadline = start + math.floor(timeout * 1_000_000)
        with _claim() as fd:
            return _wait(fd, math.ceil(hold_seconds * 1_000_000), deadline)
    except Exception:
        return False
