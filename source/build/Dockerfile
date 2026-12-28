FROM debian:trixie@sha256:db311a288aef4e4e0a3c2c1de9a948150774c7a16ac449fc117c899faff8902c
ENV DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8
RUN printf 'Acquire::Retries "5";\n' >/etc/apt/apt.conf.d/80retries && \
    apt-get update && apt-get -y --no-install-recommends install \
      ca-certificates curl git gnupg gpgv cmake ninja-build meson qemu-user libdrm-dev libnl-3-dev libnl-genl-3-dev libpci-dev libbpf-dev libcap-dev openssh-client procps iproute2 file jq wget \
      xz-utils zstd lz4 gzip bzip2 cpio unzip zip rsync patch fakeroot bison flex bc \
      python3 python3-venv python3-pyelftools python3-setuptools python3-dev python3-yaml python3-pytest \
      build-essential kmod ccache gcc device-tree-compiler u-boot-tools swig libgnutls28-dev \
      libssl-dev libelf-dev libdw-dev dwarves libncurses-dev libfdt-dev \
      autoconf automake libtool libtirpc-dev uuid-dev libblkid-dev libudev-dev libaio-dev \
      libattr1-dev libegl-dev libgles-dev libgbm-dev ocl-icd-opencl-dev zlib1g-dev libzstd-dev pkg-config gettext debhelper dh-python \
      debootstrap debian-archive-keyring apt-utils gdisk parted dosfstools e2fsprogs \
      check doxygen libglib2.0-dev libsystemd-dev libxml2-dev \
      mtools fdisk util-linux qemu-system-arm qemu-utils qemu-efi-aarch64 expect socat \
      systemd-ukify systemd-boot-efi busybox-static xorriso shellcheck && rm -rf /var/lib/apt/lists/*
WORKDIR /build
