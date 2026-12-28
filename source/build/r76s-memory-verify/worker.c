/* R76S anonymous-memory streaming and cross-core data verification.
 * Build for AArch64. All workers own whole 64-byte blocks in both buffers.
 * The supervisor controls phase boundaries and monitors system pressure.
 */
#define _GNU_SOURCE
#include <arm_neon.h>
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MIB (UINT64_C(1) << 20)
#define STRIDE UINT32_C(0x9e3779b1)
#define BLOCK 16
#define MAX_CPUS 8

static pthread_barrier_t barrier;
static int workers, cpus[MAX_CPUS];
static size_t words; /* Per half of the allocation. */
static uint32_t *a, *b;
static uint64_t duration_ns;
static size_t pages;
static unsigned char *residency;
static int finished;
#ifdef R76S_LAB
static char corrupt;
#endif

static _Noreturn void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static _Noreturn void fail(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    flockfile(stderr);
    fputs("FAIL ", stderr);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
    _exit(1); /* A failed worker must not leave another waiting at a barrier. */
}

static unsigned number(const char *s, unsigned lo, unsigned hi) {
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno || !*s || *end || v < lo || v > hi) fail("invalid argument");
    return (unsigned)v;
}

static void checked(int rc, const char *where) {
    if (rc) fail("%s: %s", where, strerror(rc));
}

static inline void meet(void) {
    int rc = pthread_barrier_wait(&barrier);
    if (rc != PTHREAD_BARRIER_SERIAL_THREAD) checked(rc, "pthread_barrier_wait");
}

static void wait_for(char token) {
    if (getchar() != token) fail("missing phase request %c", token);
}

static inline uint64_t now(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &t)) fail("monotonic clock");
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static void check_cpu(int cpu) {
    cpu_set_t set;
    checked(pthread_getaffinity_np(pthread_self(), sizeof set, &set), "getaffinity");
    if (CPU_COUNT(&set) != 1 || !CPU_ISSET(cpu, &set) || sched_getcpu() != cpu)
        fail("lost single-core binding CPU%d", cpu);
}

static size_t boundary(int worker) {
    return ((words / BLOCK) * (size_t)worker / (size_t)workers) * BLOCK;
}

/* Independent scalar oracle. For a fixed seed this pattern is one-to-one
 * across the 32-bit word offsets. Each pair of epochs inverts every bit. */
static inline uint32_t reference(size_t index, uint32_t seed, uint32_t invert) {
    uint32_t v = (uint32_t)index * STRIDE + seed;
    return ((v << 13) | (v >> 19)) ^ invert;
}

static __attribute__((noinline)) void verify(const uint32_t *p, size_t offset,
        size_t start, size_t end, uint32_t seed, uint32_t invert, char phase, uint64_t pass) {
    for (size_t i = start; i < end; ++i) {
        uint32_t expected = reference(offset + i, seed, invert);
        uint32_t got = p[i];
        if (got != expected)
            fail("phase=%c pass=%" PRIu64 " cpu=%d half=%c byte=%zu expected=%08" PRIx32 " got=%08" PRIx32,
                 phase, pass, sched_getcpu(), p == a ? 'A' : 'B', ((p == a ? 0 : words) + i) * 4, expected, got);
    }
}

/* Each iteration handles a full cache line. The four independent vectors
 * advance by constants. When reading, OR every bit difference so that no
 * pair of bad values can cancel out. Avoid reductions to a lossy checksum. */
