// SPDX-License-Identifier: GPL-2.0-only
// Actual execution after each wake, independent of scheduler trace ABI.
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

static uint64_t now(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) exit(2);
    return (uint64_t)t.tv_sec * 1000000000ULL + t.tv_nsec;
}

static unsigned number(const char *s, unsigned lo, unsigned hi) {
    char *end;
    unsigned long n = strtoul(s, &end, 10);
    if (!*s || *end || n < lo || n > hi) exit(2);
    return n;
}

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5) {
        fprintf(stderr, "usage: %s samples work_iterations pause_us [rotate_after_pin]\n", argv[0]);
        return 2;
    }
    unsigned samples=number(argv[1],1,1000000), iterations=number(argv[2],1,10000000);
    unsigned us=number(argv[3],0,1000000);
    int rotate=argc==5 ? (int)number(argv[4],0,1) : 0;
    unsigned hits[8]={0}, finished[8]={0}, allowed[8]={0}, ncpu=0;
    uint64_t x=0x27ed44d6b16ca021ULL, total=0, worst=0;
    cpu_set_t mask, one;
    if (sched_getaffinity(0, sizeof(mask), &mask)) return 2;
    for (int cpu=0;cpu<8;cpu++)
        if(CPU_ISSET(cpu,&mask)) allowed[ncpu++]=(unsigned)cpu;
    if(!ncpu || (unsigned)CPU_COUNT(&mask)!=ncpu) return 2;
    uint64_t start=now();
    for(unsigned i=0;i<samples;i++) {
        if(rotate) {
            CPU_ZERO(&one);
            CPU_SET(allowed[i%ncpu], &one);
            if (sched_setaffinity(0,sizeof(one),&one) ||
                sched_setaffinity(0,sizeof(mask),&mask)) return 2;
        }
        if (us) {
            struct timespec delay = { .tv_sec = us/1000000, .tv_nsec = us%1000000*1000 };
            while(nanosleep(&delay,&delay) && errno==EINTR) {}
        }
        int cpu=sched_getcpu();
        if(cpu<0 || cpu>7 || !CPU_ISSET(cpu,&mask)) return 3;
        hits[cpu]++;
        uint64_t t=now();
        for(unsigned j=0;j<iterations;j++) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            x *= 0x2545f4914f6cdd1dULL;
        }
        /* Keep the work inside the timed section even with LTO. */
        __asm__ __volatile__("" : "+r"(x) : : "memory");
        uint64_t dt=now()-t;
        total+=dt;
        if (dt>worst) worst=dt;
        cpu=sched_getcpu();
        if(cpu<0 || cpu>7 || !CPU_ISSET(cpu,&mask)) return 3;
        finished[cpu]++;
    }
    uint64_t elapsed=now()-start;
    printf("{\"samples\":%u,\"work\":%u,\"sleep_us\":%u,\"rotate\":%d,\"start\":[",samples,iterations,us,rotate);
    for(int i=0;i<8;i++)printf("%s%u",i?",":"",hits[i]);
    printf("],\"end\":[");
    for(int i=0;i<8;i++)printf("%s%u",i?",":"",finished[i]);
    printf("],\"work_ns\":%" PRIu64 ",\"slowest_ns\":%" PRIu64 ",\"elapsed_ns\":%" PRIu64 ",\"value\":\"%016" PRIx64 "\"}\n",total,worst,elapsed,x);
    return 0;
}
