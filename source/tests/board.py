#!/usr/bin/env python3
"""Check the actual FIT and FDT binaries, including enabled ancestors and OPPs."""
from collections import Counter
import hashlib
from pathlib import Path
import struct
import sys

def number(raw):
    return int.from_bytes(raw,"big")

def strings(raw):
    return raw.rstrip(b"\0").decode("ascii").split("\0")

class Tree:
    def __init__(self, filename):
        self.file = Path(filename)
        raw = self.raw = self.file.read_bytes()
        magic, self.size, pos, names = struct.unpack_from(">4I",raw)
        assert magic == 0xd00dfeed and self.size <= len(raw)
        stack = []
        nodes = self.nodes = {}
        while pos + 4 <= self.size:
            token = number(raw[pos:pos+4])
            pos += 4
            if token == 1:
                end = raw.index(b"\0",pos)
                stack.append(raw[pos:end].decode("ascii"))
                pos = (end+4)&~3
                path = "/".join(stack) or "/"
                assert path not in nodes
                nodes[path] = {}
            elif token == 2:
                stack.pop()
            elif token == 3:
                n, name = struct.unpack_from(">II", raw, pos)
                pos += 8
                name += names
                field = raw[name:raw.index(b"\0",name)].decode("ascii")
                nodes["/".join(stack) or "/"][field] = raw[pos:pos+n]
                pos = (pos+n+3)&~3
            elif token == 4:
                continue
            elif token == 9:
                break
            else:
                raise ValueError(f"Unknown FDT token {token}")
        assert token == 9 and not stack
        self.ph = {n["phandle"]:p for p,n in nodes.items() if "phandle" in n}
        self.enabled = {p:n for p,n in nodes.items() if self.active(p)}
        self.compatible = Counter(c for n in self.enabled.values() for c in strings(n.get("compatible",b"")) if c)

    def active(self, path):
        while path:
            if self.nodes[path].get("status",b"okay\0") not in (b"okay\0",b"ok\0"):
                return False
            path = path.rsplit("/",1)[0]
        return True

    def matches(self, name):
        return {p:n for p,n in self.enabled.items() if name in strings(n.get("compatible", b""))}

    def expect(self, name, count=1):
        got = self.compatible[name]
        assert got == count, (self.file.name, name, count, got)

    def maxfreq(self, compat):
        refs = {self.ph[n["operating-points-v2"]] for n in self.matches(compat).values()}
        assert len(refs)==1
        table = refs.pop()
        return max(number(n["opp-hz"]) for p,n in self.enabled.items()
                   if p.startswith(table+"/") and "opp-hz" in n)

def check_gpu_cap(t):
    """Turbo and Open share seven physical CRU steps, including all FPC variants."""
    gpu, = t.matches("arm,mali-bifrost").values()
    table = t.ph[gpu["operating-points-v2"]]
    assert table == "/opp-table-gpu" and table in t.enabled
    rates = (198000000, 297000000, 396000000, 500000000, 594000000, 702000000, 786432000)
    volts = (700000, 700000, 700000, 700000, 712500, 775000, 812500)
    paths = [f"{table}/opp-{rate}" for rate in rates]
    assert {p for p in t.nodes if p.startswith(table + "/")} == set(paths)
    for p, hz, uv in zip(paths, rates, volts):
        opp = t.enabled[p]
        assert opp["opp-hz"] == struct.pack(">Q", hz)
        assert opp["opp-microvolt"] == struct.pack(">III", uv, uv, 850000)
    return rates

