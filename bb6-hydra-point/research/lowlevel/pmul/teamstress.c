// Stress the team protocol: many small rounds with a tiny spin limit so helpers sleep and wake constantly,
// several teams driven by several leader threads at once (as in the engine). Exits nonzero on a stuck round.
#define _GNU_SOURCE
#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "hp_team.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
typedef struct { int lg, th, id; long spin; long done; int bad; } job_t;
static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
static void *leader(void *v) {
  job_t *j = v; long K = 1L << j->lg;
  mpz_t p; mpz_init(p); mpz_ui_pow_ui(p, 3, 64 * K);
  long bn = mpz_size(p), an = bn; const mp_limb_t *b = mpz_limbs_read(p);
  mp_limb_t *a = malloc(8 * an), *z0 = malloc(8 * (an + bn)), *z1 = malloc(8 * (an + bn));
  mpn_random(a, an); a[an - 1] |= 1;
  hp_precomp_t M; pthread_mutex_lock(&init_lock); hp_precomp_init(&M, b, bn, bn + 8); pthread_mutex_unlock(&init_lock);
  flint_mpn_mul(z0, a, an, b, bn);
  ll_team_t *T = ll_team_new(j->th, NULL, j->spin);
  double t0 = now();
  while (now() - t0 < 3.0) {
    hp_mul_precomp_team(z1, a, an, &M, T, 0);
    if (mpn_cmp(z0, z1, an + bn)) j->bad++;
    j->done++;
    if (j->done % 7 == 0) { struct timespec s = {0, 200000}; nanosleep(&s, 0); }   // let helpers fall asleep
  }
  return 0;
}
int main(int argc, char **argv) {
  int nteams = atoi(argv[1]), th = atoi(argv[2]); long spin = atol(argv[3]);
  pthread_t L[16]; job_t J[16];
  for (int i = 0; i < nteams; i++) { J[i] = (job_t){8 + i % 5, th, i, spin, 0, 0}; pthread_create(&L[i], 0, leader, &J[i]); }
  // watchdog
  long last[16] = {0}; double t0 = now();
  while (now() - t0 < 4.5) {
    struct timespec s = {1, 0}; nanosleep(&s, 0);
    for (int i = 0; i < nteams; i++) { if (J[i].done == last[i] && now() - t0 < 3.0) { printf("team %d stuck at round %ld\n", i, J[i].done); fflush(stdout); _exit(3); } last[i] = J[i].done; }
  }
  for (int i = 0; i < nteams; i++) { pthread_join(L[i], 0); printf("team %d K=2^%d rounds %ld bad %d\n", i, J[i].lg, J[i].done, J[i].bad); }
  return 0;
}
