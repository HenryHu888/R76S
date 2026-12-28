#!/bin/bash
set -euo pipefail
export LC_ALL=C
umask 022
[[ $# == 2 && $EUID == 0 ]] || { echo 'Usage in the ARM builder: bash release/installer/build.sh BASE debian|pve' >&2; exit 2; }
base=$(realpath -e -- "$1")
edition=$2
[[ ( $edition == pve || $edition == debian ) && ( $base == /build/?* || $base == /dev/shm/?* ) ]]
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
repo=$(cd "$here/../.." && pwd -P)
release=$base/release/R13-RC7.1
dir=$release/installers/$edition
images=$base/images
stage=$base/stage
loader=$stage/loader
for folder in "$release" "$images" "$loader"; do [[ $(realpath -e "$folder") == "$folder" ]]; done
[[ ! -L $release/installers && ! -L $dir ]]
mkdir -p "$dir"
exec 9<"$dir"
flock -n 9 || { echo 'Installer already building' >&2; exit 1; }
product=Debian
if [[ $edition == pve ]]; then product=PVE; fi
out=$dir/NanoPi-R76S-R13-RC7.1-$product-Installer.img
for path in "$out" "$dir/SHA256SUMS.raw"; do
    [[ ! -e $path && ! -L $path ]] || { echo 'Refusing to overwrite an existing installer' >&2; exit 1; }
done
for path in "$images/$edition".{img,filename,partuuid} "$images/$edition-boot/lts/"{Image,rk3576-nanopi-r76s-stock.dtb} \
    "$loader/"{idbloader.img,u-boot.itb} "$release/"{SHA256SUMS,SHA256SUMS.raw}; do
    [[ -f $path && ! -L $path ]]
done
original=$(<"$images/$edition.filename").xz
[[ $original == "NanoPi-R76S-R13-RC7.1-$product-TF.img.xz" ]]
[[ -f $release/$original && ! -L $release/$original ]]
rawsha=$(awk -v n="${original%.xz}" '$2 == n {print $1}' "$release/SHA256SUMS.raw")
xzsha=$(awk -v n="$original" '$2 == n {print $1}' "$release/SHA256SUMS")
[[ $rawsha =~ ^[0-9a-f]{64}$ && $xzsha =~ ^[0-9a-f]{64}$ ]]
rawbytes=$(stat -c %s "$images/$edition.img")
zipbytes=$(stat -c %s "$release/$original")
# 224 MiB headroom for the arm64 runtime and ext4 metadata, rounded to 64 MiB.
rootmb=$(( (zipbytes / 1048576 + 224 + 63) / 64 * 64 ))
(( rootmb >= 1024 && rootmb <= 4096 ))
# Bound concurrent boot files, runtime, FAT and two installer regions.
(( rootmb <= 1792 )) || { echo 'Image exceeds the 4 GiB scratch budget' >&2; exit 1; }
tmp=$(mktemp -d "$dir/.installer.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
cd "$tmp"
img="$PWD/install.img"
fat="$PWD/boot.vfat"
ext="$PWD/installer.ext4"
root="$PWD/root"
mkdir -p boot/{extlinux,lts} root/{boot/firmware,opt,dev,etc,usr/{bin,lib},sbin,run,proc,sys,tmp}
ln -s usr/lib "$root/lib"
ln -s usr/bin "$root/bin"
ln -s /proc/self/mounts "$root/etc/mtab"
touch "$root/etc/fstab"
cp -a /usr/lib/python3.13 "$root/usr/lib"
find "$root/usr/lib/python3.13" -type d -name __pycache__ -prune -exec rm -rf '{}' +
bins=(/usr/bin/{mount,umount,findmnt,lsblk,python3.13})
cp -L "${bins[@]}" "$root/usr/bin"
chmod 755 "$root"/usr/bin/*
ln -s python3.13 "$root/usr/bin/python3"
ldd "${bins[@]}" /usr/lib/python3.13/lib-dynload/{_hashlib,_lzma,_ctypes,_bz2,_decimal,_ssl}*.so \
  | awk '/=> \//{print $3} $1 ~ /^\/lib/{print $1}' | sort -u | while read -r lib; do
    mkdir -p "$root$(dirname "$lib")"; cp -L "$lib" "$root$lib"
done
install -m644 "$here/slot.py" "$here/k1.py" "$here/../r76s-setup.py" "$root/opt/"
python3 -IB "$here/prepare.py" "$images/$edition.img" "$images/$edition.partuuid" "$rawsha"
install -m755 "$here/installer-init" "$root/sbin/init"
install -m644 "$repo/overlay/common/usr/local/sbin/r76s-emmc" "$root/opt/"
install -Dm755 "$repo/scripts/r76s-tf" "$root/usr/local/libexec/r76s/card-gpt"
printf '{"image":"%s","zipsha":"%s","rawsha":"%s","raw_bytes":%d,"compressed_bytes":%d}\n' \
    "$original" "$xzsha" "$rawsha" "$rawbytes" "$zipbytes" >"$root/opt/release.json"
# /dev/shm is noexec in the builder. Restrict any exec mount to a child-only
# bind of the freshly created runtime, before the large payload is copied.
runner=(bash)
if findmnt -n -o OPTIONS -T "$root" | grep -Eq '(^|,)noexec(,|$)'; then
    runner=(unshare --mount --propagation private bash)
fi
"${runner[@]}" -seu -o pipefail -- "$root" <<'RUNTIME'
root=$1
if findmnt -n -o OPTIONS -T "$root" | grep -Eq '(^|,)noexec(,|$)'; then
    mount --bind "$root" "$root"
    mount -o remount,bind,exec,nodev,nosuid "$root"
fi
chroot "$root" /usr/bin/python3 -IB -c 'import runpy; runpy.run_path("/sbin/init");print("ARM userspace OK")'
chroot "$root" /usr/bin/mount --version | head -1
chroot "$root" /usr/bin/findmnt --version
chroot "$root" /usr/bin/lsblk --version
RUNTIME
cp --reflink=auto "$release/$original" "$root/opt/"
(cd "$root/opt";echo "$xzsha  $original" | sha256sum -c -)
truncate -s "$((145+rootmb))M" "$img"
sgdisk -o -n 1:32768:+128M -t 1:0700 -c 1:R76S_FLASH -A 1:set:2 -n 2:294912:+"${rootmb}M" -t 2:8300 -c 2:R76S_INSTALL "$img" >/dev/null
rid=$(sgdisk -i 2 "$img" | awk '/Partition unique GUID:/{print tolower($4)}')
[[ $rid =~ ^[a-f0-9-]{36}$ && "$rid" != "$(<"$images/$edition.partuuid")" ]]
echo "$rid" >"$root/opt/root-id"
echo "$rid $rawsha" >boot/ARM-R13.TXT
cp "$images/$edition-boot/lts/"{Image,rk3576-nanopi-r76s-stock.dtb} boot/lts/
cat >boot/extlinux/extlinux.conf <<EOF
DEFAULT install
TIMEOUT 20
MENU TITLE NanoPi R76S / R13-RC7.1 / $product / SD to eMMC
LABEL install
  MENU LABEL $product R13-RC7.1 - hold K1 after LED prompt to replace eMMC
  LINUX /lts/Image
  FDT /lts/rk3576-nanopi-r76s-stock.dtb
  APPEND root=PARTUUID=$rid rootfstype=ext4 ro rootwait=45 panic=12 watchdog.open_timeout=0 pcie_dw_rockchip.r76s_msi64=0 coherent_pool=2M cma=256M loglevel=4 console=tty1 console=ttyS0,1500000n8 earlycon=uart8250,mmio32,0x2ad40000 init=/sbin/init
EOF
cat >boot/README.TXT <<'EOF'
NanoPi R76S 16GB | R13-RC7.1 | One-use installer. DISARMED.
INSTALLING REPLACES THE eMMC PARTITION TABLE AND SYSTEM. ALL DATA MAY BE
LOST. Back up first. Unallocated sectors are not sanitized.

1. Leave the files as supplied. No edits, renames or terminal required.
2. With power off, insert the card. Power on with all buttons released.
3. To ERASE and reinstall, wait for SLOW BLINKING RED + ALTERNATING GREEN.
   Within 120 seconds press K1 for 5 to 10 seconds and RELEASE it.
   Never press MASK or the power button. No confirmation = no install.
4. Keep power connected through verification, writing and both readbacks.
5. RED OFF + BOTH GREENS STEADILY ON for 10 seconds = success.
   Power off, remove this card, then boot from eMMC.

Red blinking alone = checking. Fast red alone = no K1 confirmation.
Solid red + one blinking green = writing or reading back. Do not power off.
Solid red + no green = HISTORY. No installation on this boot.
Fast red + alternating green = stopped. Check INSTALL.LOG if present.
Do not reuse a previously confirmed card. Do not rename any marker.
Advanced compatibility: a valid ARMED.TXT bypasses the K1 prompt.

On first boot, open https://<LAN IP>/ and follow the K1 prompt.
Never edit R76S.CFG manually. Keep the card private even after use.
SUCCESS.TXT records the source SHA256 after both eMMC readbacks.
Optional setup changes a single verified sector after those readbacks.
EOF
truncate -s 128M "$fat"
mkfs.vfat -F32 -n R76S_FLASH "$fat" >/dev/null
mcopy -s -i "$fat" boot/* ::/
fsck.vfat -n "$fat"
# Once mke2fs completes only the installed copy and original XZ are needed.
# Keep peak temporary consumption below 4 GiB without depending on reflinks.
(( $(du -sm --apparent-size boot root/usr | awk '{n+=$1}END{print n}') + 2*rootmb + 273 < 4096 ))
truncate -s "${rootmb}M" "$ext"
mke2fs -q -t ext4 -b 4096 -m 0 -L R76S_INSTALL -O metadata_csum,64bit -E lazy_itable_init=0,lazy_journal_init=0 -d "$root" "$ext"
rm -- "$root/opt/$original"
e2fsck -fn "$ext"
dd if="$loader/idbloader.img" of="$img" bs=512 seek=64 conv=notrunc status=none
dd if="$loader/u-boot.itb" of="$img" bs=512 seek=16384 conv=notrunc status=none
dd if="$fat" of="$img" bs=1M seek=16 conv=notrunc,sparse status=none
dd if="$ext" of="$img" bs=1M seek=144 conv=notrunc,sparse status=none
sgdisk -v "$img" |grep 'No problems found'
cmp -n $(((32768-64)*512)) -i 32768 "$img" "$images/$edition.img"
cmp -n $((128*1024*1024)) -i $((16*1024*1024)):0 "$img" "$fat"
cmp -n $((rootmb*1024*1024)) -i $((144*1024*1024)):0 "$img" "$ext"
mtype -i "$img@@16777216" ::/extlinux/extlinux.conf |cmp boot/extlinux/extlinux.conf -
debugfs -R "cat /opt/$original" "$ext" 2>/dev/null | cmp "$release/$original" -
debugfs -R "cat /sbin/init" "$ext" 2>/dev/null | cmp "$here/installer-init" -
for f in config-slot slot.py k1.py r76s-setup.py release.json root-id r76s-emmc; do
    debugfs -R "cat /opt/$f" "$ext" 2>/dev/null | cmp "$root/opt/$f" -
done
debugfs -R 'cat /usr/local/libexec/r76s/card-gpt' "$ext" 2>/dev/null | cmp "$repo/scripts/r76s-tf" -
mtype -i "$img@@16777216" ::/R76S.CFG | cmp boot/R76S.CFG -
mtype -i "$img@@16777216" ::/ARM-R13.TXT | cmp boot/ARM-R13.TXT -
if mdir -i "$img@@16777216" ::/ARMED.TXT >/dev/null 2>&1; then exit 1; fi
# Validate the installer itself, its compressed payload and the matching OS image.
python3 -IB - "$img" "$root" "$rawsha" "$rawbytes" "$repo" "$release/$original" <<'PYVERIFY'
import hashlib, lzma, runpy, sys
from pathlib import Path
img=Path(sys.argv[1])
repo=Path(sys.argv[5])
g=runpy.run_path(str(repo/'scripts/r76s-tf'))
with img.open('rb') as f:
    assert g['validate'](f,img.stat().st_size)=='R76S_INSTALL'
    slot=runpy.run_path(str(repo/'release/installer/slot.py'))
    api=runpy.run_path(str(repo/'release/r76s-setup.py'))
    slot['locate'](f.fileno(),slot['template'](api),installer=True)
    reader=runpy.run_path(str(repo/'scripts/verify-release'))
    f.seek(0)
    assert set(reader['BootFat'](f.read(144<<20),installer=True).root)=={'arm-r13.txt','readme.txt','lts','extlinux','r76s.cfg'}
cfg=runpy.run_path(str(repo/'overlay/common/usr/local/sbin/r76s-emmc'))
package=Path(sys.argv[6])
with package.open('rb') as f:
    assert cfg['transfer'](f,sys.argv[3]) == int(sys.argv[4])
PYVERIFY
chmod 644 "$img"
mv "$img" "$tmp/$(basename "$out")"
sha256sum "$(basename "$out")" | tee "$tmp/SHA256SUMS.raw"
ln "$tmp/$(basename "$out")" "$out"
ln "$tmp/SHA256SUMS.raw" "$dir/SHA256SUMS.raw"
(cd "$dir" && sha256sum --strict --check SHA256SUMS.raw)
echo 'DISARMED by default. Confirm on the board with K1 only after the LED prompt.'
