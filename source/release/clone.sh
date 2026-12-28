#!/bin/bash
# Clone the completed, stopped ARM64 build into a new unpublished workspace.
set -euo pipefail
umask 077
src=$(realpath -e "${1:?directory containing images and stage}")
[[ $EUID == 0 && ($src == /build || $src == /build/*) && -d $src/images && -d $src/stage/loader ]]
b=$(mktemp -d /build/r76s-public-rc71.XXXXXXXX)
mkdir -p "$b"/{images,release/R13-RC7.1,stage,logs}
cp -a --reflink=auto "$src/stage/loader" "$b/stage/"
for e in pve debian; do
    for n in "$e-root" "$e-boot" "$e.partuuid"; do
        cp -a --reflink=auto "$src/images/$n" "$b/images/"
    done
    r=$b/images/$e-root
    [[ -f $r/etc/shadow && ! -L $r/etc/shadow && ! -e $r/etc/r76s/public-release ]]
    [[ $(stat -c %i "$r/etc/shadow") != "$(stat -c %i "$src/images/$e-root/etc/shadow")" ]]
    sed -i -E 's/^root:[^:]*:/root:!:/' "$r/etc/shadow"
    chmod 0600 "$r/etc/shadow"
    [[ $(chroot "$r" passwd -S root | cut -d' ' -f2) == L ]]
    printf 'R13-RC7.1\n' >"$r/etc/r76s/public-release"
    touch "$r/etc/r76s/unenrolled"
done
printf '%s\n' "$b"
