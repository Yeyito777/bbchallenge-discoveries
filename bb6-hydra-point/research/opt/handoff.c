// Round-trip latency of a job handoff between two spinning threads (chain -> worker -> chain), whale.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <sched.h>
static _Atomic uint64_t req __attribute__((aligned(128))), ack __attribute__((aligned(128)));
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void *w(void *a) { (void)a; uint64_t s = 0; for (;;) { uint64_t r; while ((r = atomic_load_explicit(&req, memory_order_acquire)) == s) __builtin_ia32_pause(); s = r; atomic_store_explicit(&ack, s, memory_order_release); } }
int main(int argc, char **argv) {
  int c0 = argc > 1 ? atoi(argv[1]) : 0, c1 = argc > 2 ? atoi(argv[2]) : 1;
  pthread_t t; pthread_create(&t, 0, w, 0);
  cpu_set_t s; CPU_ZERO(&s); CPU_SET(c1, &s); pthread_setaffinity_np(t, sizeof s, &s);
  CPU_ZERO(&s); CPU_SET(c0, &s); pthread_setaffinity_np(pthread_self(), sizeof s, &s);
  for (int rep = 0; rep < 3; rep++) {
    int n = 200000; double best = 1e9, t0 = now();
    for (uint64_t i = 1; i <= (uint64_t)n; i++) { double a = now(); atomic_store_explicit(&req, i + rep * 1000000ULL, memory_order_release);
      while (atomic_load_explicit(&ack, memory_order_acquire) != i + rep * 1000000ULL) __builtin_ia32_pause(); double b = now(); if (b - a < best) best = b - a; }
    printf("cores %d<->%d: mean round trip %.0f ns, min %.0f ns\n", c0, c1, (now() - t0) / n * 1e9, best * 1e9);
  }
}
