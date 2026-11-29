// teambench: the engine's team product q * 3^(64K) as hydra runs it (a main thread posts to a spinning worker that
// leads the team, then waits and reads the product), with the team's phase timers (hp_team.c, ll_team_prof), in modes
// that bring back one piece of the in-situ cache state at a time:
//   iso   the same q every product, nobody else touches q or z (prodbench's setting)
//   in    main rewrites q before every post (q's lines come from main's core, as the chain's do)
//   out   main reads z after every product (z's lines are shared with main when the next product writes them)
//   both  in, and main adds z into another buffer after every product (as add_into does): main's side of the run
// Every mode's last product is checked against flint_mpn_mul.
//   teambench K an np team [secs] [cpus] [flat]   cpus: main,worker,helper1,... (default 0,1,2,...); np 0: size-optimal;
//   flat 1: ll_team_flat (one post per product, flag barriers between the phases)
// Load around the team (environment): TB_HOG=lo-hi pinned memory copiers, TB_SPIN=lo-hi pinned register spinners,
// TB_FLOAT=n:lo-hi n bursty unpinned memory copiers allowed on cpus lo-hi. TB_CRT=1: ll_team_crt (range CRT).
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
#include <stdatomic.h>
#include <sys/resource.h>
#include <unistd.h>
#include "hp_team.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double cpu(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec * 1e-6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec * 1e-6; }
#if defined(__x86_64__)
static inline void relax(void) { __builtin_ia32_pause(); }
#else
static inline void relax(void) { __asm__ volatile("yield"); }
#endif
static void pin(int c) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(c, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }

typedef struct {
  _Atomic int st; char p0[60];                 // 0 idle, 1 job, 2 done (hydra's worker_t.st)
  const mp_limb_t *a; long an; hp_precomp_t *M; ll_team_t *T; mp_limb_t *z; int cpu;
  unsigned long tpost, tfin, hand, mul, n; char p1[64];
} wk_t;
static void *worker(void *v) {
  wk_t *w = v; pin(w->cpu); pthread_setname_np(pthread_self(), "wteam");
  for (;;) {
    while (atomic_load_explicit(&w->st, memory_order_acquire) != 1) relax();
    unsigned long t0 = ll_team_ticks(); w->hand += t0 - w->tpost;
    if (!w->a) return 0;
    hp_mul_precomp_team(w->z, w->a, w->an, w->M, w->T, 0);
    unsigned long te = ll_team_ticks(); w->mul += te - t0; w->n++; w->tfin = te;
    atomic_store_explicit(&w->st, 2, memory_order_release);
  }
}

// TB_HOG=lo-hi: one thread per cpu in [lo, hi] copying 64 MB buffers back and forth (memory and mesh traffic, as the
// run's big products make)
static void *hog(void *v) { int c = (int)(long)v; pin(c); size_t n = 64u << 20; char *x = malloc(n), *y = malloc(n); memset(x, 1, n); memset(y, 2, n);
  for (;;) { memcpy(y, x, n); memcpy(x, y, n); } return 0; }
// TB_SPIN=lo-hi: one thread per cpu in [lo, hi] spinning in registers (busy neighbours, no memory traffic)
static void *spinner(void *v) { int c = (int)(long)v; pin(c); volatile unsigned long x = 1; unsigned long y = 1;
  for (;;) { for (int i = 0; i < 1000000; i++) y = y * 6364136223846793005UL + 1442695040888963407UL; x = y; } return 0; }
// TB_FLOAT=n:lo-hi: n unpinned threads allowed on [lo, hi], each copying 4 MB and then sleeping 300 us (bursty memory
// traffic and frequent wake-ups, like I/O threads and FLINT's helpers); the scheduler places them
static int FLO, FHI;
static void *floater(void *v) { (void)v; cpu_set_t cs; CPU_ZERO(&cs); for (int c = FLO; c <= FHI; c++) CPU_SET(c, &cs);
  pthread_setaffinity_np(pthread_self(), sizeof cs, &cs);
  size_t n = 4u << 20; char *x = malloc(n), *y = malloc(n); memset(x, 1, n); memset(y, 2, n);
  for (;;) { memcpy(y, x, n); usleep(300); memcpy(x, y, n); usleep(300); } return 0; }
