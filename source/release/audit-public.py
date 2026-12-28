#!/usr/bin/python3 -IB
"""Offline R13-RC7.1 public raw-image audit. No mounting, writes or execution of image content."""
import argparse
from collections import Counter
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import stat
import sys

RELEASE = Path(__file__).resolve().parent
ROOT = RELEASE.parent
CLEAN = runpy.run_path(str(ROOT / "tests/clean-r13"))
BaseAudit = CLEAN["Audit"]
SYSTEM, TEMPLATE, INITRD = (CLEAN[k] for k in ("SYSTEM", "TEMPLATE", "INITRD"))
M = CLEAN["M"]
require = CLEAN["require"]
program = CLEAN["program"]
STAGE = "arguments"
VERSION = b"R13-RC7.1"
UNIT = "etc/systemd/system/r76s-enroll.service"
LINK = "etc/systemd/system/multi-user.target.wants/r76s-enroll.service"
WEB_LINK = "etc/systemd/system/multi-user.target.wants/r76s-enroll-web.service"
WEB_UNIT = "etc/systemd/system/r76s-enroll-web.service"
WEB_ENTRY = "usr/local/libexec/r76s/first-web"
LINKS = {LINK: b"../r76s-enroll.service", WEB_LINK: b"../r76s-enroll-web.service"}
MARKER = "etc/r76s/unenrolled"
PUBLIC = "etc/r76s/public-release"
ENTRY = "usr/local/libexec/r76s/first-login"
SETUP = "usr/local/libexec/r76s/r76s-setup.py"
GETTY = "usr/local/libexec/r76s/r76s-getty"
OWNER = "etc/ssh/sshd_config.d/05-r76s-owner.conf"
SOURCES = {
    WEB_UNIT: "web/r76s-enroll-web.service",
    WEB_ENTRY: "web/first-web",
    "usr/local/libexec/r76s/index.html": "web/index.html",
    "usr/local/libexec/r76s/enroll.js": "web/enroll.js",
    "usr/local/libexec/r76s/k1.py": "installer/k1.py",
    GETTY: "r76s-getty",
    OWNER: "05-r76s-owner.conf",
    UNIT: "r76s-enroll.service",
    ENTRY: "first-login",
    SETUP: "r76s-setup.py",
    "etc/systemd/system/getty@tty1.service.d/20-r76s-enroll.conf": "console.conf",
    "etc/systemd/system/serial-getty@ttyS0.service.d/20-r76s-enroll.conf": "console.conf",
}
REQUIRED = frozenset(SOURCES) | frozenset(LINKS) | {PUBLIC, MARKER}
# Upstream payloads from config/sources.lock. Check byte-identical copies
# under changed names as well as the original paths, headers and symlinks.
LIB = "usr/local/lib/librknnrt.so"
LICENSE = "usr/share/doc/r76s-media/RKNN-LICENSE"
ZOO = "usr/share/doc/r76s-media/model-zoo-LICENSE"
PAYLOAD = {
    LIB: "4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0",
    LICENSE: "d005b4a9a787ac1023fc7d353d9f263047e892b4edb9207303915e4a29b93c8e",
    ZOO: "c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4",
}
HEADERS = {
    "2d4160cd868efd7b83a72587e411c16d6972da5876e067bd73665cea778ce666",
    "af5983da0ca244ca31dc3162aa683322b0285531196c7a770f29cd2e3b8ccaa6",
    "aaadd9a7118de30a06b222996b6731db77095d00f5931a7a98c83a67f14a4d42",
}
RKFILE = re.compile(r"^(?:librknn(?:rt|_?api)?\.(?:so|a)|rknn(?:_[-\w]+)?\.h(?:pp)?)(?:$|[.~-])", re.I)
SSHFILE = re.compile(r"^(?:ssh_host_.*|id_(?:rsa|dsa|ecdsa|ed25519|ecdsa_sk|ed25519_sk|xmss)(?:\..*)?|"
                     r"known_hosts(?:\..*)?|authorized_(?:keys2?|principals)(?:\..*)?|ssh_known_hosts2?)$", re.I)


def blank_cfg():
    data = runpy.run_path(str(RELEASE/"r76s-setup.py"))["blank"]()
    require(isinstance(data, (bytes, bytearray)) and len(data) == 512)
    return bytes(data)


