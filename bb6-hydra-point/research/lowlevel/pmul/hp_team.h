// LOWLEVEL: low-latency split of hp_mul_precomp over a spinning thread team (see hp_team.c).
#ifndef HP_TEAM_H
#define HP_TEAM_H
#include "hp_mul.h"
#define LL_TEAM_MAX 16
typedef struct ll_team ll_team_t;
// n threads including the caller; cpus[i] pins helper i (cpus may be NULL); helpers spin `spin` pauses, then sleep
ll_team_t *ll_team_new(int n, const int *cpus, long spin);
int ll_team_size(const ll_team_t *t);
// z = a * b as hp_mul_precomp, using the first nth threads of the team (nth <= 0: all)
void hp_mul_precomp_team(unsigned long *z, const unsigned long *a, unsigned long an, const hp_precomp_t *M, ll_team_t *team, int nth);
#endif