// involuntary context switches of the team (worker "wteam" and helpers "thelp"), from /proc
#include <dirent.h>
static unsigned long team_invol(void) {
  unsigned long sum = 0; DIR *d = opendir("/proc/self/task"); struct dirent *e;
  while (d && (e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    char p[300], nm[32] = "", ln[256]; snprintf(p, sizeof p, "/proc/self/task/%s/comm", e->d_name);
    FILE *f = fopen(p, "r"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
    if (strcmp(nm, "thelp") && strcmp(nm, "wteam")) continue;
    snprintf(p, sizeof p, "/proc/self/task/%s/status", e->d_name);
    if ((f = fopen(p, "r"))) { while (fgets(ln, sizeof ln, f)) if (!strncmp(ln, "nonvoluntary_ctxt_switches:", 27)) sum += strtoul(ln + 27, 0, 10); fclose(f); }
  }
  if (d) closedir(d);
  return sum;
}
int main(int argc, char **argv) {
  if (argc < 5) { fprintf(stderr, "usage: teambench K an np team [secs] [main,worker,helper1,...]\n"); return 2; }
  long K = atol(argv[1]), an = atol(argv[2]); int np = atoi(argv[3]), t = atoi(argv[4]);
  double secs = argc > 5 ? atof(argv[5]) : 0.5;
  int cpus[LL_TEAM_MAX + 1]; for (int i = 0; i <= LL_TEAM_MAX; i++) cpus[i] = i;
  if (argc > 6) { char *s = argv[6]; for (int i = 0; i <= LL_TEAM_MAX && *s; i++) { cpus[i] = (int)strtol(s, &s, 10); if (*s == ',') s++; } }
  if (argc > 7) ll_team_flat = atoi(argv[7]);
  if (getenv("TB_CRT")) ll_team_crt = atoi(getenv("TB_CRT"));
  if (t < 2 || t > LL_TEAM_MAX) { fprintf(stderr, "team 2..%d\n", LL_TEAM_MAX); return 2; }
  pin(cpus[0]);
  int nhog = 0; { const char *h = getenv("TB_HOG"); int lo, hi; if (h && sscanf(h, "%d-%d", &lo, &hi) == 2)
    for (int c = lo; c <= hi; c++) { pthread_t ht; pthread_create(&ht, 0, hog, (void *)(long)c); nhog++; } }
  int nspin = 0; { const char *h = getenv("TB_SPIN"); int lo, hi; if (h && sscanf(h, "%d-%d", &lo, &hi) == 2)
    for (int c = lo; c <= hi; c++) { pthread_t ht; pthread_create(&ht, 0, spinner, (void *)(long)c); nspin++; } }
  int nflo = 0; { const char *h = getenv("TB_FLOAT"); int n; if (h && sscanf(h, "%d:%d-%d", &n, &FLO, &FHI) == 3)
    for (int i = 0; i < n; i++) { pthread_t ht; pthread_create(&ht, 0, floater, 0); nflo++; } }
  double hz; { unsigned long c0 = ll_team_ticks(); double s = now(); while (now() - s < 0.05); hz = (ll_team_ticks() - c0) / (now() - s); }
  double us = 1e6 / hz;
  mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
  long bn = mpz_size(p); const mp_limb_t *b = mpz_limbs_read(p);
  hp_precomp_t M;
  long amax = (long)(K * 1.5849625007211562) + 8; if (an > amax) amax = an + 8;
  if (!(np ? hp_precomp_init_np(&M, b, bn, amax, np) : hp_precomp_init(&M, b, bn, amax))) { fprintf(stderr, "no profile\n"); return 1; }
  ll_team_t *T = ll_team_new(t, cpus + 1, 1L << 24);
  mp_limb_t *src = malloc(8 * an), *a = malloc(8 * an), *z = malloc(8 * (an + bn + 1)), *z0 = malloc(8 * (an + bn)), *sum = calloc(an + bn + 1, 8);
  mpn_random(src, an); src[an - 1] |= 1; memcpy(a, src, 8 * an);
  flint_mpn_mul(z0, an >= bn ? a : b, an >= bn ? an : bn, an >= bn ? b : a, an >= bn ? bn : an);
  wk_t *w = aligned_alloc(64, sizeof *w); memset(w, 0, sizeof *w);
  w->a = a; w->an = an; w->M = &M; w->T = T; w->z = z; w->cpu = cpus[1];
  pthread_t th; pthread_create(&th, 0, worker, w);
  printf("K=%ld q=%ld x %ld limbs, np %lu, %lu bits, transform 2^%lu, team %d%s%s, cpus main %d worker %d helpers", K, an, bn, M.np, M.bits, M.depth, t, ll_team_flat ? " (flat)" : "", ll_team_crt ? " (range CRT)" : "", cpus[0], cpus[1]);
  for (int i = 2; i <= t; i++) printf(" %d", cpus[i]); if (nhog) printf(", %d memory-copy threads", nhog);
  if (nspin) printf(", %d register spinners", nspin);
  if (nflo) printf(", %d bursty floating threads on cpus %d-%d", nflo, FLO, FHI);
  printf("\n");
  static const char *names[4] = {"iso", "in", "out", "both"};
  for (int mode = 0; mode < 4; mode++) {
    int win = mode == 1 || mode == 3, wout = mode >= 2;
    for (int pass = 0; pass < 2; pass++) {          // pass 0: 200 warm-up products, then timed
      unsigned long iv0 = pass ? team_invol() : 0;
      if (pass) { ll_team_prof = 1; ll_team_stats_reset(T); w->hand = w->mul = w->n = 0; }
      double t0 = now(), c0 = cpu(); long reps = 0; unsigned long back = 0, nback = 0, wait = 0;
      for (long r = 0; pass ? now() - t0 < secs : r < 200; r++) {
        if (win) memcpy(a, src, 8 * an);
        w->tpost = ll_team_ticks();
        atomic_store_explicit(&w->st, 1, memory_order_release);
        unsigned long tw = ll_team_ticks();
        while (atomic_load_explicit(&w->st, memory_order_acquire) != 2) relax();
        unsigned long td = ll_team_ticks(); wait += td - tw;
        if (w->tfin > tw) { back += td - w->tfin; nback++; }
        atomic_store_explicit(&w->st, 0, memory_order_relaxed);
        if (mode == 3) mpn_add_n(sum, sum, z, an + bn);
        else if (wout) { mp_limb_t x = 0; for (long i = 0; i < an + bn; i++) x ^= z[i]; sum[0] ^= x; }
        reps++;
      }
      if (!pass) continue;
      ll_team_prof = 0;
      double lat = (now() - t0) / reps, pc = (cpu() - c0) / reps;
      ll_team_stats_t S; ll_team_stats(T, &S); double n = (double)S.n;
      int bad = mpn_cmp(z, z0, an + bn) != 0;
      unsigned long iv = team_invol() - iv0;
      printf("%-4s worker product %.2f us (team product %.2f, overhang %.2f); hand-over %.2f, hand-back %.2f us; loop %.2f us, processor %.1f us per product; %ld products; team preempted %lu times%s\n",
             names[mode], w->mul * us / w->n, S.tot * us / n, S.ovh * us / n, w->hand * us / w->n, nback ? back * us / nback : 0.0, lat * 1e6, pc * 1e6, reps, iv, bad ? "  MISMATCH" : "");
      static const char *ph[3] = {"residues", "transforms", "CRT"};
      for (int q = 0; q < 3; q++)
        printf("     %-10s set-up %.2f  leader share %.2f  leader waits %.2f  helpers start %.2f/%.2f  longest share %.2f  last end %.2f\n", ph[q],
               S.set[q] * us / n, S.lead[q] * us / n, S.wait[q] * us / n, S.hlat[q] * us / n, S.hlat_avg[q] * us / n, S.hwork[q] * us / n, S.hend[q] * us / n);
      printf("     posts finding sleepers %lu/%lu/%lu, leader yields %lu; longest %.1f us; by length (us from: count):", S.sleepers[0], S.sleepers[1], S.sleepers[2], S.yields, S.max * us);
      for (int b = 0; b < 64; b++) if (S.hist[b]) printf(" %.1f:%lu", ll_team_bucket_lo(b) * us, S.hist[b]);
      printf("; last to finish (thread: phases):"); for (int i = 0; i < t; i++) printf(" %d:%lu", i, S.last[i]); printf("\n");
      fflush(stdout);
    }
  }
  if (nhog || nspin || nflo) { fflush(stdout); _exit(0); }
  w->a = 0; w->tpost = ll_team_ticks(); atomic_store(&w->st, 1); pthread_join(th, 0);
  return 0;
}
