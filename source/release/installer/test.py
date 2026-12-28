#!/usr/bin/env python3
"""Only synthetic sector buffers, temporary regular files and a simulated PID 1."""
import base64
from contextlib import contextmanager
import os
from pathlib import Path
import runpy
import struct
import tempfile
from unittest.mock import patch

if not __debug__:
    raise SystemExit("Run with assertions enabled")
here = Path(__file__).resolve().parent
api = runpy.run_path(str(here.parent/"r76s-setup.py"))
s = runpy.run_path(str(here/"slot.py"))
blank = s["template"](api)
key = api["encode"]("ssh-ed25519",base64.b64encode(api["ED25519"]+bytes(range(32))).decode())
pw = api["encode"]("password","$6$"+os.urandom(6).hex()+"$"+("A"*85)+".")
assert [s["checked"](api,x) for x in [blank,key,pw]] == ["none","ssh-ed25519","password"]
M = 1 << 20
S = 16*M
fake = 197


def denied(fn,*args):
    try:
        fn(*args)
    except ValueError:
        return
    raise AssertionError("negative accepted")


def number(buf, pos, value, fmt="I"):
    struct.pack_into("<"+fmt,buf,pos,value)


class Sparse:
    """Represent the GPT entry, boot, FAT copies and a few directory/data sectors."""
    def __init__(self):
        self.gpt=bytearray(128)
        self.gpt[56:74]="R76S_BOOT".encode("utf-16le")
        struct.pack_into("<QQQ",self.gpt,32,32768,1081343,4)
        self.b=bytearray(512)
        self.b[510:]=b"\x55\xaa"
        self.b[82:90]=b"FAT32   "
        self.b[71:82]=b"R76S_BOOT  "
        struct.pack_into("<HBHB",self.b,11,512,8,32,2)
        number(self.b,24,32,"H")
        number(self.b,32,1048576)
        number(self.b,36,1024)
        number(self.b,44,2)
        self.t=bytearray(1024*512)
        for c in (0,1,2,3,4,5):
            number(self.t,4*c,0x0fffffff)
        self.copy=None
        self.directory=bytearray(4096)
        self.directory[:11]=b"R76S    CFG"
        self.directory[11]=32
        number(self.directory,26,3,"H")
        number(self.directory,28,512)
        self.first=S+32*512+len(self.t)*2
        self.slot=self.first+4096
        self.body=blank
        self.extra={}
        self.events=[]
        self.fault=None

    def read(self,fd,n,off):
        assert fd==fake and 0<n<=4*M and off>=0 and off+n<=528*M
        if off==1024:
            assert n==128
            return bytes(self.gpt)
        pos=S+32*512
        entries={S:self.b, pos:self.t, pos+len(self.t):self.t if self.copy is None else self.copy,
                 self.first:self.directory, self.slot:self.body, **self.extra}
        if n==512 and self.slot==off and self.events and self.fault=="readback":
            return bytes(512)
        hits=[(a,b) for a,b in entries.items() if off < a+len(b) and a<off+n]
        if not hits:
            return bytes(n)
        ret=bytearray(n)
        for a,b in hits:
            start,end=max(a,off),min(a+len(b),off+n)
            ret[start-off:end-off]=b[start-a:end-a]
        return bytes(ret)

    def write(self,fd,data,off):
        assert fd==fake and off==self.slot and data in (key,pw) and not self.events
        self.events.append("write512")
        self.body=data
        return 511 if self.fault=="short" else 512

    def sync(self,fd):
        assert fd==fake
        self.events.append("fsync")
        if self.fault=="fsync":
            raise OSError()

    def flush(self,fd,req,arg):
        assert fd==fake and req==0x1261 and arg==0
        self.events.append("flush")
        if self.fault=="flush":
            raise OSError()

    @contextmanager
    def mocked(self):
        with patch("os.pread",self.read), patch("os.pwrite",self.write), patch("os.fsync",self.sync), \
             patch("fcntl.ioctl",self.flush):
            yield self


