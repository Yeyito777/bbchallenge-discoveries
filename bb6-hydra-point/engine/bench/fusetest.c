// SUMS lane: hp_mul_precomp_team_sum (range sum fused into the team's residue pass) against GMP.
//   bin/fusetest [trials] [team]        every K in {256, 512, 1024, 4096, 8192}, 2-8 addends, some all-ones
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hp_mul.h"
#include "hp_team.h"
static unsigned long long X = 88172645463325252ull;
static unsigned long rnd(void) { X ^= X << 13; X ^= X >> 7; X ^= X << 17; return X; }
int main(int argc, char **argv) {
  int trials = argc > 1 ? atoi(argv[1]) : 50, tsz = argc > 2 ? atoi(argv[2]) : 4;
  if (getenv("FUSE_TQ")) ll_team_flat = atoi(getenv("FUSE_TQ"));     // PIPE's flat team (-TQ)
  if (getenv("FUSE_TC")) ll_team_crt = atoi(getenv("FUSE_TC"));      // PIPE's range CRT (-TC)
  long pbad = 0;
  ll_team_t *team = ll_team_new(tsz, NULL, 0);
  unsigned long Ks[] = {256, 512, 1024, 4096, 8192}; long bad = 0, ran = 0, skipped = 0, carries = 0;
  for (int ki = 0; ki < 5; ki++) {
    unsigned long K = Ks[ki];
    mpz_t P, S, A, Z; mpz_inits(P, S, A, Z, NULL); mpz_ui_pow_ui(P, 3, 64 * K);
    size_t pn = mpz_size(P), amax = (size_t)(K * 1.5849625007211562) + 8;
    hp_precomp_t M; if (!hp_precomp_init(&M, mpz_limbs_read(P), pn, amax)) { printf("K %lu: no precomp\n", K); continue; }
    for (int t = 0; t < trials; t++) {
      int ns = 2 + (int)(rnd() % 7); size_t L = 1 + rnd() % (amax - 2);
      if (t % 5 == 0) L = amax - 1;
      unsigned long *sp[16]; size_t sl[16]; mpz_set_ui(S, 0);
      for (int k = 0; k < ns; k++) {
        sl[k] = (k == 0) ? L : rnd() % (L + 1); sp[k] = malloc((sl[k] + 1) * 8);
        int mode = (int)(rnd() % 3);
        for (size_t i = 0; i < sl[k]; i++) sp[k][i] = mode == 0 ? ~0ul : mode == 1 ? rnd() : (rnd() & 1 ? ~0ul : rnd());
        mpz_import(A, sl[k], -1, 8, 0, 0, sp[k]); mpz_add(S, S, A);
      }
      unsigned long *Q = malloc((L + 2) * 8), *z = calloc(L + 1 + pn + 2, 8), co[16]; size_t lc[17]; int nco;
      int ok = hp_mul_precomp_team_sum(z, (const unsigned long *const *)sp, sl, ns, L, Q, &M, team, co, lc, &nco);
      if (!ok) { skipped++; } else {
        ran++; for (int i = 0; i < nco; i++) carries += co[i] != 0;
        mpz_mul(Z, S, P); mpz_import(A, L + 1 + pn, -1, 8, 0, 0, z);
        if (mpz_cmp(A, Z)) { bad++; if (bad < 5) printf("BAD K %lu L %zu ns %d\n", K, L, ns); }
        // the redundant q: Q + sum co[i] 2^(64 lc[i+1]) == S
        mpz_import(A, L + 1, -1, 8, 0, 0, Q);
        for (int i = 0; i < nco; i++) { mpz_t c; mpz_init_set_ui(c, co[i]); mpz_mul_2exp(c, c, 64 * lc[i + 1]); mpz_add(A, A, c); mpz_clear(c); }
        if (mpz_cmp(A, S)) { bad++; if (bad < 5) printf("BAD q form K %lu L %zu ns %d\n", K, L, ns); }
        // the plain team product of the same q (normalized) against GMP
        size_t qn = mpz_size(S); if (qn && qn <= M.an_max) {
          unsigned long *qq = calloc(qn + 1, 8), *z2 = calloc(qn + pn + 2, 8); mpz_export(qq, NULL, -1, 8, 0, 0, S);
          hp_mul_precomp_team(z2, qq, qn, &M, team, 0); mpz_import(A, qn + pn, -1, 8, 0, 0, z2);
          if (mpz_cmp(A, Z)) { pbad++; if (pbad < 5) printf("BAD plain team product K %lu qn %zu\n", K, qn); }
          free(qq); free(z2); }
      }
      for (int k = 0; k < ns; k++) free(sp[k]); free(Q); free(z);
    }
    mpz_clears(P, S, A, Z, NULL);
  }
  printf("fusetest: %ld products, %ld bad, %ld not applicable, %ld chunk carries; plain team products %ld bad (flat %d, range CRT %d)\n", ran, bad, skipped, carries, pbad, ll_team_flat, ll_team_crt);
  return bad != 0 || pbad != 0;
}
