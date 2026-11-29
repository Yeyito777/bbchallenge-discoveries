// mulbench: Graviton4's integer multiply throughput and latency (MUL, UMULH, MUL+UMULH pairs, MADD), 8 independent
// chains per loop for throughput, 1 chain for latency. Reports cycles per instruction at the clock given (GHz).
//   mulbench [GHz]
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#define N 20000000L
int main(int argc, char **argv) {
#if defined(__aarch64__)
  double ghz = argc > 1 ? atof(argv[1]) : 2.8;
  uint64_t c = 0x9e3779b97f4a7c15ull, a0 = 1, a1 = 2, a2 = 3, a3 = 4, a4 = 5, a5 = 6, a6 = 7, a7 = 8, h0 = 0, h1 = 0, h2 = 0, h3 = 0;
  double t;
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("mul %0,%0,%8\n\tmul %1,%1,%8\n\tmul %2,%2,%8\n\tmul %3,%3,%8\n\tmul %4,%4,%8\n\tmul %5,%5,%8\n\tmul %6,%6,%8\n\tmul %7,%7,%8"
    : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3), "+r"(a4), "+r"(a5), "+r"(a6), "+r"(a7) : "r"(c));
  printf("MUL   x8 independent: %.2f cycles per MUL\n", (now() - t) * ghz * 1e9 / (8.0 * N));
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("umulh %0,%0,%8\n\tumulh %1,%1,%8\n\tumulh %2,%2,%8\n\tumulh %3,%3,%8\n\tumulh %4,%4,%8\n\tumulh %5,%5,%8\n\tumulh %6,%6,%8\n\tumulh %7,%7,%8"
    : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3), "+r"(a4), "+r"(a5), "+r"(a6), "+r"(a7) : "r"(c));
  printf("UMULH x8 independent: %.2f cycles per UMULH\n", (now() - t) * ghz * 1e9 / (8.0 * N));
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("mul %4,%0,%8\n\tumulh %5,%0,%8\n\tmul %6,%1,%8\n\tumulh %7,%1,%8\n\tmul %4,%2,%8\n\tumulh %5,%2,%8\n\tmul %6,%3,%8\n\tumulh %7,%3,%8"
    : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3), "=&r"(h0), "=&r"(h1), "=&r"(h2), "=&r"(h3) : "r"(c));
  printf("MUL+UMULH pairs (inputs fixed): %.2f cycles per multiply\n", (now() - t) * ghz * 1e9 / (8.0 * N));
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("madd %0,%0,%8,%1\n\tmadd %1,%1,%8,%2\n\tmadd %2,%2,%8,%3\n\tmadd %3,%3,%8,%4\n\tmadd %4,%4,%8,%5\n\tmadd %5,%5,%8,%6\n\tmadd %6,%6,%8,%7\n\tmadd %7,%7,%8,%0"
    : "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3), "+r"(a4), "+r"(a5), "+r"(a6), "+r"(a7) : "r"(c));
  printf("MADD  x8 (accumulate from the next chain): %.2f cycles per MADD\n", (now() - t) * ghz * 1e9 / (8.0 * N));
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("mul %0,%0,%1\n\tmul %0,%0,%1\n\tmul %0,%0,%1\n\tmul %0,%0,%1" : "+r"(a0) : "r"(c));
  printf("MUL   latency: %.2f cycles\n", (now() - t) * ghz * 1e9 / (4.0 * N));
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("umulh %0,%0,%1\n\torr %0,%0,#1\n\tumulh %0,%0,%1\n\torr %0,%0,#1" : "+r"(a0) : "r"(c));
  printf("UMULH latency (+1 ORR): %.2f cycles\n", (now() - t) * ghz * 1e9 / (2.0 * N));
  t = now();
  for (long i = 0; i < N; i++) __asm__ volatile("madd %0,%2,%1,%0\n\tmadd %0,%2,%1,%0\n\tmadd %0,%2,%1,%0\n\tmadd %0,%2,%1,%0" : "+r"(a0) : "r"(c), "r"(a1));
  printf("MADD  latency through the accumulate input: %.2f cycles\n", (now() - t) * ghz * 1e9 / (4.0 * N));
  printf("[%llu]\n", (unsigned long long)(a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + h0 + h1 + h2 + h3));
#endif
  return 0;
}
