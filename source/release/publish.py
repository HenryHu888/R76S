#!/usr/bin/env python3
"""Export only the four verified board images and their current checksums."""
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile

VERSION = 'R13-RC7.1'
PRODUCTS = {'debian': 'Debian', 'pve': 'PVE'}


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def digest(file):
    require(file.is_file() and not file.is_symlink(), f'Expected a regular file: {file}')
    with file.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def description(file):
    return {'bytes': file.stat().st_size, 'sha256': digest(file)}


def expected(root, filename, raw=False):
    file = root / ('SHA256SUMS.raw' if raw else 'SHA256SUMS')
    hashes = [line.split()[0] for line in file.read_text().splitlines()
              if len(line.split()) == 2 and line.split()[1] == filename]
    require(len(hashes) == 1 and re.fullmatch('[0-9a-f]{64}', hashes[0]), f'Bad checksum for {filename}')
    return hashes[0]


def copy(file, destination, raw=False):
    out = destination / file.name
    require(not out.exists() and not file.is_symlink() and file.is_file(), 'Unsafe file name')
    h = expected(file.parent, file.name, raw)
    with file.open('rb') as src, out.open('xb') as dst:
        shutil.copyfileobj(src, dst, 4 << 20)
    data = description(out)
    require(h == data['sha256'], f'Export mismatch: {file.name}')
    print('Verified', file.name, h, flush=True)
    return {'file': file.name, **data}


def records(table):
    return ''.join(f'{table[name]}  {name}\n' for name in sorted(table))


def export(base, out):
    src = base / 'images'
    data = base / 'release' / VERSION
    loader = base / 'stage' / 'loader'
    meta = dict(board='FriendlyElec NanoPi R76S', soc='RK3576', arch='arm64', version=VERSION,
                image_revision=13, boot={'default': 'stock'}, kernels={}, images={}, installers={})
    raw_hashes = {}
    hashes = {}
    for name in ('idbloader.img', 'u-boot.itb'):
        meta['boot'][name] = description(loader / name)
    for e, product in PRODUCTS.items():
        conf = src / (e + '-root') / 'etc' / 'r76s'
        boot = src / (e + '-boot')
        menu = boot / 'extlinux/extlinux.conf'
        require((conf / 'public-release').read_text().strip() == VERSION and
                (conf / 'edition').read_text().strip() == e and
                menu.read_text().startswith('DEFAULT stock\n') and VERSION in menu.read_text(),
                f'Inconsistent version or profile: {e}')
        packages = dict(x.split('\t') for x in (conf / 'packages.tsv').read_text().splitlines())
        require(packages['base-files'].startswith('13.8+') and
                (e == 'debian' or packages['pve-manager'] == '9.3.1'), 'Different distribution version')
        for k in ('lts', 'bsp'):
            root = boot / k
            files = {p.name: description(p) for p in [root / 'Image', *sorted(root.glob('*.dtb'))]}
            kernel = {'release': (root / 'version.txt').read_text().strip(), 'files': files}
            require(meta['kernels'].setdefault(k, kernel) == kernel, 'Inconsistent kernel payload')
        stem = f'NanoPi-R76S-{VERSION}-{product}'
        tf = data / (stem + '-TF.img.xz')
        installer = data / 'installers' / e / (stem + '-Installer.img')
        raw = src / (e + '.img')
        part = (src / (e + '.partuuid')).read_text().strip()
        require(part == (conf / 'root-partuuid').read_text().strip(), 'PARTUUID mismatch')
        raw_hashes[tf.stem] = expected(data, tf.stem, raw=True)
        require(digest(raw) == raw_hashes[tf.stem], f'Raw disk changed: {e}')
        disk = copy(tf, out)
        disk.update(system='Debian 13.8' if e == 'debian' else 'Proxmox VE 9.3.1',
                    raw_sha256=raw_hashes[tf.stem], raw_bytes=raw.stat().st_size,
                    root_partuuid=part, extlinux_sha256=digest(menu), packages_sha256=digest(conf / 'packages.tsv'))
        meta['images'][e] = disk
        card = copy(installer, out, raw=True)
        meta['installers'][e] = {**card, 'payload_sha256': disk['sha256']}
        hashes[tf.name] = disk['sha256']
        hashes[installer.name] = raw_hashes[installer.name] = card['sha256']
    (out / 'manifest.json').write_text(json.dumps(meta, indent=2, ensure_ascii=False) + '\n')
    (out / 'SHA256SUMS.raw').write_text(records(raw_hashes))
    for name in ('manifest.json', 'SHA256SUMS.raw'):
        hashes[name] = digest(out / name)
    (out / 'SHA256SUMS').write_text(records(hashes))


def main():
    if len(sys.argv) != 3:
        raise SystemExit('Usage: publish.py <isolated build directory> <new release directory>')
    base = Path(sys.argv[1]).resolve(strict=True)
    dest = Path(sys.argv[2]).absolute()
    require(dest.name == VERSION and not dest.exists() and not dest.is_symlink(), 'Use a new version directory')
    with tempfile.TemporaryDirectory(dir=dest.parent, prefix='.r76s-') as temp:
        out = Path(temp) / VERSION
        out.mkdir()
        export(base, out)
        require(not dest.exists(), 'Output already exists')
        out.rename(dest)


if __name__ == '__main__':
    main()
