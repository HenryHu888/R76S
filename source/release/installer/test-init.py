#!/usr/bin/env python3
"""Run the installer's Python state machine with no devices, mounts or external commands."""
import ast
import base64
from contextlib import nullcontext
import hashlib
import os
from pathlib import Path
import re
import runpy
import stat
import tempfile
from types import SimpleNamespace as NS

if not __debug__:
    raise SystemExit("Run without -O")
here=Path(__file__).resolve().parent
api=runpy.run_path(str(here.parent/"r76s-setup.py"))
slot=runpy.run_path(str(here/"slot.py"))
blank=slot["template"](api)
pub=api["encode"]("ssh-ed25519",base64.b64encode(api["ED25519"]+bytes(range(32))).decode())
pw=api["encode"]("password","$6$"+os.urandom(6).hex()+"$"+("B"*85)+".")
source=ast.parse((here/"installer-init").read_bytes())
safe=compile(ast.Module(body=[n for n in source.body if isinstance(n,ast.FunctionDef)],type_ignores=[]),
             "<installer-functions>","exec")
payload=b"literal compressed placeholder"
raw=b"literal unpacked placeholder"
rawsha=hashlib.sha256(raw).hexdigest()
zipsha=hashlib.sha256(payload).hexdigest()
rid="a53cdd28-1234-44de-a0bb-124931bd0e04"
mark=rid+" "+rawsha+"\n"


