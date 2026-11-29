// libcert: the run certificate of ../REPORT.md section 1, as a small library the engine can hook into.
//
// A run of S steps from the integer `in` to the integer `out` is certified by
//
//     in  =  A + (2/3)^S * out      (mod p, for each of CERT_NP random 61-bit primes p),
//
// where A = sum over the leaves j of  R_j * (2/3)^(t_j)  -  H^(k_j)(R_j) * (2/3)^(t_j + k_j),
// R_j = the leaf's input (its low k_j bits), t_j = steps before the leaf.  Multiplying through by 3^S
// gives identity (*) of the report: 2^S out + sum e_i 2^i 3^(S-1-i) = 3^S in.  rocq/Certificate.v proves
// that integers satisfying it are the true result (theorems certificate, log_certificate).
//
// The library recomputes every H^k(R_j) itself, from the logged input alone, with its own code
// (32-step passes and an 8-step table, checked against bit-by-bit iteration in cert_test.c).  It never
// looks at what the engine computed for a leaf.  The engine's final number enters only through its residue.
#ifndef HYDRA_CERT_H
#define HYDRA_CERT_H
#include <stddef.h>
#include <stdint.h>

#define CERT_NP 4       // primes
#define CERT_MAXK 64    // largest leaf, in limbs (one limb = 64 steps)

typedef struct cert cert_t;
typedef struct { uint64_t a[CERT_NP]; uint64_t steps; } cert_sum_t;   // A mod each prime, and S

// primes: CERT_NP distinct primes in [2^60, 2^61); cert_random_primes draws them from /dev/urandom.
// nthreads checker threads (>= 1); cpus[i] pins thread i when cpus != NULL.
void    cert_random_primes(uint64_t primes[CERT_NP]);
int     cert_is_prime(uint64_t n);
cert_t *cert_new(const uint64_t primes[CERT_NP], int nthreads, const int *cpus);
void    cert_free(cert_t *c);

// Chain side.  cert_leaf: a leaf of 64*K steps whose input is in[0..n), n <= K limbs (higher limbs zero).
// Call it in step order from one thread.  It copies the input and returns; it blocks only when the
// checkers are more than CERT_QUEUE chunks behind.
void cert_leaf(cert_t *c, const uint64_t *in, size_t n, uint32_t K);
// Everything logged since the previous cert_take (or cert_new): waits for the checkers, returns the sum.
void cert_take(cert_t *c, cert_sum_t *out);

// Sums compose: l covers the first l->steps steps, r the following r->steps.
void cert_zero(cert_sum_t *s);
void cert_join(const cert_t *c, const cert_sum_t *l, const cert_sum_t *r, cert_sum_t *out);

// Residues of numbers stored as little-endian limbs.
void cert_resid(const cert_t *c, const uint64_t *x, size_t n, uint64_t r[CERT_NP]);
// value = lo + 2^(64*lo_limbs) * hi   (to stream a big number in pieces, or to split one)
void cert_resid_join(const cert_t *c, const uint64_t lo[CERT_NP], uint64_t lo_limbs, const uint64_t hi[CERT_NP],
                     uint64_t out[CERT_NP]);

// The first rem (< 64) steps of a run, done by the checker itself with plain iteration: value = H^rem(x),
// returned as two limbs with its residues.  The engine works in limbs (64 steps each), so a run of N steps is
// these N mod 64 steps followed by the certified part.  Returns 0 if rem >= 64.
int cert_start(const cert_t *c, uint64_t x, unsigned rem, uint64_t value[2], uint64_t r[CERT_NP]);

// 1 if  in = A + (2/3)^S out  modulo every prime, else 0.
int cert_check(const cert_t *c, const uint64_t in[CERT_NP], const uint64_t out[CERT_NP], const cert_sum_t *s);

// statistics: leaves seen, times the chain had to wait for the checkers
void cert_stats(const cert_t *c, uint64_t *leaves, uint64_t *stalls);
const uint64_t *cert_primes(const cert_t *c);

// exposed for tests: out = H^(64K)(in[0..n)), returns its length in limbs (out needs 2*K + 4 limbs)
size_t cert_leaf_eval(const uint64_t *in, size_t n, uint32_t K, uint64_t *out);
#endif
