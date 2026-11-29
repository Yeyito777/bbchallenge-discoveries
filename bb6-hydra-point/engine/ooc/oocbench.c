// oocbench: check ooc_mul against flint_mpn_mul (small sizes) and time it.
//   oocbench AN BN [-d DIR ...] [-direct] [-t THREADS] [-l2 L2] [-M M] [-G G] [-M3 M3] [-np NP] [-nocheck] [-stripe BYTES]
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
static double cpus(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec * 1e-6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec * 1e-6; }
static double cpus_sys(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_stime.tv_sec + u.ru_stime.tv_usec * 1e-6; }
/* env OOCB_PERFCTL=FIFO: perf record --control=fifo:FIFO -D -1 samples only the timed product */
static void perfctl(const char *cmd) { const char *f = getenv("OOCB_PERFCTL"); if (!f) return; FILE *o = fopen(f, "w"); if (o) { fputs(cmd, o); fclose(o); } }
#include "ooc.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static const char *DIRS[64]; static int ND, DIRECT, NADDS = 1; static size_t STRIPE = 4 << 20;
static ooc_obj_t *mk(ooc_tmp_t *t, const char *name, size_t bytes) { (void)t; return ND ? ooc_obj_files(DIRS, ND, name, bytes, STRIPE, DIRECT) : ooc_obj_ram(bytes); }
int main(int argc, char **argv) {
  unsigned long an = strtoul(argv[1], 0, 10), bn = strtoul(argv[2], 0, 10); ooc_cfg_t cfg = {0}; int check = 1, bhat = 0;
  for (int i = 3; i < argc; i++) {
    if (!strcmp(argv[i], "-d")) DIRS[ND++] = argv[++i];
    else if (!strcmp(argv[i], "-direct")) DIRECT = 1;
    else if (!strcmp(argv[i], "-t")) cfg.threads = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-l2")) cfg.l2 = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-M")) cfg.M = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-G")) cfg.G = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-M3")) cfg.M3 = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-np")) cfg.np = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-bits")) cfg.bits = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-stripe")) STRIPE = strtoull(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-nocheck")) check = 0;
    else if (!strcmp(argv[i], "-prime")) cfg.prime = strtoul(argv[++i], 0, 10);
    else if (!strcmp(argv[i], "-bhat")) bhat = atoi(argv[++i]);
    else if (!strcmp(argv[i], "-mem")) cfg.mem = (size_t)(atof(argv[++i]) * 1e9);
    else if (!strcmp(argv[i], "-ram")) cfg.ram = (size_t)(atof(argv[++i]) * 1e9);     /* RAM for the transform stores (rest on disk) */
    else if (!strcmp(argv[i], "-nopack")) cfg.nopack = 1;
    else if (!strcmp(argv[i], "-adds")) NADDS = atoi(argv[++i]);   /* [DISK] sums: A plus NADDS-1 more random addends of random lengths up to an */
    else if (!strcmp(argv[i], "-plan")) { ooc_stats_t st; int ok = ooc_plan_info(an, bn, &cfg, &st);
      printf("plan %s: np=%lu bits=%lu l1=%lu l2=%lu Rout=%lu store=%.2f GB\n", ok ? "ok" : "NONE", st.np, st.bits, st.l1, st.l2, st.Rout, st.store_bytes / 1e9); return !ok; }
  }
  ooc_tmp_t tmp = {mk, 0};
  ooc_obj_t *A = mk(&tmp, "a", an * 8), *B = mk(&tmp, "b", bn * 8), *Z = mk(&tmp, "z", (an + bn) * 8);
  gmp_randstate_t rs; gmp_randinit_default(rs);
  mp_limb_t *a = 0, *b = 0, *z1 = 0;
  size_t CH = 1 << 24; mp_limb_t *buf = malloc(CH * 8);
  if (check) { a = malloc(an * 8); b = malloc(bn * 8); z1 = malloc((an + bn) * 8); mpn_random(a, an); mpn_random(b, bn);
    ooc_obj_rw(A, 0, a, an * 8, 1); ooc_obj_rw(B, 0, b, bn * 8, 1); }
  else if (getenv("OOCB_FAST")) {     /* parallel pseudo-random fill (timing runs): 64 MB blocks, one per thread at a time */
    #pragma omp parallel
    { mp_limb_t *w = malloc((size_t)8 << 23);
      #pragma omp for schedule(dynamic, 1)
      for (size_t o = 0; o < an + bn; o += (size_t)1 << 23) {
        int sa = o < an; size_t base = sa ? o : o - an, lim = sa ? an : bn, n = lim - base < ((size_t)1 << 23) ? lim - base : ((size_t)1 << 23);
        if (!sa && o < an) continue;
        unsigned long long x = 0x9e3779b97f4a7c15ull * (o + 1); for (size_t i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; w[i] = x; }
        ooc_obj_rw(sa ? A : B, base * 8, w, n * 8, 1); }
      free(w); } }
  else { for (size_t o = 0; o < an; o += CH) { size_t n = an - o < CH ? an - o : CH; mpn_random(buf, n); ooc_obj_rw(A, o * 8, buf, n * 8, 1); }
         for (size_t o = 0; o < bn; o += CH) { size_t n = bn - o < CH ? bn - o : CH; mpn_random(buf, n); ooc_obj_rw(B, o * 8, buf, n * 8, 1); } }
  ooc_obj_t *AX[16]; unsigned long AXN[16]; int nax = NADDS > 1 ? NADDS - 1 : 0;
  if (nax) {     /* the extra addends, random lengths; the reference multiplies their sum (with carries) */
    if (!check) { fprintf(stderr, "-adds needs the check\n"); return 2; }
    mp_limb_t *s = calloc(an + 2, 8);
    mpn_copyi(s, a, an);
    for (int k = 0; k < nax; k++) {
      unsigned long n = k == 0 ? an : 1 + (unsigned long)(rand() % an); if (k == 1) n = an / 3 + 1;
      mp_limb_t *x = malloc(n * 8); mpn_random(x, n); if (k == 2) for (unsigned long i = 0; i < n; i++) x[i] = ~0ul;   /* all ones: worst carries */
      AX[k] = mk(&tmp, "ax", n * 8); ooc_obj_rw(AX[k], 0, x, n * 8, 1); AXN[k] = n;
      s[an + 1] += mpn_add(s, s, an + 1, x, n); free(x);
    }
    cfg.nadd = nax; cfg.adds = AX; cfg.addn = AXN;
    an += 1; free(a); a = s;   /* the product's A is one limb longer: the sum may carry */
    ooc_obj_free(Z); Z = mk(&tmp, "z", (an + bn) * 8); free(z1); z1 = malloc((an + bn) * 8);
    ooc_obj_t *A2 = mk(&tmp, "a", an * 8); mp_limb_t *a0 = calloc(an, 8); ooc_obj_rw(A, 0, a0, (an - 1) * 8, 0); ooc_obj_rw(A2, 0, a0, an * 8, 1); free(a0); ooc_obj_free(A); A = A2;
  }
  ooc_stats_t st; double t0 = now(), c0 = cpus(), s0 = cpus_sys();
  int rv;
  if (bhat) {     /* cached-B mode: build B's transform for an_max = an, then do 'bhat' products with it (timing: the last) */
    double tb = now(); ooc_bhat_t *H = ooc_bhat_new(B, bn, an + an / 3 + 7, &tmp, &cfg);   /* an_max above an, as in the engine */ printf("bhat build %.3f s ", now() - tb);
    for (int k = 0; k < bhat; k++) { t0 = now(); c0 = cpus(); s0 = cpus_sys(); if (k == bhat - 1) perfctl("enable\n"); rv = ooc_mul_bhat(Z, A, an, H, &tmp, &cfg, &st); if (bhat > 1) printf("[product %d: %.3f s, p1 %.3f p2 %.3f p3 %.3f] ", k + 1, now() - t0, st.t_pass1, st.t_pass2, st.t_pass3); }
    perfctl("disable\n");
    ooc_bhat_free(H);
  } else rv = ooc_mul(Z, A, an, B, bn, &tmp, &cfg, &st);
  if (rv == 0) { printf("no plan\n"); return 1; }
  if (st.checked) printf("residues %s ", st.check_ok ? "ok" : "BAD");
  { unsigned long nr; double ws; ooc_io_stats(&nr, &ws); printf("stores ram %.2f disk %.2f GB, io reqs %lu wait %.1f thread-s ", st.ram_bytes / 1e9, st.disk_bytes / 1e9, nr, ws);
    unsigned long ph, pm; double phd; ooc_pool_stats(&ph, &pm, &phd); if (ph + pm) printf("pool %lu reused %lu new (%.2f GB held) ", ph, pm, phd / 1e9); }
  double t1 = now(), c1 = cpus();
  printf("product cpu %.1f core-s (sys %.1f) ", c1 - c0, cpus_sys() - s0);
  printf("an=%lu bn=%lu np=%lu bits=%lu l1=%lu l2=%lu Rout=%lu time=%.3f (p1 %.3f p2 %.3f p3 %.3f fix %.3f) store=%.2f GB io=%.2f GB (%.1fx out) %.2f GB/s",
         an, bn, st.np, st.bits, st.l1, st.l2, st.Rout, t1 - t0, st.t_pass1, st.t_pass2, st.t_pass3, st.t_fixup,
         st.store_bytes / 1e9, st.io_bytes / 1e9, st.io_bytes / (8.0 * (an + bn)), st.io_bytes / 1e9 / (t1 - t0));
  if (check) {
    double t2 = now(); if (an >= bn) flint_mpn_mul(z1, a, an, b, bn); else flint_mpn_mul(z1, b, bn, a, an); double t3 = now();
    mp_limb_t *z2 = malloc((an + bn) * 8); ooc_obj_rw(Z, 0, z2, (an + bn) * 8, 0);
    size_t bad = 0; for (size_t i = 0; i < an + bn; i++) if (z1[i] != z2[i]) { if (!bad) printf(" first diff at limb %zu", i); bad++; }
    printf(" flint=%.3f %s", t3 - t2, bad ? "MISMATCH" : "ok");
  }
  printf("\n");
  return 0;
}
