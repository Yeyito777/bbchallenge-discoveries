// pipebench: speed of pipe_A on back-to-back nodes, plus the parts it is made of.
//   pipebench -S stages -c chunk -m mode -K limbs [-n inlimbs] [-r nodes] [-cpu first | -cpus a,b,c,...] [-l local0] [-q]
// Node = H^(64K) of a fresh random n-limb input (default n = K: the B(r, K) node of DESIGN). Prints ns per node and
// per step; with the _stats build also each stage's busy fraction (time not spent waiting for a neighbour,
// relative to the node's wall time on that stage) and stage 0's leaf share.
#define _GNU_SOURCE
#include "pipe.h"
#include <gmp.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include "ll_kern2.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static uint64_t R = 0x243f6a8885a308d3ull;
static uint64_t rnd(void) { R ^= R << 13; R ^= R >> 7; R ^= R << 17; return R; }

int main(int argc, char **argv) {
  double secs = 0; int pf = 0, needonly = 0, kern = 1, S = 8, c = 16, mode = 1, local0 = 1, cpu0 = -1, quiet = 0; int msg = 0; int early = 0, fF = 0, fG = 1, fF2 = 0, fG2 = 1; uint64_t K = 64; size_t n = 0; long reps = 2000;
  int cpus[1024], ncpus = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-S")) S = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-c")) c = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-m")) mode = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-K")) K = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-n")) n = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-r")) reps = atol(argv[++i]);
    else if (!strcmp(argv[i], "-l")) local0 = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-k")) kern = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-pf")) pf = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-e")) early = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-msg")) msg = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-fold")) { fF = atoi(argv[++i]); fG = atoi(argv[++i]); fF2 = atoi(argv[++i]); fG2 = atoi(argv[++i]); }
    else if (!strcmp(argv[i], "-q")) quiet = 1;
    else if (!strcmp(argv[i], "-secs")) secs = atof(argv[++i]);
    else if (!strcmp(argv[i], "-need")) needonly = 1;
    else if (!strcmp(argv[i], "-cpu")) cpu0 = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-cpus")) { char *t = strdup(argv[++i]); for (char *q = strtok(t, ","); q; q = strtok(0, ",")) cpus[ncpus++] = atoi(q); }
    else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
  }
  if (!n) n = K;
  if (ncpus) { cpu0 = cpus[0]; }
  else if (cpu0 >= 0) { for (int j = 0; j < S; j++) cpus[j] = cpu0 + j; ncpus = S; }
  if (cpu0 >= 0) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(cpu0, &cs); pthread_setaffinity_np(pthread_self(), sizeof cs, &cs); }
  int need = pipe_stages_needed(c, n, K);
  if (needonly) { printf("%d\n", need); return 0; }
  if (need > S) { fprintf(stderr, "node needs %d stages, have %d\n", need, S); return 2; }
  pipe_t *p = pipe_new_fold(S, c, mode, ncpus ? cpus + 1 : 0, fF ? fF : 1 << 30, fG, fF2, fG2);
  pipe_set_local0(p, local0); pipe_set_kernel(p, kern); pipe_set_prefetch(p, pf); pipe_set_early(p, early); pipe_set_msg(p, msg);
  size_t oc = pipe_outcap(p, n, K);
  enum { NB = 16 };
  mp_limb_t *in[NB], *out = aligned_alloc(64, (oc + 8) * 8);
  for (int i = 0; i < NB; i++) { in[i] = aligned_alloc(64, (n + 8) * 8); for (size_t k = 0; k < n; k++) in[i][k] = rnd(); in[i][n - 1] |= 1; }
  long warm = secs > 0 ? 1000 : reps / 10 + 10;
  for (long r = 0; r < warm; r++) pipe_A(p, out, in[r % NB], n, K);       // warm up
  pipe_stats_reset(p);
  struct rusage u0, u1; getrusage(RUSAGE_SELF, &u0);
  double t0 = now();
  if (secs > 0) { long r = 0; for (;; r++) { pipe_A(p, out, in[r % NB], n, K); if ((r & 255) == 255 && now() - t0 >= secs) break; } reps = r + 1; }   // -secs: run for that long
  else for (long r = 0; r < reps; r++) pipe_A(p, out, in[r % NB], n, K);
  double wall = now() - t0, t = wall / reps;
  getrusage(RUSAGE_SELF, &u1);
  double cpu = (u1.ru_utime.tv_sec - u0.ru_utime.tv_sec) + (u1.ru_utime.tv_usec - u0.ru_utime.tv_usec) * 1e-6
             + (u1.ru_stime.tv_sec - u0.ru_stime.tv_sec) + (u1.ru_stime.tv_usec - u0.ru_stime.tv_usec) * 1e-6;
  pipe_stage_stat_t st[1024];
  pipe_stats(p, st, S);
  double sbusy = 0, swait = 0, sidle = 0, snap = 0;
  for (int j = 1; j < S; j++) { sbusy += st[j].busy; swait += st[j].wait; sidle += st[j].idle; snap += st[j].nap; }
  // parts: leaf of one block (LOWLEVEL's kernel on c limbs), the stage products with both kernels
  ll2_init();
  mp_limb_t Y[64], O[128], X[64];
  for (int i = 0; i <= c; i++) Y[i] = rnd();
  long it = 20000; double a = now();
  for (long i = 0; i < it; i++) { X[0] = Y[0] + i; memcpy(X + 1, Y + 1, (c - 1) * 8); ll2_A(O, X, c, c); __asm__ volatile("" ::: "memory"); }
  double tleaf = (now() - a) / it;
  double tleafc; int lbad = pipe_leaf_bench(c, &tleafc);
  if (getenv("PIPE_SLICEBENCH")) {      // column slices of q x 3^(64K) at the pipeline depth's shapes
    for (int s = 0; s < 3; s++) { size_t an = s == 0 ? 512 : s == 1 ? 812 : 300, bn = 812; double ns; int bad = pipe_slice_bench(an, bn, 16, &ns);
      printf("  slices %zu x %zu (16 columns each): %.3f ns per MAC, whole product %.1f us on one thread, %d mismatches\n", an, bn, ns, ns * an * bn * 1e-3, bad); }
  }
  double kf[2], kz[2], kl[2]; int kbad = 0;
  for (int k = 0; k < 2; k++) kbad += pipe_kernel_bench(c, k, &kf[k], &kz[k], &kl[k]);
  double tmul = kf[kern], tlo = kl[kern]; int pn = (int)((64 * c * 1.584962500721156) / 64) + 1;
  uint64_t nb = K / c;
  printf("pipebench S=%d (need %d) c=%d mode=%d early=%d local0=%d kern=%d pf=%d K=%lu n=%zu: %.3f us/node, %.3f ns/step, %.3f us/block; leaf %.3f us/block, "
         "stage product %dx%d %.3f us, short product %.3f us\n",
         S, need, c, mode, early, local0, kern, pf, (unsigned long)K, n, t * 1e6, t * 1e9 / (64.0 * K), t * 1e6 / nb, tleaf * 1e6, c + 1, pn, tmul * 1e6, tlo * 1e6);
  printf("  leaf: pipeline's %.3f us/block (ll2_A %.3f), %d mismatches against ll2_A\n", tleafc * 1e6, tleaf * 1e6, lbad);
  if (!quiet) printf("  kernels (us, GMP / unrolled): stage product %.3f / %.3f, overflow product %.3f / %.3f, short product %.3f / %.3f; %d mismatches\n",
                     kf[0] * 1e6, kf[1] * 1e6, kz[0] * 1e6, kz[1] * 1e6, kl[0] * 1e6, kl[1] * 1e6, kbad);
  printf("  wall %.3f s, processor %.3f s (%.1f cores busy of %d threads), maxrss %.1f MB; stages 1..%d: working %.3f s, "
         "spinning in nodes %.3f s, between nodes %.3f s, napping %.3f s; core-ns per step (S threads) %.2f, (processor) %.2f\n",
         wall, cpu, cpu / wall, S, u1.ru_maxrss / 1024.0, S - 1, sbusy, swait, sidle, snap, t * 1e9 / (64.0 * K) * S, cpu * 1e9 / (64.0 * K * reps));
  if (st[0].nodes > 0 && !quiet) {
    double wall = st[0].busy + st[0].wait;
    printf("  stage 0: busy %.1f%% (leaf %.1f%%), waiting %.1f%%; per block busy %.3f us, leaf %.3f us, wait %.3f us\n",
           100 * st[0].busy / wall, 100 * st[0].leaf / wall, 100 * st[0].wait / wall,
           st[0].busy / st[0].blocks * 1e6, st[0].leaf / st[0].blocks * 1e6, st[0].wait / st[0].blocks * 1e6);
    printf("  stage busy%%:");
    for (int j = 1; j < S; j++) if (st[j].nodes > 0) printf(" %d:%.0f", j, 100 * st[j].busy / (st[j].busy + st[j].wait));
    printf("\n  stage node time / stage-0 node time:");
    for (int j = 1; j < S; j++) if (st[j].nodes > 0) printf(" %d:%.2f", j, (st[j].busy + st[j].wait) / st[j].nodes / (wall / st[0].nodes));
    printf("\n");
  }
  pipe_free(p);
  return 0;
}
