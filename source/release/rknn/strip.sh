#!/bin/bash
# One-shot transformation of a marked private build clone into a public image.
# No live root, kernel tree, historical image or installed CT is an input.
set -euo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
umask 022
fail() { printf 'strip-rknn: %s\n' "$*" >&2; exit 1; }
[[ $# == 2 && $EUID == 0 && $(uname -s) == Linux ]] || fail "usage: strip.sh ABSOLUTE_OFFLINE_ROOT MODEL_ZOO_LIBRARY (Linux root)"
root=$1
[[ $root =~ ^/(build|dev/shm)/r76s-public-rc71\.[a-zA-Z0-9_-][a-zA-Z0-9._-]*/images/(pve|debian)-root$ ]] ||
    fail "not a release staging path"
edition=${BASH_REMATCH[2]}
[[ -d $root && $(realpath -e -- "$root") == "$root" ]] || fail "path is not canonical"
[[ $(dpkg --print-architecture) == arm64 ]] || fail "use the arm64 build container for ldconfig"
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
runtime=$2
runtime_sha=4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0
zoo_license=$here/../licenses/model-zoo-LICENSE
license_sha=c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4
source_lock=$here/../../config/sources.lock
doc=usr/share/doc/r76s-media
lock_sha=bf4c35db01743532a0c3dba3c3861adda92b60a0e5bb5afb2f4ad68dfc2602b4
pkg=r76s-media_arm64.deb
ff=jellyfin-ffmpeg8_arm64.deb
ct=$root/usr/share/r76s/ct

plain() {
    [[ -f $1 && $(realpath -e -- "$1") == "$1" ]] || fail "missing or indirect file: $1"
}
marker=$root/etc/r76s/public-release
plain "$marker"
cmp -s "$marker" <(printf 'R13-RC7.1\n') || cmp -s "$marker" <(printf 'R13-RC7.1') ||
    fail "public release marker mismatch"
plain "$root/etc/r76s/edition"
[[ $(<"$root/etc/r76s/edition") == "$edition" ]] || fail "edition mismatch"
while IFS= read -r mount; do
    [[ $mount != "$root" && $mount != "$root/"* ]] || fail "unmount the offline root and submounts before stripping"
done < <(findmnt -rn -o TARGET)
for dir in usr/local/sbin usr/local/lib usr/local/include/rknn "$doc" etc; do
    [[ -d $root/$dir && $(realpath -e "$root/$dir") == "$root/$dir" ]] || fail "invalid staging directory $dir"
done
[[ -f $runtime && ! -L $runtime && -f $zoo_license && -s $here/NOTICE && -f $source_lock ]] || fail "missing Model Zoo or publication inputs"
check_digest() {
    local got
    got=$(sha256sum < "$2")
    [[ ${got%% *} == "$1" ]] || fail "SHA256 mismatch: $2"
}
check_digest "$runtime_sha" "$runtime"
check_digest "$license_sha" "$zoo_license"
tmp=$(mktemp -d "$root/.rknn-public.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
awk '$2 ~ /^rknn\// {print}' "$source_lock" > "$tmp/lock"
printf '%s  %s\n' "$lock_sha" "$tmp/lock" | sha256sum --strict --quiet -c -

headers=(usr/local/include/rknn/{rknn_api.h,rknn_custom_op.h,rknn_matmul_api.h})
validate_original() {
    local base=$1 path name hash
    for path in usr/local/lib/librknnrt.so "${headers[@]}" "$doc/RKNN-LICENSE"; do
        name=${path##*/}
        if [[ $name == RKNN-LICENSE ]]; then name=LICENSE; fi
        hash=$(awk -v file="rknn/$name" '$2==file {print $1}' "$tmp/lock")
        plain "$base/$path"
        printf '%s  %s\n' "$hash" "$base/$path" | sha256sum --strict --quiet -c -
    done
    [[ $(find "$base/usr/local/include/rknn" -mindepth 1 -maxdepth 1 -printf x) == xxx ]] ||
        fail "unexpected extra SDK header"
    [[ $(find "$base/usr/local/lib" -maxdepth 1 -name 'librknnrt.so*' -printf x) == x ]] ||
        fail "unexpected runtime alias"
    for path in "$doc/rknn.sources.lock" usr/local/sbin/r76s-install-rknn "$doc/model-zoo-LICENSE" "$doc/README.md"; do
        [[ ! -e $base/$path && ! -L $base/$path ]] || fail "destination already exists: $path"
    done
}
install_runtime() {
    local base=$1 path
    install -m644 -- "$runtime" "$base/usr/local/lib/librknnrt.so"
    check_digest "$runtime_sha" "$base/usr/local/lib/librknnrt.so"
    install -m644 "$zoo_license" "$base/$doc/model-zoo-LICENSE"
    check_digest "$license_sha" "$base/$doc/model-zoo-LICENSE"
    install -m644 "$here/NOTICE" "$base/$doc/README.md"
    for path in "${headers[@]}"; do rm -- "$base/$path"; done
    rmdir "$base/usr/local/include/rknn"
}
validate_original "$root"

if [[ $edition == pve ]]; then
    for name in "$pkg" "$ff" SHA256SUMS; do plain "$ct/$name"; done
    # Rebuilt toolchains can change the .deb metadata. Verify both package
    # digests and the pinned payloads inside the extracted archive.
    [[ $(wc -l < "$ct/SHA256SUMS") == 2 ]]
    printf '%s\n' "$ff" "$pkg" | cmp - <(awk 'NF==2 {print $2}' "$ct/SHA256SUMS")
    printf '%s  %s\n' 21e7f67d3fe70b4c757f8c5064f1317e2580a08b3b84460b7a79af0a99c1095f "$ct/$ff" | sha256sum --strict --check -
    (cd "$ct"; sha256sum --check --strict --quiet SHA256SUMS)
    unpack=$tmp/unpack
    dpkg-deb -R "$ct/$pkg" "$unpack"
    (cd "$unpack"; md5sum -c --strict --quiet DEBIAN/md5sums)
    validate_original "$unpack"
    install_runtime "$unpack"
    sed -i -e 's/^Version: .*/Version: 1.0+20261226+rc71/' \
        -e 's/^ MPP, RGA, RKNN runtime, public headers and command line checks for$/ MPP, RGA, RKNN model testing runtime and command line checks for/' "$unpack/DEBIAN/control"
    sed -i '1cFor RKNN model development and testing see RKNN-LICENSE, model-zoo-LICENSE and README.md.' \
        "$unpack/$doc/copyright"
    (cd "$unpack"; find usr -type f -print0 | sort -z | xargs -0 md5sum >DEBIAN/md5sums)
    SOURCE_DATE_EPOCH=1798416000 dpkg-deb --root-owner-group --threads-max=1 -Zxz -z4 -b "$unpack" "$tmp/$pkg"
    dpkg-deb -R "$tmp/$pkg" "$tmp/check"
    (cd "$tmp/check"; md5sum -c --strict --quiet DEBIAN/md5sums)
    [[ ! -e $tmp/check/usr/local/include/rknn && ! -e $tmp/check/usr/local/sbin/r76s-install-rknn ]]
    check_digest "$runtime_sha" "$tmp/check/usr/local/lib/librknnrt.so"
    cmp "$tmp/check/$doc/RKNN-LICENSE" "$root/$doc/RKNN-LICENSE"
    check_digest "$license_sha" "$tmp/check/$doc/model-zoo-LICENSE"
    cmp "$tmp/check/$doc/README.md" "$here/NOTICE"
    { (cd "$ct"; sha256sum "$ff"); (cd "$tmp"; sha256sum "$pkg"); } > "$tmp/SHA256SUMS"
fi

install_runtime "$root"
if [[ $edition == pve ]]; then
    mv -T -- "$tmp/$pkg" "$ct/$pkg"
    mv -T -- "$tmp/SHA256SUMS" "$ct/SHA256SUMS"
    (cd "$ct"; sha256sum --check --strict SHA256SUMS)
fi
# Refresh only the private clone's loader cache. Do not modify library links.
ldconfig -X -r "$root"
ldconfig -p -r "$root" > "$tmp/cache"
grep -Eq '^[[:space:]]*librknnrt\.so .* => /usr/local/lib/librknnrt\.so$' "$tmp/cache" ||
    fail "missing RKNN runtime loader entry"
echo "PASS $edition public R13-RC7.1: Model Zoo runtime and both licenses present, SDK headers excluded"