def scenario(base,name,data):
    root=base/name
    def p(x):
        return root / str(x).lstrip("/")
    def put(f,b):
        f.parent.mkdir(parents=True,exist_ok=True)
        f.write_bytes(b)
    boot=p("/boot/firmware")
    config=boot/"R76S.CFG"
    put(config,data)
    arm=boot/"ARMED.TXT"
    fresh=boot/"ARM-R13.TXT"
    physical=name=="disarmed" or name.startswith("k1-")
    started=boot/"STARTED.TXT"
    success=boot/"SUCCESS.TXT"
    if name=="history":
        put(started,mark.encode())
        put(success,(rawsha+"\n").encode())
    elif physical:
        put(fresh,mark.encode())
        if name=="k1-copied": put(arm,mark.encode())
        if name=="k1-invalid": put(fresh,(mark[:-2]+"x\n").encode())
        if name=="k1-reused": put(boot/"INSTALL.LOG",b"old")
        if name=="k1-absent": fresh.unlink()
    else:
        put(arm,mark.encode())
    put(p("/proc/device-tree/compatible"),b"friendlyarm,nanopi-r76s\0rockchip,rk3576\0")
    put(p("/opt/root-id"),rid.encode())
    put(p("/proc/cmdline"),("root=PARTUUID="+rid).encode())
    put(p("/proc/meminfo"),b"MemAvailable: 2000000 kB")
    put(p("/opt/test.img.xz"),payload)
    src=p("/sys/devices/2a310000.mmc/sd-simulator")
    mmc=p("/sys/devices/2a330000.mmc/mmc-simulator")
    put(src/"device/type",b"SD")
    put(mmc/"device/cid",b"synthetic")
    put(mmc/"device/name",b"synthetic")
    put(mmc/"size",b"100")
    if name=="k1-board": put(p("/proc/device-tree/compatible"),b"rockchip,rk3576\0")
    if name=="k1-missing-ram": put(p("/proc/meminfo"),b"MemAvailable: 128 kB")
    if name=="k1-no-sd": put(src/"device/type",b"MMC")
    if name=="k1-wrong-rid": put(p("/proc/cmdline"),b"root=PARTUUID=other")
    if name=="k1-mmc-controller": mmc=p("/sys/devices/2a310000.mmc/mmc-simulator")
    prompts=[]
    inspections=[]
    def inspect(dev,size):
        inspections.append(dev)
        assert size==len(raw) and dev=="/dev/mmc-simulator"
        if name=="k1-busy":
            raise ValueError("busy")
        return 77
    def ready():
        assert inspections and not events and physical and not started.exists()
        prompts.append("ready")
        return name!="k1-bad-device"
    def wait(hold_seconds,timeout):
        assert hold_seconds==5.0 and timeout==120.0 and ctx["phase"]=="wait"
        assert not events and fresh.read_text()==mark and not started.exists() and not arm.exists()
        prompts.append("wait")
        if name=="k1-card-change": config.write_bytes(pub)
        if name=="k1-cid-change": put(mmc/"device/cid",b"replacement")
        if name=="k1-marker-change": put(fresh,b"other")
        if name=="k1-new-armed": put(arm,mark.encode())
        if name=="k1-new-history": put(boot/"INSTALL.LOG",b"other")
        return name!="disarmed"
    records=[]
    events=[]
    def check(ok,why):
        if not ok:
            raise ValueError(why)
    def record(key):
        events.append(key)
        if key==name:
            raise ValueError("Simulated failure")
    def run(args,check):
        assert check and args[0]=="mount"
        if "remount,ro" in args:
            assert started.is_file() and not arm.is_file() and not fresh.exists()
            if name=="changed":
                config.write_bytes(pub)
    def target(dev,flags):
        assert dev=="/dev/mmc-simulator" and flags==7
        assert events==["unpack","source"]
        record("open")
        return 11
    def seal(fd,request,value=0):
        assert fd==10
        if request==1:
            assert value==15
            return 0
        return 0 if name=="seal" else 15
    def unpack(f,expected,fd):
        assert expected==rawsha and fd==10 and started.read_text()==mark
        record("unpack")
        return len(raw)
    def verify_source(fd,helper,off):
        assert fd==10 and helper is api and off==33554432
        record("source")
    def write(fd,b):
        assert fd==11 and b==raw
        record("write")
        return len(b)
    def apply(fd,helper,off,value):
        assert fd==11 and helper is api and off==33554432 and value==data
        assert events[-2:]==["readback","gpt"]
        record("config")
        return value!=blank
    helper=dict(slot,apply=apply,verify_source=verify_source)
    if name=="cleanup":
        helper["clear_card"]=lambda *args:False
    fakeos=NS(getpid=lambda:1,geteuid=lambda:0,stat=lambda _:NS(st_dev=41,st_rdev=41),
              sync=lambda:None,MFD_ALLOW_SEALING=2,memfd_create=lambda *_:10,fdopen=lambda *_a,**_k:nullcontext(),
              dup=lambda _:10,SEEK_SET=0,lseek=lambda *_:0,open=target,read=lambda *_:raw,write=write,
              fstat=lambda _:NS(st_mode=stat.S_IFBLK,st_rdev=77),close=lambda _:None,fsync=lambda _:None,
              O_RDWR=1,O_NOFOLLOW=2,O_EXCL=4)
    ctx=dict(os=fakeos,wait_visible=NS(wait=lambda t:t==2 and name!="k1-no-prompt"),
             wait_failed=NS(is_set=lambda:name=="k1-no-lamp" or (name=="k1-lamp-failed" and "wait" in prompts)),
             boot=boot,stat=stat,re=re,P=p,hashlib=hashlib,sp=NS(run=run),logging=False,
             lednames=[],phase="check",history=["STARTED.TXT","SUCCESS.TXT","FAILED.TXT","INSTALL.LOG"],
             threading=NS(Thread=lambda **_:NS(start=lambda:None)),signal=NS(SIGINT=1,SIG_IGN=1,signal=lambda *_:None),
             fcntl=NS(F_ADD_SEALS=1,F_GET_SEALS=2,F_SEAL_SHRINK=1,F_SEAL_GROW=2,F_SEAL_WRITE=4,
                      F_SEAL_SEAL=8,fcntl=seal,ioctl=lambda *_:0))
    exec(safe,ctx)
    cfg=dict(require=check,mounted_disk=lambda _:src,target_info=inspect,transfer=unpack,
             verify_output=lambda *_:record("readback"),finalize_gpt=lambda *_:record("gpt"))
    release=dict(image="test.img.xz",zipsha=zipsha,rawsha=rawsha,raw_bytes=len(raw),compressed_bytes=len(payload))
    ctx.update(inputs=lambda:(cfg,release,{"validate":lambda *_:"R76S_ROOT"}),candidates=lambda:[mmc,mmc] if name=="k1-multiple" else [mmc],
               k1_tools=lambda:{"ready":ready,"wait_for_press":wait},
               setup_tools=lambda:(helper,api,33554432),log=records.append)
    try:
        result=ctx["main"]()
    except ValueError as error:
        result="failed"
        records.append(str(error))
    assert data[:40] not in "\n".join(records).encode() and not any(rawsha in line for line in records if "R76S.CFG" in line)
    if not physical:
        assert not prompts
    if name=="history":
        assert result=="idle" and not events and not inspections
    elif name=="k1-reused":
        assert result=="error" and not prompts and not events and not inspections
    elif name in ("disarmed","k1-lamp-failed"):
        assert result=="disarmed" and prompts==["ready","wait"] and not events
        assert fresh.read_text()==mark and not started.exists() and not (boot/"INSTALL.LOG").exists()
    elif physical and name not in ("k1-ok","k1-blank"):
        assert result=="failed" and not events and not started.exists() and not success.exists()
        if name in ("k1-card-change","k1-cid-change","k1-marker-change","k1-new-armed","k1-new-history"):
            assert prompts==["ready","wait"]
        elif name in ("k1-bad-device","k1-no-prompt","k1-no-lamp"):
            assert prompts==["ready"]
        else:
            assert not prompts
    elif name=="bad":
        assert result=="failed" and not events and arm.read_text()==mark and not started.exists()
    elif name in ("changed","unpack","seal","source","readback","gpt","config"):
        assert result=="failed" and not success.exists() and not arm.exists() and started.read_text()==mark
        if name in ("changed","unpack","seal","source"):
            assert "open" not in events
        if name!="config":
            assert "config" not in events
    else:
        assert result=="ok" and success.read_text()==rawsha+"\n" and started.read_text()==mark
        assert events==["unpack","source","open","write","readback","gpt","config"]
        assert config.read_bytes()==(data if name=="cleanup" else blank)
        assert ctx["prior_success"](rid,rawsha)
        if physical:
            assert prompts==["ready","wait"] and not fresh.exists() and not arm.exists()


cases=("bad","disarmed","history","changed","unpack","seal","source","readback","gpt","config",
       "none","password","ssh-ed25519","cleanup","k1-ok","k1-blank","k1-copied","k1-invalid",
       "k1-reused","k1-absent","k1-board","k1-missing-ram","k1-no-sd","k1-wrong-rid",
       "k1-mmc-controller","k1-busy","k1-bad-device","k1-card-change","k1-cid-change",
       "k1-marker-change","k1-new-armed","k1-new-history","k1-no-prompt","k1-no-lamp","k1-multiple",
       "k1-bad-cfg","k1-lamp-failed")
with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR",here)) as tmp:
    for name in cases:
        sample={"bad":pw[:-1],"k1-bad-cfg":pw[:-1],"none":blank,"k1-blank":blank,"ssh-ed25519":pub}.get(name,pw)
        scenario(Path(tmp),name,sample)
print("PASS",len(cases),"synthetic PID 1 scenarios, including K1 physical gate, pre-armed compatibility, both readbacks and history")
