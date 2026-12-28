"""Validate the frozen OS image before building a DISARMED public SD card."""
import hashlib
from pathlib import Path
import runpy
import sys
import uuid

if not __debug__:
    raise SystemExit("Python assertions required")
here = Path(__file__).resolve().parent
repo = here.parents[1]
img, part_id, system_hash = sys.argv[1:]
raw = Path(img)
assert raw.is_file() and not raw.is_symlink()
api = runpy.run_path(str(here.parent/"r76s-setup.py"))
slot = runpy.run_path(str(here/"slot.py"))
gpt = runpy.run_path(str(repo/"scripts/r76s-tf"))
blank = slot["template"](api)
with raw.open("rb") as f:
    assert gpt["validate"](f,raw.stat().st_size)=="R76S_ROOT"
    f.seek(1168)
    assert str(uuid.UUID(bytes_le=f.read(16)))==Path(part_id).read_text().strip()
    pos = slot["locate"](f.fileno(),blank)
    f.seek(0)
    assert hashlib.file_digest(f, "sha256").hexdigest() == system_hash
Path("root/opt/config-slot").write_text(str(pos)+"\n",encoding="ascii")
Path("boot/R76S.CFG").write_bytes(blank)
