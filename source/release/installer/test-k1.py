#!/usr/bin/env python3
"""Exercise evdev discovery, ioctl checks and event timing. Never access real input."""
import os
from pathlib import Path, PurePosixPath
import runpy
import stat
import struct
from types import SimpleNamespace as NS

if not __debug__:
    raise SystemExit("Run without -O")
k=runpy.run_path(str(Path(__file__).with_name("k1.py")))["wait_for_press"].__globals__
events=struct.Struct("@llHHi")
assert events.size==24
KEY=0x198
tests=0


def frame(at, value, code=KEY, *, kind=1, sync=True, when=None):
    sec,us=divmod(at if when is None else when,1_000_000)
    body=events.pack(sec,us,kind,code,value)
    if sync:
        body+=events.pack(sec,us,0,0,0)
    return at,body


def run(expected,*frames,case="",hold=5.0,timeout=120.0,probe=False):
    global tests
    tests+=1
    clock=[1_000_000]
    opened=[]
    closed=[]
    ioctls=[]
    queue=list(frames)
    root="/sys/devices/platform/gpio-keys/input/input31"
    class FakePath(PurePosixPath):
        def glob(self,pattern):
            assert str(self)=="/sys/class/input" and pattern=="event[0-9]*"
            numbers={"missing":[1],"duplicate":[1,25,47]}.get(case,[1,25])
            return [self/("event"+str(i)) for i in numbers]
        def resolve(self,strict):
            assert strict
            device=self.name=="device"
            event=self.parent.name if device else self.name
            parent=root
            if event=="event1":
                parent="/sys/devices/platform/adc-keys/input/input1"
            elif case=="virtual":
                parent="/sys/devices/virtual/input/input31"
            elif case=="other":
                parent="/sys/devices/platform/power/input/input31"
            elif case=="redirect" and not device:
                parent="/sys/devices/platform/gpio-keys/input/input7"
            return FakePath(parent) if device else FakePath(parent)/event
        def read_text(self):
            if self.name=="name":
                return "power-key\n" if case=="bad-name" else "gpio-keys\n"
            assert self.name=="dev"
            return "12:89" if case=="bad-major" else "13:89\n"
    def open_fd(name,mode):
        assert name=="/dev/input/event25" and mode==7 and not opened
        if case=="no-node":
            raise FileNotFoundError()
        opened.append(59)
        return 59
    def ioctl(fd,code,arg):
        assert fd==59
        ioctls.append(code)
        if code==0x80404506:
            data=b"other\0" if case=="wrong-name" else b"gpio-keys\0"
            arg[:len(data)]=data
            return len(data)
        if code in (0x80604521,0x80604518):
            bits=0
            if code==0x80604521:
                bits={"other-key":1<<116,"keys":(1<<KEY)|(1<<116)}.get(case,1<<KEY)
            elif case=="held" or (case=="reheld" and ioctls.count(code)>1):
                bits=1<<KEY
            arg[:]=bits.to_bytes(96,"little")
            return 95 if case=="short-bits" else 96
        if code==0x40044590:
            assert arg==1
            if case=="busy":
                raise OSError("grab failed")
        else:
            assert code==0x400445A0 and arg==struct.pack("i",1)
            if case=="bad-clock": raise OSError()
        return 0
    class Poll:
        def register(self,fd,what):
            assert fd==59 and what==1
        def poll(self,msec):
            if not queue or queue[0][0]>clock[0]+msec*1000:
                clock[0]+=msec*1000
                return []
            clock[0]=queue[0][0]
            return [(59,17 if case=="hup" else 1)]
    def read(fd,n):
        assert fd==59 and n==24*32
        return queue.pop(0)[1]
    k.update(Path=FakePath,
             os=NS(open=open_fd,close=closed.append,read=read,makedev=os.makedev,
                   fstat=lambda _:NS(st_mode=stat.S_IFREG if case=="file" else stat.S_IFCHR,
                                     st_rdev=os.makedev(13,87 if case=="other-dev" else 89)),
                   O_RDONLY=0,O_NOFOLLOW=1,O_NONBLOCK=2,O_CLOEXEC=4),
             select=NS(poll=Poll,POLLIN=1),time=NS(CLOCK_MONOTONIC=1,monotonic_ns=lambda:clock[0]*1000),
             fcntl=NS(ioctl=ioctl))
    outcome=k["ready"]() if probe else k["wait_for_press"](hold,timeout)
    assert outcome is expected,(tests,case,outcome,expected)
    assert opened==closed, (tests,case,"fd leak")
    if expected:
        assert ioctls==[0x80404506,0x80604521,0x40044590,0x400445A0,0x80604518]+([] if probe else [0x80604518])


down=frame(2_000_000,1)
up=frame(7_000_000,0)
run(True,probe=True)
for failure in ("missing","duplicate","virtual","other","redirect","bad-name","bad-major","no-node",
                "wrong-name","other-key","keys","held","short-bits","busy","bad-clock","file","other-dev"):
    run(False,case=failure,probe=True)
run(True,down,up)
run(True,down,frame(4_500_000,2),up)
run(True,down,frame(3_000_000,0),frame(4_000_000,1),frame(9_000_000,0))
run(True,down,frame(2_100_000,0),hold=.1,timeout=40)
run(False,down,frame(2_099_999,0),hold=.1,timeout=40)
run(False,down,frame(6_999_999,0))
run(False,down,frame(3_000_000,0),frame(4_000_000,1),frame(8_000_000,0))
run(False,down,frame(17_000_001,0))
run(False,frame(117_000_000,1),frame(122_000_000,0))
run(False,down,up,case="held")
run(False,down,up,case="reheld")
run(False,down,up,case="hup")
run(False)
run(False,down)
run(False,up)
run(False,frame(2_000_000,2),up)
run(False,frame(2_000_000,1,116),up)
run(False,down,frame(3_000_000,0,3,kind=0),up)
run(False,down,frame(3_000_000,1),up)
run(False,frame(2_000_000,1,when=999_999),up)
run(False,down,frame(7_000_000,0,when=7_000_001))
run(False,down,frame(9_000_001,0,when=7_000_000))
run(False,down,frame(7_000_000,0,sync=False))
run(False,down,(up[0],up[1]+down[1]))
run(False,down,(up[0],b"short"))
run(False,down,up,hold=0)
run(False,down,up,timeout=121)
print("PASS",tests,"simulated evdev cases including dynamic K1, exclusive access, clock, timing, release and cleanup")