static inline __attribute__((always_inline)) uint32_t stream(uint32_t *p, size_t offset,
        size_t start, size_t end, uint32_t seed, uint32_t invert, int reading) {
    uint32x4_t lanes = {0, STRIDE, STRIDE * 2u, STRIDE * 3u};
    uint32x4_t x[4], bad[4];
    for (size_t j = 0; j < 4; ++j) {
        uint32_t first = (uint32_t)(offset + start + j * 4) * STRIDE + seed;
        x[j] = vaddq_u32(lanes, vdupq_n_u32(first));
        bad[j] = vdupq_n_u32(0);
    }
    for (size_t i = start; i < end; i += BLOCK) {
        for (size_t j = 0; j < 4; ++j) {
            uint32x4_t v = vsliq_n_u32(vshrq_n_u32(x[j], 19), x[j], 13);
            v = veorq_u32(v, vdupq_n_u32(invert));
            if (reading) bad[j] = vorrq_u32(bad[j], veorq_u32(v, vld1q_u32(p + i + j * 4)));
            else vst1q_u32(p + i + j * 4, v);
            x[j] = vaddq_u32(x[j], vdupq_n_u32(STRIDE * BLOCK));
        }
    }
    return vmaxvq_u32(vorrq_u32(vorrq_u32(bad[0], bad[1]), vorrq_u32(bad[2], bad[3])));
}

static __attribute__((noinline)) void copy_stream(size_t start, size_t end) {
    for (size_t i = start; i < end; i += BLOCK)
        vst1q_u32_x4(b + i, vld1q_u32_x4(a + i));
}

static void *worker(void *arg) {
    int id = *(int *)arg;
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(cpus[id], &one);
    checked(pthread_setaffinity_np(pthread_self(), sizeof one, &one), "setaffinity");
    check_cpu(cpus[id]);
    size_t lo = boundary(id), hi = boundary(id + 1);
    int other = (id + 1) % workers;
    size_t left = boundary(other), right = boundary(other + 1);
    meet();
    if (!id) {
        printf("{\"event\":\"mapped\",\"bytes\":%zu,\"cpus\":[", words * 8);
        for (int j = 0; j < workers; ++j) printf("%s%d", j ? "," : "", cpus[j]);
        puts("]}");
        wait_for('I');
    }
    meet();
    const char phases[] = "IWRC";
    for (size_t mode = 0; mode < sizeof phases - 1; ++mode) {
        char phase = phases[mode];
        uint64_t wall = 0, timed = 0, start = 0, t0 = 0, pass = 0;
        if (!id) {
            if (mode) wait_for(phase);
            start = now();
        }
        meet();
        do {
            uint32_t seed = (uint32_t)phase * UINT32_C(0xaacfe733) +
                            (uint32_t)(pass / 2) * UINT32_C(0x72f35a2d);
            uint32_t invert = pass & 1u ? UINT32_MAX : 0;
            if (phase == 'R' || phase == 'C') {
                stream(a, 0, lo, hi, seed, invert, 0);
                if (phase == 'R') stream(b, words, lo, hi, seed, invert, 0);
                else stream(b, 0, lo, hi, seed, ~invert, 0); /* Poison every destination word. */
#ifdef R76S_LAB
                if (corrupt == 'R' && phase == 'R' && hi == words) b[hi - 1] ^= 1u;
#endif
                __asm__ volatile("dsb ish" ::: "memory");
            }
            meet();
            if (!id) t0 = now();
            meet();
            uint32_t mismatch = 0;
            if (phase == 'C') copy_stream(lo, hi);
            else if (phase == 'R') {
                mismatch = stream(a, 0, lo, hi, seed, invert, 1);
                mismatch |= stream(b, words, lo, hi, seed, invert, 1);
            } else {
                stream(a, 0, lo, hi, seed, invert, 0);
                stream(b, words, lo, hi, seed, invert, 0);
            }
#ifdef R76S_LAB
            if (corrupt == phase && phase != 'R' && hi == words) b[hi - 1] ^= 1u;
#endif
            /* Order completed accesses in the inner-shareable domain. This
             * is not a cache clean or an assertion of DRAM persistence. */
            __asm__ volatile("dsb ish" ::: "memory");
            meet();
            if (!id) timed += now() - t0;
            /* Wait until the leader has stopped the clock before re-reading. */
            meet();
            verify(a, 0, left, right, seed, invert, phase, pass);
            verify(b, phase == 'C' ? 0 : words, left, right, seed, invert, phase, pass);
            meet();
            if (mismatch) fail("NEON read mismatch phase=%c pass=%" PRIu64 " cpu=%d", phase, pass, cpus[id]);
            check_cpu(cpus[id]);
            ++pass;
            meet();
            if (!id) {
                wall = now() - start;
                finished = !mode ? pass == 2 : wall >= duration_ns;
            }
            meet();
        } while (!finished);
        if (!id) {
            if (mincore(a, words * 8, residency)) fail("mincore: %s", strerror(errno));
            for (size_t j = 0; j < pages; ++j)
                if (!(residency[j] & 1)) fail("page %zu not resident after %c", j, phase);
            uint64_t bytes = pass * words * 8;
            uint64_t read_bytes = phase == 'R' ? bytes : (phase == 'C' ? bytes / 2 : 0);
            printf("{\"event\":\"%c\",\"passes\":%" PRIu64 ",\"kernel_ns\":%" PRIu64
                   ",\"wall_ns\":%" PRIu64 ",\"read_bytes\":%" PRIu64
                   ",\"write_bytes\":%" PRIu64 ",\"verified_bytes\":%" PRIu64 ",\"resident_pages\":%zu}\n",
                   phase, pass, timed, wall, read_bytes, bytes - read_bytes, bytes, pages);
        }
    }
    if (!id) wait_for('Q');
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 5 || argc > 4 + MAX_CPUS) fail("launch via r76s-memory-verify");
    struct rlimit core = {0, 0};
    struct stat control;
    if (setrlimit(RLIMIT_CORE, &core) || prctl(PR_SET_PDEATHSIG, SIGKILL) ||
        getppid() != (pid_t)number(argv[1], 1, INT32_MAX) ||
        fstat(STDIN_FILENO, &control) || !S_ISFIFO(control.st_mode)) fail("supervisor missing");
    setvbuf(stdout, NULL, _IOLBF, 0);
    unsigned mib = number(argv[2], 8, 12288);
    duration_ns = number(argv[3], 3, 1800) * UINT64_C(1000000000) / 3;
    workers = argc - 4;
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof allowed, &allowed)) fail("sched_getaffinity");
    for (int j = 0; j < workers; ++j) {
        cpus[j] = (int)number(argv[j + 4], 0, 7);
        if (!CPU_ISSET(cpus[j], &allowed)) fail("CPU%d not available or duplicate", cpus[j]);
        CPU_CLR(cpus[j], &allowed);
    }
