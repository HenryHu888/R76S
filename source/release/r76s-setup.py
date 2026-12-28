#!/usr/bin/env python3
"""Offline, per-installation login setup for NanoPi R76S public media.

Only the existing 512-byte R76S.CFG in the selected directory may be changed.
No device writes, downloads, installation triggers or plaintext password files.
"""
import argparse
import base64
import getpass
import hashlib
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import warnings

SIZE = 512
MAGIC = b"R76S-PUBLIC-R13-RC7.1\n"
ED25519 = b"\x00\x00\x00\x0bssh-ed25519\x00\x00\x00\x20"
HASH = re.compile(r"\$6\$[./A-Za-z0-9]{8,16}\$[./A-Za-z0-9]{85}[./01]")


def _check(condition, message="Invalid R76S setup data"):
    if not condition:
        raise ValueError(message)


def encode(mode, value=""):
    """Fixed size, ASCII and no key options. Digest detects accidental damage only."""
    if mode == "none":
        _check(value == "")
    elif mode == "password":
        _check(HASH.fullmatch(value), "Expected a SHA-512 crypt hash from OpenSSL")
    elif mode == "ssh-ed25519":
        _check(len(value) == 68)
        key = base64.b64decode(value, validate=True)
        _check(key.startswith(ED25519) and len(key) == len(ED25519) + 32)
        _check(base64.b64encode(key).decode() == value and any(key[-32:]))
    else:
        raise ValueError("Unsupported R76S setup method")
    payload = MAGIC + (mode + " " + value + "\n").encode("ascii")
    return (payload + hashlib.sha256(payload).hexdigest().encode() + b"\n").ljust(SIZE, b" ")


def blank():
    return encode("none")


def validate(data):
    _check(isinstance(data, bytes) and len(data) == SIZE and data.startswith(MAGIC))
    row = data[len(MAGIC):].split(b"\n", 1)[0]
    mode, separator, value = row.decode("ascii").partition(" ")
    _check(separator and encode(mode, value) == data)
    return mode, value


def public_key(path):
    _check(path.suffix == ".pub" and path.is_file() and path.stat().st_size <= 4096,
           "Select one OpenSSH Ed25519 public key (.pub)")
    lines = path.read_bytes().strip().splitlines()
    _check(len(lines) == 1, "Expected exactly one public key")
    fields = lines[0].split(None, 2)
    _check(len(fields) >= 2 and fields[0] == b"ssh-ed25519",
           "Select an Ed25519 public key without access options")
    return encode("ssh-ed25519", fields[1].decode("ascii"))


def password_hash():
    _check(sys.stdin.isatty(), "Use an interactive terminal to set a password")
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        value = getpass.getpass("New root password (12-128 printable ASCII characters): ")
        _check(re.fullmatch(r"[\x20-\x7e]{12,128}", value) and value.strip() == value and ":" not in value,
               "Use 12-128 printable ASCII characters, without a colon or leading/trailing spaces")
        _check(value == getpass.getpass("Repeat password: "), "Passwords do not match")
    try:
        p = subprocess.run(["openssl", "passwd", "-6", "-stdin"],
                           input=value.encode("ascii") + b"\n", capture_output=True, timeout=15)
    except (OSError, subprocess.TimeoutExpired):
        raise ValueError("OpenSSL with 'passwd -6' is required. Or use --key.") from None
    _check(not p.returncode, "OpenSSL must support 'passwd -6'. Or use --key.")
    return encode("password", p.stdout.strip().decode("ascii"))


def read_slot(path):
    flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
    _check(not path.is_symlink(), "Refusing a symlink")
    with os.fdopen(os.open(path, flags), "rb") as f:
        s = os.fstat(f.fileno())
        _check(stat.S_ISREG(s.st_mode) and s.st_size == SIZE and s.st_nlink == 1)
        return f.read(SIZE + 1)


def replace(path, before, after):
    """Preserve FAT allocation and reject files changed between inspection and use."""
    validate(before)
    validate(after)
    flags = os.O_RDWR | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
    _check(not path.is_symlink(), "Refusing a symlink")
    with os.fdopen(os.open(path, flags), "r+b", buffering=0) as f:
        s = os.fstat(f.fileno())
        _check(stat.S_ISREG(s.st_mode) and s.st_size == SIZE and s.st_nlink == 1)
        _check(f.read(SIZE + 1) == before, "Setup slot changed, no write attempted")
        f.seek(0)
        _check(f.write(after) == SIZE, "Short write. Please recreate the card")
        os.fsync(f.fileno())
    _check(read_slot(path) == after, "Readback failed. Please recreate the card")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("volume", type=Path, help="mounted R76S_BOOT or R76S_FLASH directory")
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--password", action="store_true", help="set your own root password")
    modes.add_argument("--key", type=Path, help="single Ed25519 public key (.pub)")
    modes.add_argument("--status", action="store_true", help="print mode only")
    modes.add_argument("--clear", action="store_true", help="clear unconsumed setup data")
    opt = parser.parse_args()
    volume = opt.volume.resolve(strict=True)
    path = volume / "R76S.CFG"
    _check(volume.is_dir() and path.is_file(), "Select the mounted R76S boot partition")
    boot = (volume / "R76S13.ID").is_file()
    card = (volume / "ARM-R13.TXT").is_file()
    _check(boot != card, "Use a fresh system card or a DISARMED installer")
    if boot:
        _check((volume / "R76S13.ID").read_bytes() == b"R76S-R13\n", "Wrong boot ID")
    for name in ("ARMED.TXT", "STARTED.TXT", "SUCCESS.TXT", "FAILED.TXT", "INSTALL.LOG"):
        _check(not (volume / name).exists(), "Refusing armed or previously used installer")
    before = read_slot(path)
    mode, _ = validate(before)
    if opt.status:
        print("R76S.CFG mode:", mode, "(installer)" if card else "(system)")
        return
    if opt.clear:
        after = blank()
    else:
        _check(mode == "none", "A method is already set. Use --clear before changing it.")
        after = public_key(opt.key) if opt.key else password_hash()
    replace(path, before, after)
    print("R76S.CFG verified:", validate(after)[0])
    if card:
        print("Installer is still DISARMED. This program never enables erasure.")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, EOFError, getpass.GetPassWarning) as exc:
        reason = "Invalid input encoding" if isinstance(exc, UnicodeError) else str(exc)
        sys.exit("Setup stopped: " + reason)
    except KeyboardInterrupt:
        sys.exit("Setup cancelled")