def sources():
    """Load trusted source tree only. Never execute a helper taken from an image."""
    for name in set(SOURCES.values()):
        p = RELEASE / name
        require(p.resolve() == p and p.is_file() and 0 < p.stat().st_size <= M)
    templates = {key: (RELEASE / name).read_bytes() for key, name in SOURCES.items()}
    return templates, blank_cfg()


class PublicAudit(BaseAudit):
    """Require an unclaimed owner account on a public image."""
    source_bytes = None

    def __init__(self, edition, scope):
        super().__init__(edition, scope)
        self.files = Counter()
        self.locked = False
        self.root_checks = 0
        self.shadow_accounts = set()
        self.passwd_accounts = set()

    def check(self, condition, key):
        if key == "missing-provisioned-login" and self.scope == SYSTEM:
            self.root_checks += 1
            return super().check(self.locked, "public-root-lock")
        return super().check(condition, key)

    def accounts(self, name, data):
        entries = [line.split(b":") for line in data.splitlines()]
        length = {"etc/passwd": 7, "etc/shadow": 9, "etc/gshadow": 4}[name]
        if not entries or not all(len(row) == length and row[0] for row in entries):
            self.bad["account-syntax"] += 1
            return
        users = {row[0] for row in entries}
        self.check(len(users) == len(entries), "duplicate-account")
        if name == "etc/passwd":
            self.passwd_accounts = users
        elif name == "etc/shadow":
            self.shadow_accounts = users
            self.locked = [r[1] for r in entries if r[0] == b"root"] == [b"!"]
            self.check(all(re.fullmatch(rb"[!*]+", r[1]) for r in entries), "residual-login-material")
        else:
            self.check(all(re.fullmatch(rb"[!*]*", r[1]) for r in entries), "residual-group-password")

    def visit(self, name, mode, size, read):
        reg = stat.S_ISREG(mode)
        link = stat.S_ISLNK(mode)
        directory = stat.S_ISDIR(mode)
        leaf = name.rsplit("/", 1)[-1]
        if self.scope == SYSTEM and name in REQUIRED:
            self.files[name] += 1
            if name in LINKS:
                self.check(link and read() == LINKS[name], "enroll-link")
            elif not reg or size > M:
                self.bad["enrollment-file-type"] += 1
            else:
                self.check(not mode & 0o6022, "enrollment-unsafe-mode")
                if name in SOURCES:
                    self.check(size > 0 and read() == self.source_bytes[name], "enrollment-file-mismatch")
                    if name in (ENTRY, GETTY, WEB_ENTRY):
                        self.check(bool(mode & 0o100), "first-login-not-executable")
                elif name == PUBLIC:
                    self.check(read() == VERSION+b"\n", "public-release-version")
                elif name == MARKER:
                    self.check(size == 0, "unenrolled-marker")
        if name in ("etc/passwd", "etc/shadow", "etc/gshadow"):
            self.files[name] += 1
            if reg and 0 < size <= M:
                self.accounts(name, read())
            else:
                self.bad["account-file-type"] += 1
        if re.fullmatch(r"etc/ssh/r76s-[^/]+\.pub", name):
            self.bad["preconfigured-owner"] += 1
        if name == "root/.ssh":
            self.check(directory, "ssh-directory-type")
        if name.startswith("root/.ssh/") or (not directory and ".ssh" in name.split("/")):
            self.bad["ssh-user-state"] += 1
        # Retain the baseline PVE vendor keyring whitelist. Its dpkg checksums
        # and lack of SSH activation are both checked by BaseAudit.
        vendor = (self.edition == "pve" and self.scope == SYSTEM and reg and name.startswith("usr/share/")
                  and leaf == "authorized_keys")
        # Debian OpenSSH ships this exact alias to the sshd(8) manual.
        # A regular file or a different symlink at that path must still fail.
        manual = (name == "usr/share/man/man5/authorized_keys.5.gz" and link
                  and read() == b"../man8/sshd.8.gz")
        if not directory and SSHFILE.fullmatch(leaf) and not (vendor or manual):
            self.bad["ssh-key-or-host-state"] += 1
        # The system ships one approved offline runtime plus both licenses.
        # Template and initrd receive no runtime, proprietary headers or installer.
        target = os.fsdecode(read()).rsplit("/",1)[-1] if link else ""
        if any(item.lower().startswith("r76s-install-rknn") for item in (leaf,target)):
            self.bad["unexpected-rknn-installer"] += 1
        if self.scope == SYSTEM and name in PAYLOAD:
            self.files[name] += 1
            self.check(reg and not mode & 0o6022 and 0 < size <= 32*M and
                       hashlib.sha256(read()).hexdigest() == PAYLOAD[name], "rknn-payload-mismatch")
        else:
            if (RKFILE.match(leaf) or RKFILE.match(target) or name.startswith("usr/local/include/rknn/") or
                    leaf in ("RKNN-LICENSE", "model-zoo-LICENSE")):
                self.bad["proprietary-rknn-payload"] += 1
            if reg and 0 < size <= 32*M:
                # The CT .deb archive is a different artifact inspected by the
                # release packager. Check all file payloads here, including copies
                # renamed outside the usual installation and include directories.
                data = read()
                fingerprint = hashlib.sha256(data).hexdigest()
                if fingerprint in HEADERS or fingerprint == PAYLOAD[LIB]:
                    self.bad["proprietary-rknn-bytes"] += 1
                read = lambda data=data: data
        super().visit(name, mode, size, read)

    def finish(self):
        if self.scope == SYSTEM:
            self.check(all(self.files[k] == 1 for k in PAYLOAD), "required-offline-rknn")
            self.check(all(self.files[k] == 1 for k in REQUIRED), "required-public-enrollment")
            self.check(self.locked and self.root_checks == 1, "public-root-policy")
        if self.scope != INITRD:
            self.check(self.files["etc/passwd"] == self.files["etc/shadow"] == 1, "account-file-count")
            self.check(self.passwd_accounts == self.shadow_accounts, "account-set-mismatch")
        rows = super().finish()
        rows[0].update(public_release=VERSION.decode(), vendor_keyring_entries=len(self.keys))
        return rows