def slots():
    for data in (blank,pw,key):
        with Sparse().mocked() as d:
            s["verify_source"](fake,api,d.slot)
            assert s["apply"](fake,api,d.slot,data)==(data!=blank)
            assert d.body==data and d.events==(["write512","fsync","flush"] if data!=blank else [])
    for fail in ("readback","short","flush","fsync"):
        with Sparse().mocked() as d:
            d.fault=fail
            denied(s["apply"],fake,api,d.slot,key)
    for mode in ("wrong-gpt","wrong-label","boot-sector-size","bad-fat","duplicate","duplicate-directory",
                 "alias","alias-subdir","shared","chain","missing","lfn","out-of-range","wrong-size",
                 "directory","first-cluster","changed","signature-crossing","offset-outside","offset-misaligned",
                 "offset-in-FAT","offset-other-cluster","bad-utf8","truncated","corrupt"):
        with Sparse().mocked() as d:
            cfg=key
            slot=d.slot
            ent=d.directory
            if mode=="wrong-gpt":
                number(d.gpt,32,0)
            elif mode=="wrong-label":
                d.b[71]=0
            elif mode=="boot-sector-size":
                number(d.b,11,1024,"H")
            elif mode=="bad-fat":
                d.copy=bytes(len(d.t))
            elif mode=="duplicate":
                d.extra[d.slot+4096]=blank
            elif mode=="duplicate-directory":
                ent[32:64]=ent[:32]
            elif mode=="alias":
                ent[32:64]=ent[:32]
                ent[32:43]=b"OTHER   TXT"
            elif mode=="alias-subdir":
                ent[32:43]=b"FOLDER     "
                ent[43]=16
                number(ent,58,4,"H")
                sub=bytearray(4096)
                sub[:32]=ent[:32]
                sub[:11]=b"OTHER   TXT"
                d.extra[d.slot+4096]=sub
            elif mode=="shared":
                number(d.t,4*5,3)
            elif mode=="chain":
                number(d.t,4*3,4)
            elif mode=="missing":
                ent[0]=0
            elif mode=="lfn":
                ent[32:64]=ent[:32]
                ent[:32]=bytes(32)
                ent[0],ent[11]=65,15
            elif mode=="out-of-range":
                number(ent,20,100,"H")
            elif mode=="wrong-size":
                number(ent,28,511)
            elif mode=="directory":
                ent[11]=16
            elif mode=="first-cluster":
                number(ent,26,2,"H")
            elif mode=="changed":
                d.body=pw
            elif mode=="signature-crossing":
                d.extra[S+4*M-41]=blank
            elif mode=="offset-outside":
                slot=528*M
            elif mode=="offset-misaligned":
                slot+=1
            elif mode=="offset-in-FAT":
                slot=S+32*512
            elif mode=="offset-other-cluster":
                slot+=4096
            elif mode=="bad-utf8":
                cfg=cfg[:30]+b"\xff"+cfg[31:]
            elif mode=="truncated":
                cfg=cfg[:-1]
            elif mode=="corrupt":
                cfg=cfg[:-1]+b"x"
            denied(s["apply"],fake,api,slot,cfg)
            assert not d.events
    print("PASS slot discovery, none/password/Ed25519, 25 pre-write guards and 4 post-write errors")


def card():
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR",here)) as tmp:
        p=Path(tmp)/"R76S.CFG"
        denied(s["read_card"],p,api)
        for data in (key,pw):
            p.write_bytes(data)
            assert s["read_card"](p,api)==data
            assert s["clear_card"](p,api,data)
            assert p.read_bytes()==blank
        p.write_bytes(key)
        assert not s["clear_card"](p,api,pw) and p.read_bytes()==key
        for data in (key[:20],key+b" ",bytes(512)):
            p.write_bytes(data)
            denied(s["read_card"],p,api)
        p.write_bytes(pw)
        symlink=p.parent/"link"
        symlink.symlink_to(p)
        denied(s["read_card"],symlink,api)
        hardlink=p.parent/"same"
        os.link(p,hardlink)
        denied(s["read_card"],hardlink,api)
        assert not s["clear_card"](hardlink,api,pw) and p.read_bytes()==pw
    print("PASS configuration validation and best-effort cleanup, no links or changed data")


if __name__=="__main__":
    slots()
    card()
