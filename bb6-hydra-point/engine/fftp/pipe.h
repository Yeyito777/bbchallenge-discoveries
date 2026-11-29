// pipe.h: the pipeline bottom of speed/DESIGN.md. H^(64K)(x) on S pinned stage threads (the caller is stage 0),
// x held as redundant chunks of c limbs that never carry into each other.
//
//   pipe_t *p = pipe_new(S, c, mode, cpus);      cpus[0..S-2] = cpus for stages 1..S-1 (NULL: unpinned)
//   size_t on = pipe_A(p, out, in, n, K);         out = H^(64K)(in), normalized length; K a multiple of c
//
// out must not alias in and needs pipe_outcap(p, n, K) limbs. pipe_A returns PIPE_NOFIT (and does nothing) when
// the node needs more than S chunks. One caller thread at a time; the caller should be pinned to its own core.
// mode 0: plain block map (stage 1 multiplies its whole chunk). mode 1: stage 0 multiplies the late part of
// chunk 1 (the overflow Z div B of its own leaf) by the low limbs of P itself, so the stage 0 <-> stage 1 loop
// has three blocks of slack instead of two (DESIGN, linearity). mode 2: stage 1 multiplies the early part R_1 of
// its chunk before stage 0's overflow Z1 arrives and adds Z1 P (a shorter product) after; stage 0 does no extra work.
#ifndef PIPE_H
#define PIPE_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <gmp.h>

#define PIPE_NOFIT ((size_t)-1)
#define PIPE_MAXC 32

typedef struct pipe_s pipe_t;
// leaf hook: stage 0 calls fn(ctx, x, n, c) before each block's leaf, in step order, with x = the low c limbs of the
// number (n of them nonzero): the block is a leaf of 64c steps on that input (the engine's certificate, cert_leaf)
typedef void (*pipe_leafhook_t)(void *ctx, const mp_limb_t *x, size_t n, unsigned c);
pipe_t *pipe_new(int S, int c, int mode, const int *cpus);
// the same with the top stages folded: chunks from F in groups of G per thread (from F2 > F in groups of G2); the
// cpus of chunks that are not the first of their group are unused. pipe_fold: threads (stage 0 included); lead[j]
// (if given) = the end of chunk j's group if it leads one, 1 if it is alone, 0 if another thread owns it.
pipe_t *pipe_new_fold(int S, int c, int mode, const int *cpus, int F, int G, int F2, int G2);
int pipe_fold(int S, int F, int G, int F2, int G2, int *lead);
void pipe_free(pipe_t *p);
size_t pipe_A(pipe_t *p, mp_limb_t *out, const mp_limb_t *in, size_t n, uint64_t K);
size_t pipe_outcap(const pipe_t *p, size_t n, uint64_t K);   // 0 if the node does not fit
int pipe_stages_needed(int c, size_t n, uint64_t K);         // S needed for a node (any pipe with this c)
void pipe_set_idle(pipe_t *p, double spin_us);               // stages nap after spinning this long between nodes (default 200)
void pipe_set_local0(pipe_t *p, int on);                     // stage 0 computes block 0's piece of chunk 1 itself (default 1)
void pipe_set_leafhook(pipe_t *p, pipe_leafhook_t fn, void *ctx);
void pipe_set_prefetch(pipe_t *p, int pf);                   // 1: stage 0 prefetches stage 1's message before its leaf; 2: every stage (default 0)
void pipe_set_kernel(pipe_t *p, int k);                      // small products: 0 GMP (default), 1 unrolled product scanning
void pipe_set_early(pipe_t *p, int on);
void pipe_set_msg(pipe_t *p, int m);                         // messages: bit 0 one flag line per message, bit 1 time-triggered first poll (process-wide)                      // stages send piece [0] before the rest of their product (c = 16)

int pipe_kernel_bench(int c, int kern, double *tfull, double *tz1, double *tlo);   // mismatches vs GMP; times per call
int pipe_leaf_bench(int c, double *t);
int pipe_slice_bench(size_t an, size_t bn, size_t w, double *ns_mac);   // column slices vs GMP: mismatches; ns per MAC   // the pipeline's leaf vs ll2_A: mismatches; seconds per call

// accounting, per stage, seconds: busy and waiting (spinning) inside nodes, stage 0's leaf, spinning between nodes
// (idle), napping between nodes (nap; no processor time)
typedef struct { double busy, wait, leaf, nodes, blocks, idle, nap; } pipe_stage_stat_t;
void pipe_stats(pipe_t *p, pipe_stage_stat_t *st, int S);   // st[0..S-1]
void pipe_stats_reset(pipe_t *p);
#endif
