#!/bin/bash
# Verify both the raw image and the compressed payload.
set -euo pipefail
umask 022
b=$(realpath -e "$1")
e=$2
[[ $b =~ ^/build/r76s-public-rc71\.[[:alnum:]_-]+$ && ($e == pve || $e == debian) ]]
dest=$b/release/R13-RC7.1
disk=$b/images/$e.img
name=$(<"$b/images/$e.filename")
[[ $name =~ ^NanoPi-R76S-R13-RC7[.]1-(PVE|Debian)-TF[.]img$ ]]
[[ ! -e $dest/$name.xz && ! -e $dest/$name.xz.partial && -f $disk && ! -L $disk ]]
cd "$dest"
h=$(sha256sum "$disk" |cut -d' ' -f1)
xz -T6 -6 --check=crc32 --memlimit-compress=3GiB -c "$disk" >"$name.xz.partial"
xz -dc "$name.xz.partial" | cmp - "$disk"
[[ $h == "$(sha256sum "$disk" |cut -d' ' -f1)" ]]
exec 9<"$dest"
flock -x 9
if [[ -e SHA256SUMS ]]; then ! grep -Fq "  $name.xz" SHA256SUMS || exit 1; fi
if [[ -e SHA256SUMS.raw ]]; then ! grep -Fq "  $name" SHA256SUMS.raw || exit 1; fi
mv "$name.xz.partial" "$name.xz"
printf '%s  %s\n' "$h" "$name" | tee -a SHA256SUMS.raw
sha256sum "$name.xz" | tee -a SHA256SUMS
echo "PASS $e recompressed and matched the raw image"