@contextmanager
def policy(templates):
    # The inherited CT and initrd walkers instantiate Audit through their
    # own module globals. Install this policy there within the replay only.
    namespace = BaseAudit.visit.__globals__
    prior = namespace["Audit"], PublicAudit.source_bytes
    namespace["Audit"], PublicAudit.source_bytes = PublicAudit, templates
    try:
        yield
    finally:
        namespace["Audit"], PublicAudit.source_bytes = prior


def fat_names():
    expected = {"R76S13.ID", "README.txt", "R76S.CFG", "bsp/", "extlinux/", "lts/", "extlinux/extlinux.conf"}
    for flavour in ("bsp", "lts"):
        expected.update({flavour+"/Image", flavour+"/version.txt"})
        for variant in (("", "-open", "-stock") if flavour == "lts" else ("",)):
            for header in ("", "-header-gpio", "-header-uart6", "-header-i2c4", "-header-spi3"):
                expected.add(flavour+"/rk3576-nanopi-r76s"+variant+header+".dtb")
    return expected


def check_fat(audit, files, read, blank):
    expected = fat_names()
    audit.check(len(files) == len(expected) and set(files) == expected, "unexpected-boot-asset")
    audit.check(read("extlinux/extlinux.conf").startswith(b"DEFAULT stock\n"), "stock-boot")
    audit.check(read("R76S13.ID") == b"R76S-R13\n", "release-marker")
    payload = read("R76S.CFG") if "R76S.CFG" in files else None
    audit.check(len(blank) == 512 and payload == blank, "public-config-not-blank")


def audit_image(base, edition, blank):
    global STAGE
    image = base / "images" / (edition+".img")
    before = image.lstat()
    require(image.resolve() == image and stat.S_ISREG(before.st_mode))
    STAGE = "partition-layout"
    card = runpy.run_path(str(ROOT/"scripts/r76s-tf"))
    with image.open("rb") as raw:
        require(card["validate"](raw, before.st_size) == "R76S_ROOT")
    STAGE = "fat"
    disk = str(image)+"@@16777216"
    files = [p.removeprefix("::/") for p in program("mdir","-a","-b","-s","-i",disk,"::/").decode().splitlines()]
    audit = PublicAudit(edition, SYSTEM)
    check_fat(audit, files, lambda name: program("mtype", "-i", disk, "::/"+name), blank)
    STAGE = "ext4"
    fs = CLEAN["Ext4"](image, 528*M)
    try:
        for entry in fs.walk():
            audit.visit(*entry)
    finally:
        fs.finish()
    after = image.lstat()
    require((before.st_dev, before.st_ino, before.st_mtime_ns, before.st_size) ==
            (after.st_dev, after.st_ino, after.st_mtime_ns, after.st_size))
    rows = audit.finish()
    rows[0]["fat_entries"] = len(files)
    return rows


