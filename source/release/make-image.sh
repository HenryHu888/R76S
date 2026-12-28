#!/bin/bash
# Fresh filesystems. No bytes from the previous root disk are copied.
set -euo pipefail
umask 022
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd -P)
b=$(realpath -e "$1")
e=$2
[[ $EUID == 0 && $b =~ ^/build/r76s-public-rc71\.[[:alnum:]_-]+$ && ($e == pve || $e == debian) ]]
r=$b/images/$e-root
boot=$b/images/$e-boot
img=$b/images/$e.img
[[ $(realpath -e "$r") == "$r" && $(realpath -e "$boot") == "$boot" && ! -L $img ]]
[[ $(<"$r/etc/r76s/public-release") == R13-RC7.1 && $(<"$r/etc/r76s/edition") == "$e" ]]
[[ -f $r/etc/r76s/unenrolled && -s $boot/R76S.CFG && -e $r/usr/local/libexec/r76s/first-login ]]
[[ ! -e $img || ( -f $img && ! -s $img ) ]] || { echo 'Choose an empty scratch disk file.' >&2;exit 1; }
[[ ! -e $img || $(stat -c %h "$img") == 1 ]]
awk -F: '$1=="root" && $2=="!" {count++} $2!~/^[!*]+$/ {bad++} END {exit count!=1 || bad!=0}' "$r/etc/shadow"
for f in r76s-getty first-login r76s-setup.py;do cmp "$here/$f" "$r/usr/local/libexec/r76s/$f";done
cmp "$here/r76s-enroll.service" "$r/etc/systemd/system/r76s-enroll.service"
cmp "$here/console.conf" "$r/etc/systemd/system/getty@tty1.service.d/20-r76s-enroll.conf"
cmp "$here/console.conf" "$r/etc/systemd/system/serial-getty@ttyS0.service.d/20-r76s-enroll.conf"
cmp "$here/05-r76s-owner.conf" "$r/etc/ssh/sshd_config.d/05-r76s-owner.conf"
printf '%s  %s\n' 4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0 "$r/usr/local/lib/librknnrt.so" | sha256sum --strict --check -
scratch=$(mktemp -d "$b/.fat.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
size=6144
if [[ $e == pve ]]; then size=6656; fi
truncate -s "$((529+size))M" "$img"
sgdisk -o -n 1:32768:+512M -t 1:0700 -c 1:R76S_BOOT -A 1:set:2 \
    -n 2:1081344:+"$size"M -t 2:8300 -c 2:R76S_ROOT "$img" >/dev/null
uuid() { sgdisk -i "$1" "$img" | awk '/Partition unique GUID:/{print tolower($4)}'; }
bootid=$(uuid 1)
rootid=$(uuid 2)
old=$(<"$b/images/$e.partuuid")
[[ $bootid =~ ^[0-9a-f-]{36}$ && $rootid =~ ^[0-9a-f-]{36}$ && $rootid != "$bootid" ]]
[[ $old =~ ^[0-9a-f-]{36}$ && $rootid != "$old" && $(<"$r/etc/r76s/root-partuuid") == "$old" ]]
menu=$boot/extlinux/extlinux.conf
[[ $(grep -Fc "root=PARTUUID=$old " "$menu") == 4 ]]
sed -i "s/root=PARTUUID=$old /root=PARTUUID=$rootid /g" "$menu"
[[ $(grep -Fc "root=PARTUUID=$rootid " "$menu") == 4 ]]
printf '%s\n' "$rootid" >"$r/etc/r76s/root-partuuid"
printf '%s\n' "$rootid" >"$b/images/$e.partuuid"
cat >"$r/etc/fstab" <<EOF
PARTUUID=$rootid / ext4 defaults,noatime,errors=remount-ro 0 1
PARTUUID=$bootid /boot/firmware vfat defaults,umask=0077,noatime,nosuid,nodev,noexec,nofail,x-systemd.device-timeout=180s 0 2
EOF
grep -qx 'DEFAULT stock' "$menu"
(cd "$boot";sha256sum --strict --quiet -c "$r/etc/r76s/boot.sha256")
truncate -s 512M "$scratch/fat.img"
mkfs.vfat -F32 -n R76S_BOOT "$scratch/fat.img" >/dev/null
mcopy -s -i "$scratch/fat.img" "$boot"/* ::/
fsck.vfat -n "$scratch/fat.img"
dd if="$b/stage/loader/idbloader.img" of="$img" bs=512 seek=64 conv=notrunc status=none
dd if="$b/stage/loader/u-boot.itb" of="$img" bs=512 seek=16384 conv=notrunc status=none
dd if="$scratch/fat.img" of="$img" bs=1M seek=16 conv=notrunc,sparse status=none
offset=$((528*1024*1024))
mke2fs -q -F -t ext4 -b 4096 -L R76S_ROOT -m 1 -O metadata_csum,64bit \
    -E offset="$offset",lazy_itable_init=0,lazy_journal_init=0 -d "$r" "$img" "$((size*256))"
e2fsck -fn "$img?offset=$offset"
sgdisk -v "$img" | grep 'No problems found'
cmp -n $((512*1024*1024)) -i $((16*1024*1024)):0 "$img" "$scratch/fat.img"
python3 -IB "$here/audit-public.py" "$e" --base "$b"
echo "PASS $e public image created, filesystem checked and audited"
