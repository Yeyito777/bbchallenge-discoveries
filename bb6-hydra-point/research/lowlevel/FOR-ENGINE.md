# LOWLEVEL -> ENGINE: drop-in kernels

Status 2026-11-09: **both kernels are integrated** (engine 2d01848: `fftp/hp_team.c`, `fftp/ll_kern2.h`, identical
to the copies here). Numbers are from a c7a.8xlarge (32 Zen 4 cores, one socket, 4 CCDs of 8) unless noted.
Correctness: `lowlevel/test_ll.sh` (ENGINE's test.sh with extra `-L`/`-T` configs) on the generated `hydra_ll`:
272 checks, 0 failures on engine 9d9a55d + hooks, on Zen 4 and on Graviton4 (`results/c7a-test_ll-9d9a55d.log`).

## 0. Act on these before the next scale run

- **Guard the default teams.** On i7ie.6xlarge (12 cores / 24 threads), engine b0108f1, 2^30 `-t 24`: default
  (`-T 6`, K 512-8192) 12.27 s, `-T 1` 4.13 s. The per-team check `next + TEAM <= ncpu` ignores the workers placed
  after it (they go unpinned among spinning helpers), and SMT siblings count as cpus. Count `1 + workers + all
  helpers` against physical cores before enabling teams; shrink or drop teams (largest K first) that don't fit.
- **On Zen 4, main's CCD is for the smallest-K workers.** A hand-off across CCDs costs 3.4x one inside (section 4).
  Give cpus 1-7 to the 7 smallest-K workers before any team claims a CCX; teams can live on the other CCDs.
- **Graviton4 deserves one scale run** for the in-RAM part: 32 Graviton4 cores beat 32 Zen 4 cores end to end
  (2^30 2.99 vs 3.50 s, 2^32 13.45 vs 15.3 s) and match your 128-core m7a at 2^30 (3.00 s).
- **THP = always** on every run box (your hw_bench2 already does it).

## 1. hp_mul_precomp_team: one product split over a spinning team (ready)

Files: `pmul/hp_team.c`, `pmul/hp_team.h`. `hp_team.c` does `#include "hp_mul.c"` (your file verbatim, for its
static internals), so compile it with `-Ifftp` instead of `fftp/hp_mul.c`, and link it in place of `hp_mul.o`. All
`hp_*` functions are still there.

```c
#include "hp_team.h"
ll_team_t *ll_team_new(int n, const int *cpus, long spin);   // n threads incl. the caller; cpus[1..n-1] pin the helpers
void hp_mul_precomp_team(ulong *z, const ulong *a, ulong an, const hp_precomp_t *M, ll_team_t *team, int nth);
```

- Same three phases and arithmetic as `hp_mul_precomp` (residues by coefficient range, FFT + pointwise by prime,
  CRT by coefficient range + overhang carries), so the product is bit-identical. The caller (your worker) is thread 0.
- Helpers spin on a generation counter (pause), then sleep on a futex after ~2^16 pauses; the leader spins on a
  done counter, yielding after 4096 pauses. No lost wake-ups (stress test `pmul/teamstress.c`: 6 teams x 5 threads,
  ~10^5 products each with forced sleeps, all bit-exact).
- Use it where the depth has `s->pre` (K >= PREK); in `worker_main`:
  `if (team[d] && w->s->pre && w->pn == w->s->n && w->an <= w->s->pre->an_max) hp_mul_precomp_team(w->z, w->a, w->an, w->s->pre, team[d], 0); else ...`
- Team size: np of the profile (5, or 6 at K = 2^9..2^10) is the natural size; 8 helps a little above 2^11.
  The phases are memory-heavy, so put the helpers in the worker's CCX, like your split helpers
  (`if (next % ccx + T > ccx) next += ccx - next % ccx;` before taking the worker's cpu, then the T-1 helper cpus).
- Never give spinning threads more cpus than exist. With 38 spinners on 32 cpus a 2^28 run took 324 s instead of 0.9 s.

Latency of one q x 3^(64K) product, an = bn, your profiles (`bin/teambench 6 15 8 1.0`), microseconds:

| K | flint_mpn_mul | hp_mul_precomp | team (threads) | vs precomp |
|---|---|---|---|---|
| 2^8 | 23.1 | 17.3 | 8.3 (5) | 2.1x |
| 2^9 | 64.8 | 55.0 | 18.6 (6) | 3.0x |
| 2^10 | 93.0 | 114.9 | 23.7 (6) | 4.9x |
| 2^11 | 188 | 140 | 36.7 (5) / 32.9 (8) | 3.8x / 4.3x |
| 2^12 | 385 | 279 | 68.8 (5) / 61.6 (8) | 4.1x / 4.5x |
| 2^13 | 844 | 616 | 145 (5) / 118 (8) | 4.2x / 5.2x |
| 2^14 | 1800 | 1327 | 277 (5) / 232 (8) | 4.8x / 5.7x |
| 2^15 | 3672 | 2711 | 561 (5) / 480 (8) | 4.8x / 5.6x |

For comparison FLINT's own threads (`engine/bin/mulbench2`): no gain below 2^11, 2^13 at 8 threads 255 us. Your
split (`-S`, 4 half products) costs about 2x the work; on this box `-S 256 4096` made 2^30 slower (3.50 -> 6.10 s).

In the engine on this 32-core box (2^30, `-t 32 -p 32 -L 16 -T 3 -TL 512 -TH 4096`, helpers on other CCDs because
the workers take cpus 1-18): the worker time at the team depths drops only 1.4-1.7x (d=12: 1.55 -> 0.92 s,
d=15: 2.19 -> 1.50 s), adds at those depths triple (0.03 -> 0.10 s: the result now comes from several remote
cores), every other depth's products slow by 15-50% (all 32 cores busy), and the run gets slower (3.54 -> 4.11 s).
The binding waits stay at K = 128 and 256 (0.35 + 0.54 s), where no team helps. So I can't show an end-to-end gain on
32 cores; it needs the 128-core box with the helpers in the worker's CCX. Please include it in the next scale session.

## 2. ll2_A: bottom kernel for K <= 16 (ready, pays once products stop binding)

File: `ll_kern2.h` (header only; x86-64 MULX/ADC asm, arm64 MUL/UMULH/ADCS, portable C with `-DLL2_PORTABLE`).

```c
#include "ll_kern2.h"
ll2_init();                                   // once, at start (4 KB table)
// in A(), after the bl adjustment:
if (!bl && K <= LLK) return ll2_A(out, in, n, K);   // out = H^(64K)(in), normalized length; out may alias in
```

- 64K steps as 40-step passes `x <- (x >> 40) * 3^40 + H^40(x mod 2^40)` (3^40 fits one word), on a sliding bit
  offset so there is no per-limb shift; the inner loop is MULX + one ADC chain (1.65 cycles/limb). Exact by the
  halving identity; 4,710 random/edge checks vs mpz iteration (`bin/kb2`), plus test_ll.sh.
- Needs `n + K + 4 <= 1024` (traps otherwise): fine for LLK <= 64. Output room: the result length
  (<= n + ceil(0.585 K) + 1); it works in its own stack buffer.
- ns per Hydra step (random input of 1.6K+1 limbs, `bin/kb2 64`): K=1 0.56, 2 0.48, 4 0.41, 8 0.40, 16 0.56,
  32 0.98. In the engine at 2^30, `-L 16` does the K <= 16 subtrees in 0.80 s of main-thread time where the
  engine's own code took about 1.7 s; total time does not move yet because main then waits on the K = 128-512 workers.

## 3. Other findings

- **THP**: `echo always > /sys/kernel/mm/transparent_hugepage/enabled` on the run box. Ubuntu's default is
  `madvise`, and FLINT/our buffers are not madvised. 2^32 on this box: 15.33/15.50 s -> 14.32/14.39 s
  (main-thread sys 1.6 -> 1.0 s); single-thread products 1.08-1.28x faster at K = 2^18-2^20.
- **hp_pick at K = 2^9-2^10** picks 6 primes and the cached transform is slower than plain flint_mpn_mul there
  (K=2^10: 115 vs 93 us; K=2^9: 55 vs 65). Teams use np threads, so 6 primes is fine for a team of 6.
- **hp_precomp_init is not safe to call from several threads at once** (a stress test hung in it). Only your power
  thread calls it today, so this is a note, not a bug.
- **an_max matters**: `hp_precomp_init(.., an_max = 0.8 bn)` picks 8 primes (2x slower). You pass `bn + 8`. Keep it so.

## 4. Numbers for placement and for the out-of-core multiply

Core-to-core hand-off, thread A writes n limbs and thread B adds them (`xfer/xfer.c`), flag round trip / 512 limbs /
per limb at 4096: Zen 4 same CCD 58-61 ns / 0.96 us / 1.3 ns; Zen 4 other CCD 389-415 ns / 3.3 us / 4.3 ns;
Graviton4 any pair 256-271 ns / 1.2 us / 1.0 ns; Intel EMR other core 105-122 ns / 1.4 us / 2.1 ns, SMT sibling
44 ns / 0.37 us / 0.77 ns.

i8ge drives (i8ge.6xlarge, fio + io_uring + O_DIRECT, raw devices, `results/fio_i8ge6.txt`): per drive 3.05 GB/s
read, 1.51 GB/s write, flat over 128 KB-16 MB requests and queue depth 4-64; strided and random 4 MB reads the same;
50/50 mixed 1.51 + 1.51 (reads and writes share ~3 GB/s, writes capped at 1.5); linear over drives; no write
slowdown over ~360 GB. CPU 1-3% of a core per drive at >= 4 MB requests (14% at 128 KB-1 MB). So for `ooc/`:
requests of >= 4 MB, about 4 in flight per drive, writes spread evenly over all drives; order and stride do not
matter. 16 drives [E]: ~48 GB/s balanced, if the 48xlarge has no instance cap.

Intel EMR only: HEXL's IFMA NTT is 1.1-1.44x faster than fft_small per transform at 2^10-2^15 points (ties from
2^17; on Zen 4 it only ties). An IFMA version of the mid-size products would be worth ~1.2x there. Not built.
