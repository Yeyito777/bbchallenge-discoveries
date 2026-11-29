// crttest: every team product path against flint_mpn_mul, product by product: q of random lengths 1 .. an_max limbs
// (and both ends) times 3^(64K), K = 256, 512, 1024 (and any given), hub and flat teams, FLINT's block CRT and the
// range CRT (ll_team_crt), the whole team and fewer threads (hub only). Exit status 1 on any mismatch.
//   crttest [maxteam] [products per case] [K ...]       (defaults 4, 300, 256 512 1024)
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hp_team.h"

int main(int argc, char **argv) {
  int maxt = argc > 1 ? atoi(argv[1]) : 4; long per = argc > 2 ? atol(argv[2]) : 300;
  long Ks[16]; int nK = 0; for (int i = 3; i < argc && nK < 16; i++) Ks[nK++] = atol(argv[i]);
  if (!nK) { Ks[0] = 256; Ks[1] = 512; Ks[2] = 1024; nK = 3; }
  if (maxt > LL_TEAM_MAX) maxt = LL_TEAM_MAX;
  ll_team_t *T[LL_TEAM_MAX + 1] = {0};
  for (int t = 2; t <= maxt; t++) T[t] = ll_team_new(t, NULL, 1L << 12);
  gmp_randstate_t rs; gmp_randinit_default(rs); gmp_randseed_ui(rs, 12345);
  long bad = 0, n = 0;
  for (int ki = 0; ki < nK; ki++) {
    long K = Ks[ki];
    mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
    long bn = mpz_size(p); const mp_limb_t *b = mpz_limbs_read(p);
    long amax = (long)(K * 1.5849625007211562) + 8;
    for (int np = 0; np <= 8; np += (np ? 1 : 5)) {           // size-optimal, then at least 5..8 primes
      hp_precomp_t M;
      if (!(np ? hp_precomp_init_np(&M, b, bn, amax, np) : hp_precomp_init(&M, b, bn, amax))) continue;
      mp_limb_t *a = malloc(8 * M.an_max), *z0 = malloc(8 * (M.an_max + bn)), *z1 = malloc(8 * (M.an_max + bn));
      long cases = 0, cbad = 0;
      for (int t = 2; t <= maxt; t++)
        for (int flat = 0; flat < 2; flat++)
          for (int crt = 0; crt < 2; crt++)
            for (int nth = flat ? t : 2; nth <= t; nth++) {      // hub: also fewer threads than the team
              ll_team_flat = flat; ll_team_crt = crt;
              for (long r = 0; r < per; r++) {
                long an = r == 0 ? 1 : r == 1 ? (long)M.an_max : r == 2 ? (long)M.an_max - 1 : 1 + (long)(gmp_urandomm_ui(rs, M.an_max));
                mpn_random2(a, an);                               // long runs of 0s and 1s: carries
                if (!a[an - 1]) a[an - 1] = 1;
                if (an >= bn) flint_mpn_mul(z0, a, an, b, bn); else flint_mpn_mul(z0, b, bn, a, an);
                memset(z1, 0x5a, 8 * (an + bn));
                hp_mul_precomp_team(z1, a, an, &M, T[t], nth);
                n++; cases++;
                if (mpn_cmp(z0, z1, an + bn)) { bad++; cbad++; if (cbad <= 3) printf("MISMATCH K=%ld np %lu an %ld team %d nth %d flat %d crt %d\n", K, M.np, an, t, nth, flat, crt); }
              }
            }
#ifdef HAVE_TEAM_SUM
      /* SUMS's fused product: z = (sum of 1-4 slices) * b through hp_mul_precomp_team_sum, every team size, hub and
         flat, both CRTs; checks z and q = Q + sum co[i] 2^(64 lc[i+1]) against the slices' sum */
      {
        long L = (long)M.an_max - 1;
        mp_limb_t *sv[4], *S = malloc(8 * (L + 2)), *Q = malloc(8 * (L + 2)), *zz = malloc(8 * (L + 1 + bn)), *qq = malloc(8 * (L + 2));
        for (int k = 0; k < 4; k++) sv[k] = malloc(8 * (L + 1));
        long fcases = 0, fbad = 0, fna = 0;
        for (int t = 2; t <= maxt; t++)
          for (int flat = 0; flat < 2; flat++)
            for (int crt = 0; crt < 2; crt++) {
              ll_team_flat = flat; ll_team_crt = crt;
              for (long r = 0; r < per; r++) {
                long Lr = r == 0 ? L : 1 + (long)gmp_urandomm_ui(rs, L);
                int ns = 1 + (int)gmp_urandomm_ui(rs, 4); size_t sl[4]; const mp_limb_t *sp[4];
                memset(S, 0, 8 * (Lr + 1));
                for (int k = 0; k < ns; k++) {
                  sl[k] = k == 0 ? (size_t)Lr : 1 + gmp_urandomm_ui(rs, Lr);
                  if (r % 3 == 1) for (size_t x = 0; x < sl[k]; x++) sv[k][x] = ~(mp_limb_t)0; else mpn_random2(sv[k], sl[k]);   /* all-ones: carries in every chunk */
                  sp[k] = sv[k];
                  S[Lr] += mpn_add(S, S, Lr, sv[k], sl[k]);
                }
                long sn = Lr + 1; while (sn && !S[sn - 1]) sn--;
                mp_limb_t co[LL_TEAM_MAX]; size_t lc[LL_TEAM_MAX + 1]; int nco = 0;
                memset(zz, 0x5a, 8 * (Lr + 1 + bn));
                if (!hp_mul_precomp_team_sum(zz, sp, sl, ns, Lr, Q, &M, T[t], co, lc, &nco)) { fna++; continue; }
                fcases++; n++;
                /* q = Q + sum co[i] 2^(64 lc[i+1]) must be the slices' sum */
                memcpy(qq, Q, 8 * (Lr + 1)); qq[Lr + 1] = 0;
                for (int i = 0; i < nco; i++) if (co[i]) mpn_add_1(qq + lc[i + 1], qq + lc[i + 1], Lr + 2 - lc[i + 1], co[i]);
                int qbad = mpn_cmp(qq, S, Lr + 1) != 0 || qq[Lr + 1];
                if (sn) { if (sn >= bn) flint_mpn_mul(z0, S, sn, b, bn); else flint_mpn_mul(z0, b, bn, S, sn); }
                memset(z0 + sn + bn, 0, 8 * (Lr + 1 - sn));
                if (!sn) memset(z0, 0, 8 * (Lr + 1 + bn));
                if (qbad || mpn_cmp(z0, zz, Lr + 1 + bn)) { bad++; fbad++; if (fbad <= 3) printf("MISMATCH fused K=%ld np %lu L %ld ns %d team %d flat %d crt %d%s\n", K, M.np, Lr, ns, t, flat, crt, qbad ? " (q)" : ""); }
              }
            }
        printf("K=%ld np %lu: fused %ld products, %ld mismatches (%ld not applicable)\n", K, M.np, fcases, fbad, fna);
        for (int k = 0; k < 4; k++) free(sv[k]);
        free(S); free(Q); free(zz); free(qq);
      }
#endif
      printf("K=%ld np %lu bits %lu: %ld products, %ld mismatches\n", K, M.np, M.bits, cases, cbad);
      free(a); free(z0); free(z1); hp_precomp_clear(&M);
    }
    mpz_clear(p);
  }
  ll_team_flat = ll_team_crt = 0;
  printf("%ld products, %ld mismatches\n", n, bad);
  return bad != 0;
}
