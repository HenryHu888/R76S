#!/bin/bash
# Install boot-time ownership configuration only in an unclaimed release clone.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd -P)
b=$(realpath -e "$1")
e=$2
[[ $EUID == 0 && $b =~ ^/build/r76s-public-rc71\.[[:alnum:]_-]+$ && ($e == pve || $e == debian) ]]
r=$b/images/$e-root
units=$r/etc/systemd/system
bin=$r/usr/local/libexec/r76s
[[ $(realpath -e "$r") == "$r" && $(realpath -e "$bin") == "$bin" ]]
[[ $(<"$r/etc/r76s/public-release") == R13-RC7.1 && $(<"$r/etc/r76s/edition") == "$e" ]]
[[ -f $r/etc/r76s/unenrolled && ! -s $r/etc/r76s/unenrolled ]]
install -m755 "$here"/{r76s-getty,first-login,r76s-setup.py} "$here/web/first-web" "$bin/"
install -m644 "$here/installer/k1.py" "$here/web/"{index.html,enroll.js} "$bin/"
install -m644 "$here/r76s-enroll.service" "$here/web/r76s-enroll-web.service" "$units/"
for name in r76s-enroll.service r76s-enroll-web.service; do
    link=$units/multi-user.target.wants/$name
    if [[ -e $link || -L $link ]]; then
        [[ $(readlink "$link") == "../$name" ]]
    else
        ln -s "../$name" "$link"
    fi
done
install -m644 "$here/05-r76s-owner.conf" "$r/etc/ssh/sshd_config.d/"
for unit in getty@tty1 serial-getty@ttyS0; do
    install -Dm644 "$here/console.conf" "$units/$unit.service.d/20-r76s-enroll.conf"
done
# Verify syntax and systemd dependencies with a disposable, isolated /run.
unshare --mount --propagation private bash -euc '
    r=$1
    mount -t tmpfs -o mode=0755,size=32m tmpfs "$r/run"
    chroot "$r" systemd-analyze verify r76s-enroll.service r76s-enroll-web.service getty@tty1.service serial-getty@ttyS0.service
    chroot "$r" /usr/bin/python3 -IB -c "import runpy;runpy.run_path(\"/usr/local/libexec/r76s/first-web\")"
' _ "$r"