def selftest():
    """Exercise the inherited controls and the public-only policy in memory."""
    CLEAN["selftest"]()
    blank = blank_cfg()
    fixture = {name: b"fixture\n" for name in SOURCES}
    regular = stat.S_IFREG | 0o644
    executable = stat.S_IFREG | 0o755
    symlink = stat.S_IFLNK | 0o777
    protected = stat.S_IFREG | 0o600
    shadow = b"root:!:20000:0:99999:7:::\n"
    passwd = b"root:x:0:0::/root:/bin/sh\n"
    md = {PUBLIC: (regular, VERSION+b"\n"), MARKER: (regular,b""),
          LINK: (symlink, b"../r76s-enroll.service"), "etc/shadow": (protected, shadow),
          WEB_LINK: (symlink, b"../r76s-enroll-web.service"),
          "usr/share/man/man5/authorized_keys.5.gz": (symlink, b"../man8/sshd.8.gz"),
          "etc/passwd": (regular, passwd), "root/.ssh": (stat.S_IFDIR|0o700,b"")}
    md.update({k: (executable if k in (ENTRY,SETUP,GETTY,WEB_ENTRY) else regular, data) for k,data in fixture.items()})

    def exercise(entries):
        p = PublicAudit("debian",SYSTEM)
        for name,(mode,raw) in entries.items():
            p.visit(name,mode,len(raw),lambda raw=raw:raw)
        return p

    with policy(fixture):
        pos = exercise(md)
        require(not pos.bad and pos.locked and pos.root_checks == 1)
        # finish() also reports intentionally missing unrelated system files.
        pos.finish()
        require(pos.bad["required-offline-rknn"] == 1)
        require(not ({"public-root-policy", "required-public-enrollment", "account-set-mismatch"} & pos.bad.keys()))
        rejected = [
            ("etc/shadow", protected, shadow.replace(b"!", b""), "public-root-lock"),
            ("etc/shadow", protected, shadow.replace(b"!", b"*"), "public-root-lock"),
            ("etc/shadow", protected, shadow.replace(b"!", b"!!"), "public-root-lock"),
            ("etc/shadow", protected, shadow.replace(b"!", b"!$"), "residual-login-material"),
            ("etc/shadow", protected, shadow.replace(b"!", b"$"), "public-root-lock"),
            ("etc/shadow", protected, shadow+shadow, "root-account-count"),
            ("etc/shadow", protected, shadow+b"test:$:20000:0:99999:7:::\n", "unexpected-enabled-login"),
            ("etc/shadow", regular, shadow, "account-file-permissions"),
            ("etc/gshadow", protected, b"test:$::\n", "residual-group-password"),
            ("root/.ssh/authorized_keys", regular, b"", "ssh-user-state"),
            ("root/.ssh/config", regular, b"", "ssh-user-state"),
            ("root/.ssh", symlink, b"/run", "ssh-directory-type"),
            ("etc/ssh/ssh_host_ed25519_key.pub", regular, b"", "ssh-key-or-host-state"),
            ("etc/ssh/r76s-root.pub", regular, b"", "preconfigured-owner"),
            ("usr/share/man/man5/authorized_keys.5.gz", regular, b"../man8/sshd.8.gz", "ssh-key-or-host-state"),
            ("usr/share/man/man5/authorized_keys.5.gz", symlink, b"../man8/other.8.gz", "ssh-key-or-host-state"),
            ("usr/share/man/man7/authorized_keys.5.gz", symlink, b"../man8/sshd.8.gz", "ssh-key-or-host-state"),
            (GETTY, regular, fixture[GETTY], "first-login-not-executable"),
            (OWNER, regular, b"altered", "enrollment-file-mismatch"),
            (ENTRY, regular, fixture[ENTRY], "first-login-not-executable"),
            (SETUP, regular, b"", "enrollment-file-mismatch"),
            (UNIT, regular, b"altered", "enrollment-file-mismatch"),
            (MARKER, regular, b"unexpected", "unenrolled-marker"),
            (PUBLIC, regular, VERSION, "public-release-version"),
            (LINK, symlink, b"/dev/null", "enroll-link"),
            (LINK, regular, md[LINK][1], "enroll-link"),
            (WEB_LINK, regular, md[WEB_LINK][1], "enroll-link"),
            (WEB_LINK, symlink, md[LINK][1], "enroll-link"),
            (WEB_UNIT, regular, b"altered", "enrollment-file-mismatch"),
            (WEB_ENTRY, regular, fixture[WEB_ENTRY], "first-login-not-executable"),
            (LIB, regular, b"", "rknn-payload-mismatch"),
            (LIB, regular, b"altered", "rknn-payload-mismatch"),
            (LIB, symlink, b"copy", "rknn-payload-mismatch"),
            (LICENSE, regular, b"altered", "rknn-payload-mismatch"),
            (ZOO, regular, b"altered", "rknn-payload-mismatch"),
            ("usr/bin/librknnrt.so", regular, b"unexpected", "proprietary-rknn-payload"),
            ("usr/local/sbin/r76s-install-rknn", executable, b"fixture", "unexpected-rknn-installer"),
            ("usr/lib/librknnrt.so.2", symlink, b"old", "proprietary-rknn-payload"),
            ("usr/include/rknn_custom_op.h", regular, b"", "proprietary-rknn-payload"),
            ("usr/local/include/rknn/rknn_matmul_api.h", regular, b"", "proprietary-rknn-payload"),
            ("opt/link", symlink, b"/usr/local/lib/librknnrt.so", "proprietary-rknn-payload"),
        ]
        for name,mode,value,reason in rejected:
            require(exercise({name:(mode,value)}).bad[reason] > 0)
        for key in REQUIRED:
            obj = exercise({k:v for k,v in md.items() if k != key})
            obj.finish()
            require(obj.bad["required-public-enrollment"])
        data = {"extlinux/extlinux.conf":b"DEFAULT stock\n", "R76S13.ID":b"R76S-R13\n","R76S.CFG":blank}
        names = list(fat_names())
        intact = PublicAudit("pve", SYSTEM)
        check_fat(intact,names,data.get,blank)
        require(not intact.bad)
        changed = blank[:-1]+bytes([blank[-1]^1])
        cases = [(names+["extra"],blank), (names+["R76S.CFG"],blank),
                 ([x for x in names if x != "R76S.CFG"],blank), (names,changed), (names,blank[:-1])]
        for listing, cfg in cases:
            obj = PublicAudit("pve",SYSTEM)
            check_fat(obj,listing,dict(data, **{"R76S.CFG":cfg}).get,blank)
            require(obj.bad)
    print("PASS R13-RC7.1 public policy controls",len(rejected)+len(REQUIRED)+len(cases),"rejections")


def checked_base(path):
    base = path.resolve(strict=True)
    require(base.is_dir() and (base.is_relative_to("/build") or base.is_relative_to("/dev/shm")))
    return base


def main():
    global STAGE
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("edition", nargs="?", choices=("debian","pve","both"), default="both")
    cli.add_argument("--base", type=Path, default=Path("/build"), help="parent of images/ under /build or /dev/shm")
    cli.add_argument("--selftest", action="store_true", help="only run in-memory controls")
    args = cli.parse_args()
    STAGE = "controls"
    selftest()
    if args.selftest:
        return 0
    STAGE = "trusted-sources"
    templates, blank = sources()
    base = checked_base(args.base)
    rows = []
    with policy(templates):
        for edition in (("debian","pve") if args.edition == "both" else (args.edition,)):
            checks = audit_image(base, edition, blank)
            rows.extend(checks)
            for row in checks:
                print(json.dumps(row,sort_keys=True), flush=True)
    if any(row["findings"] for row in rows):
        print("FAIL R13-RC7.1 public image hygiene")
        return 1
    print("PASS R13-RC7.1 public image hygiene")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("FAIL public image audit incomplete during",STAGE,type(exc).__name__,file=sys.stderr)
        sys.exit(2)
