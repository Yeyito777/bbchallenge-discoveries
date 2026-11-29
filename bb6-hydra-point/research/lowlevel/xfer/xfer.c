// Cost of the engine's hand-off pattern between two pinned cores: thread A writes n limbs (a worker's product),
// raises a flag; thread B waits for it and adds the n limbs into its own buffer (main's add_into), raises a flag
// back. Reports ns per round trip and ns per limb, for core pairs given on the command line.
//   xfer CPU_A CPU_B [CPU_A2 CPU_B2 ...]
#define _GNU_SOURCE
#include <gmp.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#if defined(__x86_64__)
#include <x86intrin.h>
static inline void relax(void) { _mm_pause(); }
#else
static inline void relax(void) { __asm__ volatile("yield"); }
#endif
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void pin(int c) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(c, &s); pthread_setaffinity_np(pthread_self(), sizeof s, &s); }
typedef struct { _Atomic long turn; char pad[56]; mp_limb_t *buf; long n, rounds; int cpu; } sh_t;
static void *producer(void *v) {
  sh_t *s = v; pin(s->cpu);
  for (long r = 0; r < s->rounds; r++) {
    while (atomic_load_explicit(&s->turn, memory_order_acquire) != 2 * r) relax();
    for (long i = 0; i < s->n; i++) s->buf[i] = (mp_limb_t)(r * 0x9e3779b97f4a7c15ULL + i);   // the "product"
    atomic_store_explicit(&s->turn, 2 * r + 1, memory_order_release);
  }
  return 0;
}
int main(int argc, char **argv) {
  long ns[] = {0, 8, 64, 512, 4096, 32768};
  for (int a = 1; a + 1 < argc; a += 2) {
    int ca = atoi(argv[a]), cb = atoi(argv[a + 1]);
    for (unsigned k = 0; k < sizeof ns / sizeof ns[0]; k++) {
      long n = ns[k], rounds = n <= 512 ? 200000 : n <= 4096 ? 40000 : 5000;
      sh_t s = {0}; s.n = n; s.rounds = rounds; s.cpu = ca;
      s.buf = aligned_alloc(64, 8 * (n + 8)); mp_limb_t *acc = aligned_alloc(64, 8 * (n + 8));
      for (long i = 0; i < n + 8; i++) acc[i] = s.buf[i] = 0;
      pin(cb);
      pthread_t th; pthread_create(&th, 0, producer, &s);
      double t0 = now();
      for (long r = 0; r < rounds; r++) {
        while (atomic_load_explicit(&s.turn, memory_order_acquire) != 2 * r + 1) relax();
        if (n) mpn_add_n(acc, acc, s.buf, n);                                                     // main's add
        atomic_store_explicit(&s.turn, 2 * r + 2, memory_order_release);
      }
      double t = (now() - t0) / rounds;
      pthread_join(th, 0);
      printf("cpus %3d -> %3d  n=%6ld  round trip %8.1f ns  %6.2f ns/limb  (%lu)\n", ca, cb, n, t * 1e9, n ? t * 1e9 / n : 0.0, (unsigned long)acc[0]);
      fflush(stdout); free(s.buf); free(acc);
    }
  }
}
