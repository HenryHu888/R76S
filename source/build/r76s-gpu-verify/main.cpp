// SPDX-License-Identifier: MIT
// Integer offscreen render test for Mesa on the RK3576. The separate test
// binary used in CI only accepts a CPU implementation and is never installed.
#include "common.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <dirent.h>
#include <filesystem>
#include <limits>
#include <memory>
#include <sys/stat.h>
#include <sys/sysmacros.h>

bool mali_g52(const string &name) {
    string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    for (const char *other : {"pipe", "software", "swiftshader", "virgl", "zink", "swrast", "virtual"})
        if (lower.find(other) != string::npos) return false;
    return lower.rfind("mali-g52", 0) == 0 &&
           (lower.size() == 8 || lower[8] == ' ' || lower[8] == '(');
}

void require_render_fd(int64_t major_number, int64_t minor_number) {
    // Check only descriptors held by this process, never a guessed renderD128.
    namespace fs = std::filesystem;
    auto close_dir = [](DIR *d) { closedir(d); };
    std::unique_ptr<DIR, decltype(close_dir)> dir(opendir("/proc/self/fd"), close_dir);
    available(bool(dir), "Cannot audit render descriptors");
    while (auto *entry = readdir(dir.get())) {
        char *end = nullptr;
        long fd = std::strtol(entry->d_name, &end, 10);
        if (!end || *end || fd < 0 || fd > std::numeric_limits<int>::max()) continue;
        struct stat st{};
        if (fstat(static_cast<int>(fd), &st) != 0 || !S_ISCHR(st.st_mode)) continue;
        auto m = major(st.st_rdev), n = minor(st.st_rdev);
        if (m != 226 || n < 128 || n >= 192) continue;
        if (major_number >= 0 && (major_number != m || minor_number != n)) continue;
        auto sys = fs::path("/sys/dev/char") / (std::to_string(m) + ":" + std::to_string(n)) / "device";
        std::error_code ec;
        if (fs::canonical(sys / "driver", ec).filename() != "panfrost" || ec) continue;
        if (fs::canonical(sys, ec).filename() != "27800000.gpu" || ec) continue;
        std::printf("DRM renderD%u device=%u:%u platform=27800000.gpu driver=panfrost\n", n, m, n);
        return;
    }
    throw Unavailable("No active RK3576 Panfrost render descriptor");
}

void check_pixels(const uint8_t *data, uint32_t frame) {
    const uint32_t seed = seed_for(frame);
    uint64_t checksum = UINT64_C(14695981039346656037);
    for (uint32_t y=0; y<height; ++y) {
        for (uint32_t x=0; x<width; ++x) {
            uint32_t a=x, b=y, c=seed;
            // Same 24 rounds as r76s-gpu-bench, recomputed in scalar integers.
            for (uint32_t k=0; k<24; ++k) {
                const auto old_a = a;
                a = (a*3 + b*2 + k) % 256;
                b = (b*5 + c*4 + seed) % 256;
                c = (c*7 + old_a*8 + k + seed) % 256;
            }
            const uint32_t expected[4] = {a, b, c, ((x/2) ^ (3*y) ^ seed) % 256};
            for (uint32_t channel=0; channel<4; ++channel) {
                auto v = data[4 * (y*width + x) + channel];
#ifdef R76S_LAB
                if (std::getenv("R76S_TEST_CORRUPT") && x == width-1 && y == height-1 && channel == 3)
                    v ^= 1;
#endif
                if (v != expected[channel]) {
                    char message[200];
                    std::snprintf(message, sizeof(message),
                                  "Frame %u coordinate (%u,%u) channel %u got %u expected %u",
                                  frame, x, y, channel, unsigned(v), expected[channel]);
                    throw std::runtime_error(message);
                }
                checksum = (checksum ^ v) * UINT64_C(1099511628211);
            }
        }
    }
    // The digest is for comparing logs. Pass/fail uses every byte above.
    std::printf("FRAME %u seed=%u pixels=%u fnv1a64=%016llx\n", frame, seed,
                width*height, static_cast<unsigned long long>(checksum));
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    try {
        available(!std::getenv("R76S_MALI"), "Use the Mesa verifier outside proprietary runtime launchers");
        require(argc == 3, "Usage: gpu-verify-run gles|vulkan FRAME_COUNT");
        char *end = nullptr;
        errno = 0;
        auto n = std::strtoul(argv[2], &end, 10);
        require(!errno && end && !*end && n >= 1 && n <= 64, "Expected 1 to 64 frames");
        const string mode = argv[1];
        if (mode == "gles") render_gles(n);
        else if (mode == "vulkan") render_vulkan(n);
        else throw std::runtime_error("Unknown API");
#ifdef R76S_LAB
        const char *target = "LAB_SOFTWARE";
#else
        const char *target = "HARDWARE";
#endif
        std::printf("PASS %s %s frames=%lu width=%u height=%u checked_bytes=%lu\n",
                    target, mode.c_str(), n, width, height, n * byte_count);
        return 0;
    } catch (const Unavailable &e) {
        std::fprintf(stderr, "UNAVAILABLE %s\n", e.what());
        return 2;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "FAIL %s\n", e.what());
        return 1;
    }
}
