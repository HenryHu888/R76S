#!/usr/bin/python3
"""Verify that the actual Image or loadable modules include each board binding.
A match proves build coverage, never physical hardware initialization.
"""
import re
import sys
import subprocess
from pathlib import Path
from collections import defaultdict
from board import Tree, strings

def verify(profile):
    k = "bsp" if profile=="bsp" else "lts"
    stage = Path("/build/stage") / k
    build = Path("/build/src") / ("linux-bsp" if k=="bsp" else "lts-final")
    suffix = "-"+profile if profile in ("open","stock") else ""
    t = Tree(build/"arch/arm64/boot/dts/rockchip"/("rk3576-nanopi-r76s"+suffix+".dtb"))
    names = defaultdict(set)
    for line in (build/"modules.builtin.modinfo").read_bytes().split(b"\0"):
        if b".alias=of:" in line:
            name,alias = line.split(b".alias=",1)
            names[alias.decode()].add(name.decode())
    files = []
    for filename in (build/"modules.order").read_text().splitlines():
        obj = build/filename
        files.append((obj.stem,obj))
        path = obj.with_suffix(".mod.c")
        for alias in re.findall(r'MODULE_ALIAS\("(of:[^"]+)"\)',path.read_text()):
            names[alias].add(obj.stem)
    if k=="lts":
        files += [(s,build.parent/d/(s+".ko")) for d,s in (("rk-accel","rk3576_crypto"),("rknpu-main","rknpu"))]
    image = (build/"arch/arm64/boot/Image").read_bytes()
    compat = defaultdict(set)
    for alias, values in names.items():
        if alias.startswith("of:N*T*C"):
            compat[alias[8:].removesuffix("C*")].update(values)
    wanted = re.compile(r"^rockchip,(?:rk3576-(?:cru|pcie|tsadc|pinctrl|power-controller|.*phy|dw-mshc|dwcmshc|dw-hdmi.*|mali|sai|saradc|otp|iommu|rknpu|rknn-core|rng|vop|vdec|dmc|dfi|uart|wdt|i2c)|rk806|rga2|crypto-v4|mpp-service|iep-v2|vdpp-rk3576|rkv-.*)$|^(?:haoyu,hym8563|realtek,rtl8822cs-bt|snps,dwc3|arm,mali-bifrost|mmc-pwrseq-simple)$")
    pending = []
    for c in sorted(filter(wanted.fullmatch,t.compatible)):
        candidates = set()
        for n in t.matches(c).values():
            candidates.update(strings(n["compatible"]))
        drivers = set().union(*(compat[d] for d in candidates))
        if not drivers:
            if any(b"\0"+d.encode()+b"\0" in image for d in candidates):
                drivers.add("Image")
            else:
                pending.append((c,candidates))
        if drivers:
            print(profile,c,",".join(sorted(drivers)))
    # Resolve manual registrations (especially RGA and MPP), never a different
    # SoC's lookalike. Check the compiled object, not a source declaration.
    missing=[]
    for c, choices in pending:
        found=False
        for name, obj in files:
            if not re.search(r"(rk|vcodec|rga|crypto|rockchip|npu|mali|panfrost|rocket|bifrost|hci|rtl|realtek|dw|hdmi)",name):
                continue
            raw=obj.read_bytes()
            if any((s.encode()+b"\0") in raw for s in choices):
                print(profile,c,name,"(compiled binding)")
                found=True
                break
        if not found: missing.append(c)
    if missing:
        raise RuntimeError(f"{profile} unresolved: {missing}")
    if stage.joinpath("version").is_file():
        ver=(stage/"version").read_text().strip()
        for mod in ["r8125","rtw88_8822cs","hci_uart"]+(
              {"turbo":["rknpu","rga3","rk_vcodec","rk3576_crypto"], "open":["rocket","rockchip-vdec","rk_vcodec","rga3"],
               "stock":["rocket","rockchip-vdec"], "bsp":["bifrost_kbase"]}[profile]):
            subprocess.run(["modprobe","-d",str(stage),"-S",ver,"--show-depends",mod],
                           stdout=subprocess.DEVNULL,check=True)
    print(profile,"compiled driver bindings OK")

if __name__=="__main__":
    verify(sys.argv[1])
