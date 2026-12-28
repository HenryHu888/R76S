// SPDX-License-Identifier: MIT
// Exercise Rocket's public BO allocation and cache ownership ABI, without
// submitting vendor command streams to the upstream kernel driver.
#include <stdint.h>
#include <stdio.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "rocket_accel.h"

#define CHECK(fn) do { if ((fn) < 0) { perror(#fn); return 1; } } while (0)
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr,"Supply a Rocket accelerator device.\n"); return 2; }
    int fd = open(argv[1], O_RDWR | O_CLOEXEC);
    CHECK(fd);
    const uint32_t n = 64 * 1024;
    struct drm_rocket_create_bo create = {.size = n};
    CHECK(ioctl(fd, DRM_IOCTL_ROCKET_CREATE_BO, &create));
    volatile uint8_t *buf = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, create.offset);
    if (buf == MAP_FAILED) { perror("mmap"); return 1; }
    struct drm_rocket_prep_bo prep = {.handle = create.handle};
    struct drm_rocket_fini_bo fini = {.handle = create.handle};
    for (unsigned pass = 0; pass < 2; ++pass) {
        struct timespec ts;
        CHECK(clock_gettime(CLOCK_MONOTONIC, &ts));
        prep.timeout_ns = (int64_t)(ts.tv_sec + 3) * 1000000000 + ts.tv_nsec;
        CHECK(ioctl(fd, DRM_IOCTL_ROCKET_PREP_BO, &prep));
        for (uint32_t i = 0; i < n; ++i) {
            uint8_t val = (uint8_t)(i * 13u + (i >> 8));
            if (!pass) buf[i] = val;
            else if (buf[i] != val) { fprintf(stderr, "Mismatch at %u\n", i); return 1; }
        }
        CHECK(ioctl(fd, DRM_IOCTL_ROCKET_FINI_BO, &fini));
    }
    CHECK(munmap((void *)buf,n));
    struct drm_gem_close release = {.handle = create.handle};
    CHECK(ioctl(fd, DRM_IOCTL_GEM_CLOSE, &release));
    CHECK(close(fd));
    printf("%s Rocket BO mmap and ownership transitions verified, %u bytes\n", argv[1], n);
    return 0;
}