def check_fit(filename):
    t = Tree(filename)
    uboot = Path("/build/src/u-boot-2026.10")
    config = (uboot/".config").read_text().splitlines()
    for entry in ("CONFIG_SYS_MMCSD_RAW_MODE_U_BOOT_SECTOR=0x4000",
                  "CONFIG_BOOTMETH_EXTLINUX=y","CONFIG_CMD_BOOTI=y",
                  "CONFIG_SPL_LOAD_FIT=y","CONFIG_BAUDRATE=1500000"):
        assert entry in config, entry
    loader = Path("/build/stage/loader/idbloader.img").read_bytes()
    assert loader.startswith(b"RKNS") and len(loader)<(16384-64)*512
    assert len(t.raw)<(32768-16384)*512
    rkbin=Path("/repo/work/downloads/rkbin")
    for blob in (rkbin/"rk3576_ddr_lp4_2112MHz_lp5_2736MHz_v1.13.bin",
                 rkbin/"rk3576_boost_v1.03.bin",uboot/"spl/u-boot-spl.bin"):
        assert blob.read_bytes() in loader, blob
    for dt in ("spl/u-boot-spl.dtb","u-boot.dtb"):
        tree = Tree(uboot/dt)
        seq = strings(tree.nodes["/chosen"]["u-boot,spl-boot-order"])
        assert seq[:3] == ["same-as-spl","/soc/mmc@2a310000","/soc/mmc@2a330000"]
        for alias, path in (("mmc1",seq[1]),("mmc0",seq[2]),("serial0","/soc/serial@2ad40000")):
            assert strings(tree.nodes["/aliases"][alias])==[path] and path in tree.enabled
    print("IDB DDR + FlashBoost + SPL, boot order, serial and FIT sector OK")
    names = {p for p in t.nodes if p.startswith("/images/") and p.count("/")==2}
    assert "/images/u-boot" in names and "/images/fdt-1" in names and len(names)>=5
    for p in sorted(names):
        n = t.nodes[p]
        start = t.size + number(n["data-offset"])
        payload = t.raw[start:start+number(n["data-size"])]
        assert len(payload)==number(n["data-size"])
        h = t.nodes[p+"/hash"]
        assert strings(h["algo"]) == ["sha256"]
        assert hashlib.sha256(payload).digest() == h["value"], p
        if p=="/images/fdt-1":
            assert b"NanoPi R76S" in payload
            dtb=(uboot/"u-boot.dtb").read_bytes()
            assert payload.startswith(dtb), "unexpected FIT device tree"
        if p=="/images/u-boot":
            for item in (b"fdt_addr_r=0x52000000", b"kernel_addr_r=0x42000000", b"boot_targets=mmc1 mmc0 usb"):
                assert item in payload, item
        print("FIT", p, "bytes",len(payload),"SHA-256 OK")