#ifdef R76S_LAB
    const char *injection = getenv("R76S_TEST_CORRUPT");
    if (injection) corrupt = *injection;
#endif
    words = mib * MIB / 8;
    a = mmap(NULL, words * 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED || madvise(a, words * 8, MADV_DONTDUMP)) fail("mmap: %s", strerror(errno));
    b = a + words;
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0 || (words * 8) % (size_t)page_size) fail("invalid page size");
    pages = words * 8 / (size_t)page_size;
    residency = calloc(pages, 1);
    if (!residency) fail("allocating residency vector");
    pthread_t threads[MAX_CPUS];
    int ids[MAX_CPUS];
    pthread_attr_t attr;
    checked(pthread_attr_init(&attr), "pthread_attr_init");
    checked(pthread_attr_setstacksize(&attr, 512 * 1024), "pthread_attr_setstacksize");
    checked(pthread_barrier_init(&barrier, NULL, (unsigned)workers), "pthread_barrier_init");
    for (int j = 0; j < workers; ++j) {
        ids[j] = j;
        checked(pthread_create(&threads[j], &attr, worker, ids + j), "pthread_create");
    }
    for (int j = 0; j < workers; ++j) checked(pthread_join(threads[j], NULL), "pthread_join");
    checked(pthread_barrier_destroy(&barrier), "pthread_barrier_destroy");
    checked(pthread_attr_destroy(&attr), "pthread_attr_destroy");
    free(residency);
    if (munmap(a, words * 8)) fail("munmap");
    return 0;
}
