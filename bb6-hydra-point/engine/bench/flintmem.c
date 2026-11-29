// RSS and processor time of one flint_mpn_mul (an x bn limbs) at T threads: scratch above the operands and output
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
static long rss_kb(void) { FILE *f = fopen("/proc/self/status", "r"); char l[256]; long v = 0; while (fgets(l, sizeof l, f)) if (!strncmp(l, "VmHWM:", 6)) v = atol(l + 6); fclose(f); return v; }
static double cpu(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec * 1e-6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec * 1e-6; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int c, char **v) {
  size_t an = strtoull(v[1], 0, 10), bn = strtoull(v[2], 0, 10); int T = atoi(v[3]);
  flint_set_num_threads(T);
  mp_limb_t *a = malloc(an * 8), *b = malloc(bn * 8), *z = malloc((an + bn) * 8);
  for (size_t i = 0; i < an; i++) a[i] = i * 0x9E3779B97F4A7C15ull + 1; for (size_t i = 0; i < bn; i++) b[i] = i * 0xC2B2AE3D27D4EB4Full + 7;
  memset(z, 0, (an + bn) * 8);
  long r0 = rss_kb(); double c0 = cpu(), t0 = now();
  flint_mpn_mul(z, a, an, b, bn);
  double t1 = now(), c1 = cpu(); long r1 = rss_kb();
  double zb = (an + bn) * 8.0;
  printf("flint %zu x %zu (z %.2f GB) %d thr: %.2f s, %.1f core-s/GB of output, scratch %.2f GB = %.2f x z (RSS before %.2f GB)\n",
         an, bn, zb / 1e9, T, t1 - t0, (c1 - c0) / (zb / 1e9), (r1 - r0) / 1e6 * 1.024, (r1 - r0) * 1024.0 / zb, r0 * 1024 / 1e9);
  return (int)(z[1] & 0);
}
