#!/usr/bin/python3 -IB
"""No mounts or image files. Feed trusted public helpers and synthetic root, CT and newc records to the audit."""
import hashlib
import io
from pathlib import Path
import runpy
import stat
import subprocess
import tarfile
from unittest.mock import patch

RELEASE = Path(__file__).resolve().parent.parent
MODULE = runpy.run_path(str(RELEASE/"audit-public.py"))
A = MODULE["PublicAudit"]
R = stat.S_IFREG | 0o644
X = stat.S_IFREG | 0o755
L = stat.S_IFLNK | 0o777
D = stat.S_IFDIR | 0o700
SECRET = stat.S_IFREG | 0o600
LIB, LICENSE, ZOO = (MODULE[key] for key in ("LIB", "LICENSE", "ZOO"))
# Deliberately use harmless synthetic bytes instead of putting a runtime,
# vendor header or its distribution artifacts into the test source tree.
FIXTURES = {LIB: b"synthetic runtime", LICENSE: b"synthetic notice", ZOO: b"synthetic model notice"}


def filler():
    return {f"usr/share/fixture/{n}": (R, b"data") for n in range(104)}


def accounts(template=False):
    items = filler()
    items.update({
        "etc/passwd": (R, b"root:x:0:0::/root:/bin/sh\nservice:x:1:1::/nonexistent:/bin/false\n"),
        "etc/shadow": (SECRET, (b"root:*" if template else b"root:!")+b":20000:0:99999:7:::\nservice:*:20000:0:99999:7:::\n"),
        "etc/gshadow": (SECRET, b"root:*::\nservice:!::\n"),
        "etc/machine-id": (R,b""),
        "etc/resolv.conf": (R,b""),
        "var/lib/dbus/machine-id": (L,b"/etc/machine-id"),
    })
    return items


def ct(items):
    out = io.BytesIO()
    with tarfile.open(fileobj=out,mode="w") as t:
        for name,(mode,data) in items.items():
            entry = tarfile.TarInfo("./"+name)
            entry.mode = stat.S_IMODE(mode)
            if stat.S_ISLNK(mode):
                entry.type = tarfile.SYMTYPE
                entry.linkname = data.decode()
                t.addfile(entry)
            else:
                entry.size = len(data)
                t.addfile(entry,io.BytesIO(data))
    return subprocess.run(["zstd","-q","-c"],input=out.getvalue(),stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL,check=True,timeout=10).stdout


def cpio(items):
    out = bytearray()
    for ino,(name,(mode,data)) in enumerate([*items.items(),("TRAILER!!!",(0,b""))],1):
        filename = name.encode()+b"\0"
        fields = (ino,mode,0,0,1,0,len(data),0,0,0,0,len(filename),0)
        out += b"070701"+b"".join(f"{v:08x}".encode() for v in fields)+filename
        out += b"\0"*((-len(out))%4)+data
        out += b"\0"*((-len(out))%4)
    return bytes(out)


def system(edition, src):
    items = accounts()
    items.update({
        "etc/hostname": (R, ("r76s-"+edition+"\n").encode()),
        "etc/r76s/edition": (R, edition.encode()),
        "etc/r76s/image-revision": (R, b"13\n"),
        MODULE["PUBLIC"]: (R, b"R13-RC7.1\n"),
        MODULE["MARKER"]: (SECRET,b""),
        MODULE["LINK"]: (L,b"../r76s-enroll.service"),
        MODULE["WEB_LINK"]: (L,b"../r76s-enroll-web.service"),
        "usr/share/man/man5/authorized_keys.5.gz": (L,b"../man8/sshd.8.gz"),
        "root/.ssh": (D,b""),
    })
    for key, payload in FIXTURES.items():
        items[key] = (R,payload)
    for key, contents in src.items():
        items[key] = (X if key in (MODULE["GETTY"], MODULE["ENTRY"], MODULE["SETUP"], MODULE["WEB_ENTRY"]) else R,
                      contents)
    for path in ("etc/systemd/system/r76s-keys.service", "etc/systemd/system/r76s-hostid.service",
                 "usr/local/libexec/r76s/hostid"):
        items[path] = (X if path.startswith("usr/") else R, (MODULE["ROOT"]/"overlay/common"/path).read_bytes())
    for name in ("r76s-keys", "r76s-hostid", "r76s-grow", "ssh"):
        items["etc/systemd/system/multi-user.target.wants/"+name+".service"] = (L, ("../"+name+".service").encode())
    if edition == "pve":
        # Simulate the documented distribution keyring exception, without actual keys.
        inert = b"fixture\n"
        items["etc/systemd/system/multi-user.target.wants/r76s-pve-init.service"] = (L,b"../r76s-pve-init.service")
        items["usr/share/fixture/authorized_keys"] = (R,inert)
        items["var/lib/dpkg/info/proxmox-enterprise-support-keyring.md5sums"] = (
            R,hashlib.md5(inert).hexdigest().encode()+b"  usr/share/fixture/authorized_keys\n")
        items["boot/initrd.img-fixture"] = (R,cpio(filler()))
        items["etc/r76s/template"] = (R,b"fixture-3_arm64.tar.zst")
        items["var/lib/vz/template/cache/fixture-3_arm64.tar.zst"] = (R,ct(accounts(True)))
    return items