def check_dt(name, filename):
    t = Tree(filename)
    assert "NanoPi R76S" in strings(t.nodes["/"]["model"])[0]
    t.expect("rockchip,rk3576")
    t.expect("arm,gic-400")
    gic = next(iter(t.matches("arm,gic-400").values()))
    assert len(gic["reg"]) == 64 and len(gic["interrupts"]) == 12
    for cpu in ["arm,cortex-a53", "arm,cortex-a72"]:
        t.expect(cpu,4)
    for c in ["rockchip,rk3576-dwcmshc","rockchip,rk3576-tsadc","rockchip,rk3576-vop",
              "arm,mali-bifrost","realtek,rtl8822cs-bt","realtek,rtl8822cs","mmc-pwrseq-simple",
              "rockchip,rk806","haoyu,hym8563","rockchip,rk3576-saradc"]:
        t.expect(c)
    t.expect("rockchip,rk3576-dw-hdmi" if name=="bsp" else "rockchip,rk3576-dw-hdmi-qp")
    t.expect("rockchip,rk3576-pcie",2)
    assert t.compatible["snps,dwc3"] >= 1 and t.compatible["rockchip,rk3576-sai"] >= 1
    aliases = t.nodes["/aliases"]
    assert strings(aliases["serial0"])[0].endswith("/serial@2ad40000")
    for m in ("mmc0","mmc1","mmc2"):
        assert strings(aliases[m])[0] in t.enabled
    assert {strings(aliases[m])[0].split("@")[-1] for m in ("mmc0","mmc1","mmc2")} == {
        "2a310000","2a320000","2a330000"}
    for port, addr in enumerate(["22400000","22000000"] if name!="bsp" else ["2a210000","2a200000"]):
        path = strings(aliases[f"ethernet{port}"])[0]
        assert f"pcie@{addr}/" in path and path in t.enabled, path
    emmc = next(iter(t.matches("rockchip,rk3576-dwcmshc").values()))
    assert number(emmc["bus-width"])==8
    for f in ("supports-cqe","mmc-hs400-1_8v","mmc-hs400-enhanced-strobe","non-removable"):
        assert f in emmc, f
    mmc = [n for p,n in t.enabled.items() if p.split("/")[-1].startswith("mmc@")]
    assert sum("sd-uhs-sdr104" in n for n in mmc)>=2
    assert any("cap-sdio-irq" in n and "mmc-pwrseq" in n for n in mmc)
    freq = tuple(t.maxfreq(c) for c in ("arm,cortex-a53","arm,cortex-a72"))
    expected = (2016000000,2208000000) if name in ("stock","bsp") else (2208000000,2304000000)
    assert freq==expected, (freq,expected)
    gpu = t.maxfreq("arm,mali-bifrost")
    assert gpu == {"bsp":900000000,"stock":950000000,"turbo":786432000,"open":786432000}[name]
    if name in ("turbo","open"):
        assert gpu == check_gpu_cap(t)[-1]
    print(name,"CPU max Hz",freq,"GPU max Hz",gpu)
    if name=="bsp":
        assert t.maxfreq("rockchip,rk3576-dmc")==2736000000
    else:
        assert sum(number(n.get("temperature", b""))==85000 for n in t.enabled.values()) >= 3
        if name!="stock":
            for i, hz in enumerate(expected):
                opp=t.enabled[f"/opp-table-cluster{i}/opp-{hz}"]
                assert opp["opp-microvolt"]==struct.pack(">III",975000,975000,975000)
    if name in ("turbo","bsp"):
        t.expect("rockchip,rk3576-rknpu")
        t.expect("rockchip,rkv-decoder-rk3576")
        t.expect("rockchip,rk3576-vdec",0)
        t.expect("rockchip,rk3576-rknn-core",0)
        npu = next(iter(t.matches("rockchip,rk3576-rknpu").values()))
        assert len(npu["reg"])==32 and len(npu["interrupts"])==24
        assert len(t.enabled[t.ph[npu["iommus"]]]["reg"]) == 64
        assert t.maxfreq("rockchip,rk3576-rknpu")==950000000
        if name=="turbo":
            assert "/thermal-zones/npu-thermal/trips/npu-alert" in t.enabled
    else:
        t.expect("rockchip,rk3576-rknpu",0)
        t.expect("rockchip,rkv-decoder-rk3576",0)
        t.expect("rockchip,rk3576-rknn-core",2)
        t.expect("rockchip,rk3576-vdec")
    if name!="stock":
        t.expect("rockchip,crypto-v4")
        t.expect("rockchip,rga2",2)
        t.expect("rockchip,rkv-encoder-rk3576-core",2)
        for c in ["rockchip,mpp-service","rockchip,iep-v2","rockchip,vdpp-rk3576",
                  "rockchip,rkv-jpeg-decoder-v1","rockchip,rkv-jpeg-encoder-v1"]:
            t.expect(c)
        for p,n in t.enabled.items():
            if "rockchip,srv" in n:
                assert t.ph[n["rockchip,srv"]] in t.enabled,p
            if "iommus" in n and len(n["iommus"])==4:
                assert t.ph[n["iommus"]] in t.enabled,p
    print(name, "PASS",len(t.enabled),"enabled nodes, USB3 controllers",t.compatible["snps,dwc3"])

if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Remove -O to enable validation")
    if len(sys.argv)==3:
        check_dt(sys.argv[1],sys.argv[2])
    else:
        path = Path(sys.argv[1]) if len(sys.argv)>1 else Path("/build/images/pve-boot")
        check_fit("/build/stage/loader/u-boot.itb")
        for profile, suffix in [("turbo",""), ("open","-open"), ("stock","-stock"), ("bsp","")]:
            f = path / ("bsp" if profile=="bsp" else "lts") / f"rk3576-nanopi-r76s{suffix}.dtb"
            check_dt(profile,f)
