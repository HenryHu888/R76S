// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

using std::string;
constexpr uint32_t width = 257, height = 193;
constexpr size_t byte_count = width * height * 4;
struct Unavailable : std::runtime_error { using std::runtime_error::runtime_error; };
inline void require(bool ok, const string &message) {
    if (!ok) throw std::runtime_error(message);
}
inline void available(bool ok, const string &message) {
    if (!ok) throw Unavailable(message);
}
inline uint32_t seed_for(uint32_t frame) {
    return (frame * 73 + 17) & 255;
}
bool mali_g52(const string &name);
void require_render_fd(int64_t major_number = -1, int64_t minor_number = -1);
void check_pixels(const uint8_t *data, uint32_t frame);
void render_gles(uint32_t frames);
void render_vulkan(uint32_t frames);
