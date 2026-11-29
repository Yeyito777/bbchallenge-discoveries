// LOWLEVEL: low-latency split of hp_mul_precomp over a spinning thread team (see hp_team.c).
#ifndef HP_TEAM_H
#define HP_TEAM_H
#include "hp_mul.h"
#define LL_TEAM_MAX 16
typedef struct ll_team ll_team_t;
// n threads including the caller; cpus[i] pins helper i (cpus may be NULL); helpers spin `spin` pauses, then sleep
ll_team_t *ll_team_new(int n, const int *cpus, long spin);
int ll_team_size(const ll_team_t *t);
// lane PIPE (cores): set the cpu set of every helper thread (napping teams that float on the chain side's free cpus)
#include <sched.h>
void ll_team_set_affinity(ll_team_t *t, const cpu_set_t *cs);
// this team's phases: 0 hub, 1 flat, -1 (default) as ll_team_flat
void ll_team_set_flat(ll_team_t *t, int flat);
// z = a * b as hp_mul_precomp, using the first nth threads of the team (nth <= 0: all)
void hp_mul_precomp_team(unsigned long *z, const unsigned long *a, unsigned long an, const hp_precomp_t *M, ll_team_t *team, int nth);
// SUMS lane: Q[0..L] = sum of the slices sp[k][0..sl[k]) (sl[k] <= L), limb chunks summed by the team's threads
size_t hp_team_sum(ll_team_t *team, unsigned long *Q, const unsigned long *const *sp, const size_t *sl, int ns, size_t L);
// SUMS lane: z = (sum of the slices sp[k][0..sl[k]), sl[k] <= L) * b with the range sum fused into the team's residue
// pass; Q (L + 1 limbs) gets q in a redundant form, q = Q + sum co[i] 2^(64 lc[i+1]) (i < *nco). 0: not applicable.
int hp_mul_precomp_team_sum(unsigned long *z, const unsigned long *const *sp, const size_t *sl, int ns, size_t L, unsigned long *Q,
                            const hp_precomp_t *M, ll_team_t *team, unsigned long *co, size_t *lc, int *nco);
// Phase timers (lane PIPE): with ll_team_prof set, every team product records, in clock ticks (rdtsc / cntvct_el0)
// summed over products, the leader's serial set-up before each of the three phases (residues, transforms, CRT), its own
// share, its wait for the helpers, the helpers' start latency after the post (latest and mean), their longest share and
// latest finish, the overhang carries, the posts that found a helper asleep and the leader's sched_yield calls.
extern int ll_team_prof;
// ll_team_flat (lane PIPE): one post per product; every thread builds its own share of each phase and the phases are
// separated by flag barriers among the team (each thread's arrival on its own line), not by the leader posting and
// collecting each phase. Same partition and arithmetic, so the product is bit-identical. Used when the product takes
// the whole team.
extern int ll_team_flat;
// ll_team_crt (lane PIPE): the CRT phase split at any 16-coefficient boundary (each thread converts only the part of
// each 256-coefficient block it needs), not at FLINT's 256-coefficient blocks. At K = 512 a product has ~760
// coefficients and the easy part ends at a block boundary, so FLINT's split gives CRT work to three threads whatever
// the team size, and the last one takes the whole tail on the scalar path. Same exact additions, same overhang carries,
// so the product is bit-identical.
extern int ll_team_crt;
typedef struct {
  unsigned long n, tot, set[3], lead[3], wait[3], hlat[3], hlat_avg[3], hwork[3], hend[3], ovh, sleepers[3], yields;
  unsigned long max, hist[64];      // longest product; products by length, half-octave buckets of ticks (ll_team_bucket_lo)
  unsigned long last[LL_TEAM_MAX];  // phases in which helper i finished last (i = 0: the leader)
  unsigned long nrange, nflat;      // products done with the range CRT (ll_team_crt), on the flat path (ll_team_flat)
} ll_team_stats_t;
static inline unsigned long ll_team_bucket_lo(int b) { return b < 2 ? (unsigned long)b : ((2UL | (b & 1)) << (b / 2 - 1)); }   // lowest tick count in bucket b
void ll_team_stats(const ll_team_t *t, ll_team_stats_t *s);
void ll_team_stats_reset(ll_team_t *t);
unsigned long ll_team_ticks(void);
#endif
