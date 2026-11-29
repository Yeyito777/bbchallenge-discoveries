// prodbench: latency of the engine's product q * 3^(64K) at the shapes the first worker depths above the pipeline see
// (q of K and 1.585K limbs), on a team of 1-12 threads pinned next to the caller, for each CRT profile (the size-optimal
// one, and at least 5-8 primes: shorter transforms, one prime per thread). Every product is checked against
// flint_mpn_mul. Processor time per product is measured (getrusage), so the team's spinning is counted.
//   prodbench [secs per point] [maxteam] [K | K:an | split:K:an:t ...]   (defaults 0.25, 12, 256 512 1024)
// K:an measures an x 3^(64K) only; split:K:an:t splits q (an limbs) into halves, each on its own team of t threads at
// the same time (a second leader thread), then adds the high half's product in (the lead's proposal for the first
// child's product).
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include <stdatomic.h>
#include "hp_team.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double cpu(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec * 1e-6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec * 1e-6; }

int main(int argc, char **argv) {
  double secs = argc > 1 ? atof(argv[1]) : 0.25; int maxth = argc > 2 ? atoi(argv[2]) : 12;
  long Ks[16], Ka[16]; int nK = 0; char *splits[16]; int nS = 0;
  for (int i = 3; i < argc && nK < 16; i++) {
    if (!strncmp(argv[i], "split:", 6)) { if (nS < 16) splits[nS++] = argv[i]; continue; }
    char *c = strchr(argv[i], ':'); Ks[nK] = atol(argv[i]); Ka[nK++] = c ? atol(c + 1) : 0;
  }
  if (!nK && nS) goto do_splits;
  if (!nK) { Ks[0] = 256; Ks[1] = 512; Ks[2] = 1024; Ka[0] = Ka[1] = Ka[2] = 0; nK = 3; }
  if (maxth > LL_TEAM_MAX) maxth = LL_TEAM_MAX;
  { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(0, &cs); sched_setaffinity(0, sizeof cs, &cs); }
  int cpus[LL_TEAM_MAX]; for (int i = 0; i < LL_TEAM_MAX; i++) cpus[i] = i;
  ll_team_t *T[LL_TEAM_MAX + 1] = {0};
  for (int n = 2; n <= maxth; n++) T[n] = ll_team_new(n, cpus, 0);   // one team per size; idle teams nap after ~2^16 pauses, so only the timed team spins
  gmp_randstate_t rs; gmp_randinit_default(rs);
  int nps[] = {0, 5, 6, 7, 8};
  for (int ki = 0; ki < nK; ki++) {
    long K = Ks[ki];
    mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
    long bn = mpz_size(p), amax = (long)(K * 1.5849625007211562) + 8;
    const mp_limb_t *b = mpz_limbs_read(p);
    long ans[2] = {K, bn};                               // first child's q (K limbs), second child's (~1.585 K)
    int nan = 2; if (Ka[ki]) { ans[0] = Ka[ki]; nan = 1; amax = Ka[ki] + 8; }   /* a cached transform sized for this q */
    for (int ai = 0; ai < nan; ai++) {
      long an = ans[ai];
      mp_limb_t *a = malloc(8 * an), *z0 = malloc(8 * (an + bn)), *z1 = malloc(8 * (an + bn));
      mpn_random(a, an); a[an - 1] |= 1;
      flint_mpn_mul(z0, an >= bn ? a : b, an >= bn ? an : bn, an >= bn ? b : a, an >= bn ? bn : an);
      double t0 = now(); long reps = 0;
      do { flint_mpn_mul(z1, an >= bn ? a : b, an >= bn ? an : bn, an >= bn ? b : a, an >= bn ? bn : an); reps++; } while (now() - t0 < secs);
      printf("K=%ld q=%ld x %ld: flint_mpn_mul 1 thread %.1f us\n", K, an, bn, (now() - t0) / reps * 1e6);
      for (int pi = 0; pi < 5; pi++) {
        hp_precomp_t M;
        if (!hp_precomp_init_np(&M, b, bn, amax, nps[pi])) { printf("  np>=%d: no profile\n", nps[pi]); continue; }
        if (pi && M.np < (unsigned long)nps[pi]) { hp_precomp_clear(&M); continue; }
        printf("  np %lu bits %lu transform 2^%lu%s:", M.np, M.bits, M.depth, pi ? "" : " (size-optimal)");
        int bad = 0;
        for (int n = 1; n <= maxth; n++) {
          memset(z1, 0, 8 * (an + bn));
          if (n == 1) hp_mul_precomp(z1, a, an, &M); else hp_mul_precomp_team(z1, a, an, &M, T[n], n);
          bad += mpn_cmp(z0, z1, an + bn) != 0;
          for (int w = 0; w < 50; w++) { if (n == 1) hp_mul_precomp(z1, a, an, &M); else hp_mul_precomp_team(z1, a, an, &M, T[n], n); }
          double c0 = cpu(); t0 = now(); reps = 0;
          do { if (n == 1) hp_mul_precomp(z1, a, an, &M); else hp_mul_precomp_team(z1, a, an, &M, T[n], n); reps++; } while (now() - t0 < secs);
          double lat = (now() - t0) / reps, pc = (cpu() - c0) / reps;
          printf(" %d:%.1f/%.0f", n, lat * 1e6, pc * 1e6);
        }
        printf("  (threads:latency us/processor us)%s\n", bad ? "  MISMATCH" : "");
        hp_precomp_clear(&M);
      }
      free(a); free(z0); free(z1);
    }
    mpz_clear(p);
  }
do_splits:
  for (int si = 0; si < nS; si++) {
    long K = 0, an = 0; int t = 0;
    if (sscanf(splits[si], "split:%ld:%ld:%d", &K, &an, &t) != 3 || t < 1 || 2 * t > LL_TEAM_MAX * 2) { printf("bad %s\n", splits[si]); continue; }
    mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
    long bn = mpz_size(p), h = an / 2, hn = an - h;
    const mp_limb_t *b = mpz_limbs_read(p);
    mp_limb_t *a = malloc(8 * an), *z0 = malloc(8 * (an + bn)), *z1 = malloc(8 * (an + bn + 1)), *z2 = malloc(8 * (hn + bn));
    mpn_random(a, an); a[an - 1] |= 1;
    flint_mpn_mul(z0, an >= bn ? a : b, an >= bn ? an : bn, an >= bn ? b : a, an >= bn ? bn : an);
    hp_precomp_t M; hp_precomp_init(&M, b, bn, hn + 8);
    int ca[LL_TEAM_MAX], cb[LL_TEAM_MAX]; for (int i = 0; i < t; i++) { ca[i] = i; cb[i] = t + i; }
    ll_team_t *TA = ll_team_new(t, ca, 1L << 24), *TB = ll_team_new(t, cb, 1L << 24);
    struct sj { const mp_limb_t *a; long an; hp_precomp_t *M; ll_team_t *T; int t; mp_limb_t *z; _Atomic int go, done; int cpu; } J = {a + h, hn, &M, TB, t, z2, 0, 0, t};
    void *leader(void *v) { struct sj *j = v; cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(j->cpu, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs);
      int g = 0; for (;;) { while (atomic_load(&j->go) == g) ; g = atomic_load(&j->go); if (g < 0) return 0;
        hp_mul_precomp_team(j->z, j->a, j->an, j->M, j->T, j->t); atomic_store(&j->done, g); } }
    pthread_t th; pthread_create(&th, 0, leader, &J);
    int g = 0, bad = 0;
    double c0 = 0, t0 = 0; long reps = 0;
    for (int phase = 0; phase < 2; phase++) {
      if (phase) { c0 = cpu(); t0 = now(); }
      for (long r = 0; phase ? (now() - t0 < secs) : r < 50; r++) {
        atomic_store(&J.go, ++g);                                   // high half on team B, low half here on team A
        hp_mul_precomp_team(z1, a, h, &M, TA, t);                     // z1[0 .. h + bn) = q_lo * P
        z1[h + bn] = 0; for (long i = h + bn + 1; i < an + bn + 1; i++) z1[i] = 0;
        while (atomic_load(&J.done) != g) ;
        mpn_add(z1 + h, z1 + h, an + bn + 1 - h, z2, hn + bn);         // + (q_hi * P) << 64h
        if (!phase && mpn_cmp(z0, z1, an + bn)) bad++;
        if (phase) reps++;
      }
    }
    double lat = (now() - t0) / reps, pc = (cpu() - c0) / reps;
    printf("split K=%ld q=%ld (halves %ld + %ld) x %ld, two teams of %d (np %lu, transform 2^%lu): %.1f us, processor %.0f us%s\n",
           K, an, h, hn, bn, t, M.np, M.depth, lat * 1e6, pc * 1e6, bad ? "  MISMATCH" : "");
    atomic_store(&J.go, -1); pthread_join(th, 0);
    free(a); free(z0); free(z1); free(z2); mpz_clear(p);
  }
  return 0;
}
