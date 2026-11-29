// bigbench (lane PIPE): the engine's big RAM products q * 3^(64K) with cached transforms (hp_mul_precomp, as the
// engine's workers at K >= 16,384 do them), on FLINT's shared pool against a dedicated team that naps between products
// (hp_mul_precomp_team with the range CRT and flat phases). Per point: latency and processor time per product, and the
// product against its window (64 K steps x ns/step). Products are spaced by a gap so pool threads and helpers go idle /
// nap between them, as in the run. Every point's first product is checked against flint_mpn_mul.
//   bigbench [-r ns/step] [-g gap_us] [-s secs] [-p pool_threads,...] [-t team_sizes,...] [-c first_cpu] K[:an] ...
// defaults: -r 1.05 -g 300 -s 0.4 -p 8,6,4 -t 4,6,8 -c 0; an defaults to 1.585 K (the longer child's q). The team
// leader is the calling thread on cpu c, helpers on c+1 ..; the pool is unpinned (FLINT's threads, as in the engine).
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <flint/thread_support.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>
#include "hp_team.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double cpu(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec * 1e-6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec * 1e-6; }
static int parse_list(const char *s, int *v, int max) { int n = 0; while (*s && n < max) { v[n++] = (int)strtol(s, (char **)&s, 10); if (*s == ',') s++; } return n; }

int main(int argc, char **argv) {
  double rate = 1.05, secs = 0.4; long gap = 300; int pools[8] = {8, 6, 4}, npool = 3, teams[8] = {4, 6, 8}, nteam = 3, c0 = 0;
  long Ks[16], As[16]; int nK = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-r")) rate = atof(argv[++i]);
    else if (!strcmp(argv[i], "-g")) gap = atol(argv[++i]);
    else if (!strcmp(argv[i], "-s")) secs = atof(argv[++i]);
    else if (!strcmp(argv[i], "-p")) npool = parse_list(argv[++i], pools, 8);
    else if (!strcmp(argv[i], "-t")) nteam = parse_list(argv[++i], teams, 8);
    else if (!strcmp(argv[i], "-c")) c0 = atoi(argv[++i]);
    else if (nK < 16) { char *c = strchr(argv[i], ':'); Ks[nK] = atol(argv[i]); As[nK++] = c ? atol(c + 1) : 0; }
  }
  if (!nK) { long d[] = {16384, 65536, 262144, 1048576}; for (int i = 0; i < 4; i++) Ks[i] = d[i], As[i] = 0; nK = 4; }
  // FLINT's pool first, at its largest size, so its threads keep the full cpu set (created after the pin below they
  // would inherit the leader's one cpu: session 26's first pool numbers were serial for that reason); pool points
  // then take n - 1 helpers per product as the engine's workers do (_flint_set_num_workers)
  int maxpool = 1; for (int i = 0; i < npool; i++) if (pools[i] > maxpool) maxpool = pools[i];
  flint_set_num_threads(maxpool);
  { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(c0, &cs); sched_setaffinity(0, sizeof cs, &cs); }
  ll_team_t *T[LL_TEAM_MAX + 1] = {0};
  for (int i = 0; i < nteam; i++) { int t = teams[i]; if (t < 2 || t > LL_TEAM_MAX || T[t]) continue;
    int cp[LL_TEAM_MAX]; for (int j = 0; j < t; j++) cp[j] = c0 + j; T[t] = ll_team_new(t, cp, 1L << 10); }   // nap after ~1k pauses
  ll_team_flat = 1; ll_team_crt = 1;
  printf("ns/step %.3f, gap %ld us between products, %.2f s per point; pool unpinned, team on cpus %d..\n", rate, gap, secs, c0);
  for (int ki = 0; ki < nK; ki++) {
    long K = Ks[ki];
    mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
    long bn = mpz_size(p), amax = (long)(K * 1.5849625007211562) + 8, an = As[ki] ? As[ki] : amax - 8;
    const mp_limb_t *b = mpz_limbs_read(p);
    hp_precomp_t M;
    _flint_set_num_workers(maxpool - 1);   // build and check on the whole pool
    double tb = now();
    if (!hp_precomp_init(&M, b, bn, amax)) { printf("K=%ld: no profile\n", K); mpz_clear(p); continue; }
    double tpre = now() - tb, window = 64.0 * K * rate * 1e-9;
    mp_limb_t *a = malloc(8 * an), *z0 = malloc(8 * (an + bn)), *z = malloc(8 * (an + bn));
    mpn_random(a, an); a[an - 1] |= 1;
    if (an >= bn) flint_mpn_mul(z0, a, an, b, bn); else flint_mpn_mul(z0, b, bn, a, an);
    printf("K=%ld q=%ld x %ld limbs: np %lu, %lu bits, transform 2^%lu, cached transform %.0f MB (built in %.2f s); window %.3f ms\n",
           K, an, bn, M.np, M.bits, M.depth, M.np * M.stride * 8 / 1048576.0, tpre, window * 1e3);
    double t1th; { _flint_set_num_workers(0); hp_mul_precomp(z, a, an, &M); double c1 = cpu(), t1 = now(); hp_mul_precomp(z, a, an, &M); t1th = now() - t1;
      printf("  one thread: %8.3f ms per product (%.2f of the window), processor %.3f ms\n", t1th * 1e3, t1th / window, (cpu() - c1) * 1e3); }
    for (int mode = 0; mode < npool + nteam; mode++) {
      int pool = mode < npool, n = pool ? pools[mode] : teams[mode - npool];
      if (!pool && !T[n]) continue;
      if (pool) _flint_set_num_workers(n - 1);
      long reps = 0; double lat = 0, pc = 0; int bad = 0;
      ll_team_prof = !pool; if (!pool) ll_team_stats_reset(T[n]);
      double t_end = now() + secs;
      while (reps < 2 || now() < t_end) {
        usleep(gap);
        memset(z, 0, 8 * (an + bn));
        double c1 = cpu(), t1 = now();
        if (pool) hp_mul_precomp(z, a, an, &M); else hp_mul_precomp_team(z, a, an, &M, T[n], 0);
        double t2 = now(), c2 = cpu();
        if (reps == 0) bad = mpn_cmp(z, z0, an + bn) != 0;
        else { lat += t2 - t1; pc += c2 - c1; }     // the first product (cold) is the check
        reps++;
      }
      ll_team_prof = 0;
      double l = lat / (reps - 1), c = pc / (reps - 1);
      printf("  %s %2d: %8.3f ms per product (%.2f of the window), processor %8.3f ms (%.2f cpus busy on average; time efficiency %.2f, processor efficiency %.2f)%s",
             pool ? "pool" : "team", n, l * 1e3, l / window, c * 1e3, c / l, t1th / (n * l), t1th / c, bad ? "  MISMATCH" : "");
      if (!pool) {
        ll_team_stats_t S; ll_team_stats(T[n], &S); double u = 1e3 / (double)S.n;   // ticks -> fraction of the product
        double tot = (double)S.tot;
        printf("; phases %% residues/transforms/CRT %.0f/%.0f/%.0f, sleepers at post %lu of %lu", 100.0 * (S.set[0] + S.lead[0] + S.wait[0]) / tot,
               100.0 * (S.set[1] + S.lead[1] + S.wait[1]) / tot, 100.0 * (S.set[2] + S.lead[2] + S.wait[2]) / tot, S.sleepers[0], S.n);
        (void)u;
      }
      printf("\n"); fflush(stdout);
    }
    free(a); free(z0); free(z); hp_precomp_clear(&M); mpz_clear(p);
  }
  return 0;
}
