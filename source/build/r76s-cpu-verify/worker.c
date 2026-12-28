/* SPDX-License-Identifier: GPL-2.0-only
 *
 * Per-core Armv8-A checks. Generate signed integer matrices, then compute
 * their product in both signed NEON and exactly representable binary32.
 * All products and partial sums are exact even for the largest input.
 */
#define _GNU_SOURCE
#include <arm_neon.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>

enum { N = 16, K = 32 };
_Static_assert(K * 128 * 128 < (1 << 24), "a scaled dot product must be exactly representable");
struct result {
    int32_t integer[N * N];
    float real[N * N];
    int32_t bad_round, bad_index, expected;
};

struct data {
    int32_t a[N][K], b[K][N], reference[N][N];
    float fa[N][K], fb[K][N];
};

static inline int32_t element(uint32_t seed, uint32_t index) {
    uint32_t value = seed * UINT32_C(0x85157af5) + index * UINT32_C(0x9e3779b9);
    value = (value ^ (value >> 16)) * UINT32_C(0x85ebca6b);
    return (int32_t)(value >> 24) - 128;
}

static __attribute__((noinline)) void initialize(struct data *d, uint32_t seed) {
    for (int i = 0; i < N; ++i)
        for (int k = 0; k < K; ++k) {
            d->a[i][k] = element(seed, (uint32_t)(i * K + k));
            d->fa[i][k] = (float)d->a[i][k] * 0x1p-4f;
        }
    for (int k = 0; k < K; ++k)
        for (int j = 0; j < N; ++j) {
            d->b[k][j] = element(seed, (uint32_t)(N * K + k * N + j));
            d->fb[k][j] = (float)d->b[k][j] * 0x1p-4f;
        }
    /* This loop is compiled with automatic vectorization disabled. */
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j) {
            int32_t sum = 0;
            for (int k = 0; k < K; ++k) sum += d->a[i][k] * d->b[k][j];
            d->reference[i][j] = sum;
        }
}

static __attribute__((noinline)) void product(const struct data *d, struct result *out, int round) {
    for (int i = 0; i < N; ++i) {
        const int row = (i + round) % N;
        const int sign = (i ^ round) & 1 ? -1 : 1;
        int32x4_t isum[4];
        float32x4_t fsum[4];
        for (int j = 0; j < 4; ++j) {
            isum[j] = vdupq_n_s32(0);
            fsum[j] = vdupq_n_f32(0.0f);
        }
        for (int k = 0; k < K; ++k) {
            int32_t x = sign * d->a[row][k];
            float y = (float)sign * d->fa[row][k];
            for (int j = 0; j < 4; ++j) {
                isum[j] = vmlaq_n_s32(isum[j], vld1q_s32(&d->b[k][4*j]), x);
                fsum[j] = vfmaq_n_f32(fsum[j], vld1q_f32(&d->fb[k][4*j]), y);
            }
        }
        for (int j = 0; j < 4; ++j) {
            vst1q_s32(&out->integer[N*i + 4*j], isum[j]);
            vst1q_f32(&out->real[N*i + 4*j], fsum[j]);
        }
    }
}

/* Bounded calls return to the supervisor between short batches. */
__attribute__((visibility("default")))
int r76s_cpu_batch(int cpu, uint32_t seed, int rounds, struct result *out) {
    if (!out || cpu < 0 || cpu >= 8 || rounds < 1 || rounds > 128) return -1;
    cpu_set_t mask;
    if (sched_getaffinity(0, sizeof(mask), &mask) || CPU_COUNT(&mask) != 1 ||
        !CPU_ISSET(cpu, &mask) || sched_getcpu() != cpu) return -2;
    struct data d;
    initialize(&d, seed);
    for (int r = 0; r < rounds; ++r) {
        product(&d, out, r);
#ifdef R76S_LAB
        const char *fault = getenv("R76S_TEST_CORRUPT");
        if (fault && r == rounds - 1) {
            if (*fault == 'i') out->integer[N*N-1] ^= 1;
            if (*fault == 'f') out->real[N*N-1] += 0x1p-8f;
        }
#endif
        for (int i = 0; i < N; ++i)
            for (int j = 0; j < N; ++j) {
                int32_t wanted = d.reference[(i+r) % N][j];
                if ((i + r) % 2) wanted = -wanted;
                int index = i*N + j;
                if (out->integer[index] != wanted || out->real[index] != (float)wanted * 0x1p-8f) {
                    out->bad_round = r;
                    out->bad_index = index;
                    out->expected = wanted;
                    return 1;
                }
            }
        if (sched_getcpu() != cpu) return -2;
    }
    return 0;
}