def evaluate(data,edition):
    check = A(edition,MODULE["SYSTEM"])
    for path,(mode,raw) in data.items():
        check.visit(path,mode,len(raw),lambda raw=raw:raw)
    return {row["scope"]:row["findings"] for row in check.finish()}


def main():
    if not __debug__:
        raise SystemExit("assertions required")
    MODULE["selftest"]()
    templates, blank = MODULE["sources"]()
    assert len(templates) == 12 and len(blank) == 512 and len(MODULE["fat_names"]()) == 31
    assert MODULE["LINKS"] == {
        "etc/systemd/system/multi-user.target.wants/r76s-enroll.service":b"../r76s-enroll.service",
        "etc/systemd/system/multi-user.target.wants/r76s-enroll-web.service":b"../r76s-enroll-web.service",
    }
    for name, expected in {
            "etc/systemd/system/r76s-enroll-web.service":"web/r76s-enroll-web.service",
            "usr/local/libexec/r76s/first-web":"web/first-web",
            "usr/local/libexec/r76s/index.html":"web/index.html",
            "usr/local/libexec/r76s/enroll.js":"web/enroll.js",
            "usr/local/libexec/r76s/k1.py":"installer/k1.py"}.items():
        assert name in templates and MODULE["SOURCES"][name] == expected
    base = MODULE["BaseAudit"].visit.__globals__
    assert base["Audit"] is MODULE["BaseAudit"]
    assert MODULE["PAYLOAD"] == {
        "usr/local/lib/librknnrt.so": "4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0",
        "usr/share/doc/r76s-media/RKNN-LICENSE": "d005b4a9a787ac1023fc7d353d9f263047e892b4edb9207303915e4a29b93c8e",
        "usr/share/doc/r76s-media/model-zoo-LICENSE": "c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4",
    }
    fixture_hashes = {name:hashlib.sha256(payload).hexdigest() for name,payload in FIXTURES.items()}
    with MODULE["policy"](templates):
        # A complete synthetic filesystem is rejected by all three real digests.
        assert evaluate(system("debian", templates),"debian")["root"]["rknn-payload-mismatch"] == 3
    with MODULE["policy"](templates), patch.dict(MODULE["PAYLOAD"], fixture_hashes):
        assert base["Audit"] is A
        both = {ed:system(ed,templates) for ed in ("debian","pve")}
        assert evaluate(both["debian"],"debian") == {"root":{}}
        clean = both["pve"]
        assert evaluate(clean,"pve") == {"root":{}, "template":{}, "initrd":{}}
        ctpath = "var/lib/vz/template/cache/fixture-3_arm64.tar.zst"
        for target in FIXTURES:
            for edition, data in both.items():
                missing = {path:item for path,item in data.items() if path != target}
                assert evaluate(missing,edition)["root"]["required-offline-rknn"]
                duplicate = A(edition,MODULE["SYSTEM"])
                for path,payload in FIXTURES.items():
                    duplicate.visit(path,R,len(payload),lambda payload=payload:payload)
                val = FIXTURES[target]
                duplicate.visit(target,R,len(val),lambda:val)
                duplicate.finish()
                assert duplicate.bad["required-offline-rknn"]
        cases = [
            ("root",MODULE["WEB_LINK"],L,b"../r76s-enroll.service","enroll-link"),
            ("root",MODULE["WEB_LINK"],R,b"../r76s-enroll-web.service","enroll-link"),
            ("root",MODULE["WEB_ENTRY"],R,templates[MODULE["WEB_ENTRY"]],"first-login-not-executable"),
            ("root","usr/local/libexec/r76s/k1.py",L,b"index.html","enrollment-file-type"),
            ("root","usr/share/man/man5/authorized_keys.5.gz",R,b"../man8/sshd.8.gz","ssh-key-or-host-state"),
            ("root","usr/share/man/man5/authorized_keys.5.gz",L,b"../man8/other.8.gz","ssh-key-or-host-state"),
            ("root","usr/share/man/man7/authorized_keys.5.gz",L,b"../man8/sshd.8.gz","ssh-key-or-host-state"),
            ("root",LIB,R,b"wrong","rknn-payload-mismatch"),
            ("root",LICENSE,L,b"../other","rknn-payload-mismatch"),
            ("root",ZOO,R,b"wrong","rknn-payload-mismatch"),
            ("root","usr/share/fixture/renamed",R,FIXTURES[LIB],"proprietary-rknn-bytes"),
            ("root","usr/lib/symlink",L,LIB.encode(),"proprietary-rknn-payload"),
            ("root","usr/bin/librknnrt.so",R,FIXTURES[LIB],"proprietary-rknn-payload"),
            ("root","usr/local/sbin/r76s-install-rknn",X,b"", "unexpected-rknn-installer"),
            ("template",ctpath,R,ct({**accounts(True), LIB:(R,FIXTURES[LIB])}), "proprietary-rknn-payload"),
            ("template",ctpath,R,ct({**accounts(True), "usr/lib/fixture":(R,FIXTURES[LIB])}), "proprietary-rknn-bytes"),
            ("initrd","boot/initrd.img-fixture",R,cpio({**filler(), LIB:(R,FIXTURES[LIB])}), "proprietary-rknn-payload"),
            ("root","etc/ssh/sshd_config",R,b"AuthorizedKeysFile /usr/share/fixture/authorized_keys\n","active-support-login"),
            ("root","usr/share/fixture/authorized_keys",R,b"changed\n","untracked-support-login-file"),
            ("root","etc/group-",R,b"", "account-backup"),
            ("root","etc/ssh/r76s-owner.pub",R,b"","preconfigured-owner"),
            ("root","etc/shadow",SECRET,accounts(True)["etc/shadow"][1],"public-root-lock"),
            ("root","root/.ssh/subdir",D,b"","ssh-user-state"),
            ("template",ctpath,R,ct({**accounts(True),"usr/include/rknn_api.h":(R,b"")}),"proprietary-rknn-payload"),
            ("template",ctpath,R,ct({**accounts(True),"etc/ssh/r76s-root.pub":(R,b"")}),"preconfigured-owner"),
            ("template",ctpath,R,ct({**accounts(True),"etc/shadow":(SECRET,b"root:!$:20000:0:99999:7:::\n")}),
             "residual-login-material"),
            ("initrd","boot/initrd.img-fixture",R,cpio({**filler(),"usr/lib/librknnrt.so":(R,b"")}),
             "proprietary-rknn-payload"),
            ("initrd","boot/initrd.img-fixture",R,cpio({**filler(),"etc/ssh/ssh_host_rsa_key":(R,b"")}),
             "ssh-key-or-host-state"),
        ]
        for scope,path,mode,raw,key in cases:
            result = evaluate({**clean,path:(mode,raw)},"pve")
            assert result[scope].get(key), (scope,key)
        for path in templates:
            bad = {**clean,path:(X,b"changed\n")}
            assert evaluate(bad,"pve")["root"]["enrollment-file-mismatch"]
        assert evaluate(clean,"pve") == {"root":{}, "template":{}, "initrd":{}}
    assert base["Audit"] is MODULE["BaseAudit"]
    assert MODULE["PAYLOAD"][LIB] != fixture_hashes[LIB]
    print("PASS Debian/PVE synthetic audits, CT and initrd recursion, web and console enrollment, offline runtime and notices,",
          1+2*len(FIXTURES)*len(both)+len(cases)+len(templates), "additional rejection controls")


if __name__ == "__main__":
    main()
