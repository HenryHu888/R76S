#!/bin/bash
# Install into an isolated clone made by clone.sh. Never mutate an installed OS.
set -euo pipefail
umask 022
here=$(cd "$(dirname "$0")" && pwd -P)
b=$(realpath -e "${1:?BASE}")
e=${2:?pve or debian}
[[ $EUID == 0 && $b =~ ^/build/r76s-public-rc71\.[[:alnum:]_-]+$ && ($e == pve || $e == debian) ]]
r=$b/images/$e-root
boot=$b/images/$e-boot
units=$r/etc/systemd/system
[[ $(realpath -e "$r") == "$r" && $(realpath -e "$boot") == "$boot" ]]
[[ $(<"$r/etc/r76s/public-release") == R13-RC7.1 && $(<"$r/etc/r76s/edition") == "$e" ]]
[[ -f $r/etc/r76s/unenrolled && ! -s $r/etc/r76s/unenrolled && ! -e $b/images/$e.img ]]
[[ ! -e $r/etc/ssh/r76s-root.pub && ! -e $boot/R76S.CFG && ! -e $boot/R76STRY.TXT ]]
awk -F: '$1=="root" && $2=="!" {count++} $2!~/^[!*]+$/ {bad++} END {exit count!=1 || bad!=0}' "$r/etc/shadow"
# apt-get simulation may leave a transaction planner log in the staging tree.
rm -f -- "$r/var/log/apt/eipp.log.xz"
product=Debian
description="Debian 13.8"
if [[ $e == pve ]]; then product=PVE; description="Proxmox VE 9.3.1"; fi
printf 'NanoPi-R76S-R13-RC7.1-%s-TF.img\n' "$product" >"$b/images/$e.filename"
sed -i "s|^MENU TITLE .*|MENU TITLE NanoPi R76S / R13-RC7.1 / $description|" "$boot/extlinux/extlinux.conf"
sed -i -e "1cNanoPi R76S / R13-RC7.1 / $description / ARM64" -e 's/^R13 starts/System starts/' "$boot/README.txt"
install -Dm755 "$here/../overlay/common/usr/local/sbin/r76s-emmc" "$r/usr/local/sbin/r76s-emmc"
install -Dm755 "$here/../scripts/io-observe" "$r/usr/local/sbin/r76s-io-observe"
grep -qx 'DEFAULT stock' "$boot/extlinux/extlinux.conf"
(cd "$boot" && sha256sum --check --strict --quiet "$r/etc/r76s/boot.sha256")
bash "$here/rknn/strip.sh" "$r" "${3:?path to pinned Model Zoo librknnrt.so}"
install -Dm644 "$here/licenses/rkbin-LICENSE" "$r/usr/share/doc/r76s/rkbin-LICENSE"
bash "$here/stage-login.sh" "$b" "$e"
chmod 644 "$r/etc/r76s/public-release"
chmod 600 "$r/etc/r76s/unenrolled"
python3 -IB - "$here" "$boot" <<'PY'
from pathlib import Path
import runpy,sys
src,boot=map(Path,sys.argv[1:])
api=runpy.run_path(str(src/'r76s-setup.py'))
with (boot/'R76S.CFG').open('xb') as stream:
    stream.write(api['blank']())
readme=boot/'README.txt'
readme.write_text("""R13-RC7.1 | No default credentials.
After boot, open https://<LAN DHCP address>/ within 15 minutes on a trusted
LAN, set a password and briefly press K1 when prompted. Do not press MASK.
Or attach a local keyboard + screen or serial console (ttyS0, 1500000 8N1)
to set the first root password. Keep the unclaimed board physically secure.
PVE Web: root, Linux PAM. After key-only SSH login set a password with passwd.
Do not distribute a personalized card. Do not edit R76S.CFG by hand.
RKNN Runtime 2.5.0 is preinstalled for development and testing on RK3576.
See /usr/share/doc/r76s-media/ for license and source notices.

""" + readme.read_text())
PY
[[ $(stat -c %s "$boot/R76S.CFG") == 512 ]]
chroot "$r" /usr/bin/python3 -IB /usr/local/libexec/r76s/r76s-setup.py /boot/firmware --help >/dev/null
SYSTEMD_OFFLINE=1 chroot "$r" systemctl is-enabled r76s-enroll.service
echo "PASS staged $e locked accounts, new enrollment service, blank slot, preinstalled runtime"
