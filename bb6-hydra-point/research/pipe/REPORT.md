# PIPE report: the pipeline bottom (final account)

2026-11-12. Labels: [M] measured (machine, size), [E] estimated (model stated), [P] proved. Dated history: `LOG.md`.
Spec: `../speed/DESIGN.md`. Engine branch: `pipe` (worktree `../engine-pipe`), rebased onto engine main f746ff6
(certificate): cdaa1c1 (pipeline), 22de0da (timers, -A 2^17, leafc), e47509d (certificate hook), e4b95ce, 4b6a290,
1bdb157 (M3), 1edeeb6 (thread layout from the affinity mask), 025c35f (-B, -PF), c3971f1 and 547e7de (-PH, -PH2, -PX). Machines: i8ge.48xlarge (192 Graviton4 cores,
2 sockets), the half box i8ge.24xlarge (96, one socket), dev box c8g.12xlarge (48).

## Bottom line

- **Delivered**: a bit-exact pipeline bottom for the engine (kernel, integration, certificate hook). THP = always is
  required. ~8 s per run is a fixed cost (the long-run rate is the 2^34 -> 2^36 difference).
  - **Half box (96 cores, the target)**: `-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -T 4 -w 4 -PI 1000` gives
    **2^36 in 120.27 s = 1.75 ns/step, long-run 1.75**, against the baseline's 145.15 s (2.11; long-run 2.16):
    1.23x [M].
  - **Full box (192)**: `-PK 512 -PC 16 -TF 1 8 -PI 1000` gives **2^36 in 84.97 s = 1.24 ns/step, long-run 1.13**,
    against 141.1 s (2.05; long-run 2.06): 1.82x long-run [M].
  - Box core-ns per step (cores x long-run rate): half box 168, full box 217, baselines 207 and 396.
- **M3** (main's adds moved to the workers) is built and bit-exact but **buys nothing as measured**. On 48 cores the
  only variant that can take the adds off the chain (step 4) loses 11-14%; the variant within 3% (step 5) by
  construction keeps most adds on the chain (~break-even on the run box [E]). The ~0.15 ns/step long-run that M3
  could buy on the run box [E] is reachable only if step 4's slowdown of the team products (~20% on 48 cores, cause
  open) does not appear there. Production stays M3 off.
- **What is left is small**. At the pipeline's 0.73 ns/step the K = 512 product takes 24.5 us of a 24.05 us window
  (1.02x) and the K = 1,024 one 39.7 of 47.8 us (0.83x) [M, run box 2^36]. A faster leaf shrinks the windows below the
  products (at a 0.5 ns/step pipeline: 1.5x and 1.2x), so it pays only together with the linearity split, ~0.1 ns/step
  more [E]. I expect the chain work to stop here.
- **Cores**: on the 192-core box the chain pins 100 threads and keeps 108 cores busy on average; it needs ~130-140
  cores to hold its rate [E]. On 96 cores B(r,512) loses to the baseline and B(r,256) wins, at 1.75 rather than my
  predicted 1.3-1.55: the products at K 512-32,768 are late there (0.47 ns/step of waits) [M].
  - With 32 of the 96 cores taken away (what the disk products will need), B(r,256) falls to 2.94 long-run and the
    baseline to 4.06 [M]. The pipeline still wins, but the chain is 1.68x slower than with all 96.
- **Intel (i7ie.48xlarge, Xeon 8559C, 96 cores / 192 threads)** [M, session 14]: slower than Graviton4 at every point.
  Best: B(r,512) with stages on SMT sibling pairs, whole cores for pinned threads, 4 FLINT threads per big product
  and `-M3 4`: 2^36 in 126.25 s = 1.84 ns/step, 1.49x Graviton4's 84.97 s. Main's leaf is faster on Intel (0.463 vs
  0.557 us per block), but main waits 0.343 us per block for stage 1 (Graviton4 0.064), its adds cost 0.66 ns/step
  (0.28), and its waits for products 0.27 (0.10). Section "Intel" below.

- **Cores, not chain rate, bind the full run** (DISK's model, lead 10:10Z). Session 21 measured the trade on the run box
  at 2^36 [M]:
  - The best configuration is B(r,512) `-PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4`: long-run 1.075 ns/step on
    81 pinned threads, against 1.082 on 100. Unpinned workers and teams of 4 above K = 4096 cost nothing.
  - Folding the top stages (`-PG 41 2 47 4`) costs 4% for 6 threads.
  - `-w 4` costs 35% for ~290 core-s: drop it.
  - The baseline with `-w 4` reaches 1.917 on 52 pinned threads.
  - Table and split in `LOG.md`, session 21.

## Configurations: rate, threads, processor time

| configuration | box | 2^34 | 2^36 | ns/step (2^36 run / long-run) | pinned threads | busy cores (avg) | peak RSS 2^34 / 2^36 |
|---|---|---|---|---|---|---|---|
| baseline (1c03431) | 192 [M] | 34.94 s | 141.1 s (hw3) | 2.05 / 2.06 | 50 | not printed by that build | 28.2 / 107 GB |
| **B(r,512), c 16, 50 stages, team of 8 at K = 512** | 192 [M] | 26.61 s | 84.97 s | **1.24 / 1.13** | 98-100 | 78.8 / 107.8 | 27.9 / 117.8 GB |
| B(r,256), c 16, 26 stages, teams of 6 at 256, 512 | 192, THP madvise only [M] | 35.07 s (B(r,512) madvise: 35.55) | | | 77 | 52.7 (madvise) | 28.2 GB |
| baseline | 48 [M] | 55.30-55.84 s | | 3.23 (2^34) | 38 | 22.7-23.0 | 27.5-28.2 GB |
| B(r,256) | 48 [M] | 64.18 s | | 3.74 (2^34) | 47 (no team fits) | 33.2 | 28.2 GB |
| B(r,512) | 48 | does not fit (51 stage threads) | | | | | |

- Stage threads (B(r,512), 2^36, run box): working 30% of their time, spinning 58% (in nodes 1,000 s, between nodes
  1,446 s), napping 12%. Processor: 9,159 core-s = stages 3,722 + main 85 + everything else 5,352. Between nodes
  stages spin at most 200 us (`-PI` sets it), then nap; teams of the first depth (`-TF`) never nap.
- B(r,256) was never timed with THP = always on the run box; my estimate there is 1.25-1.35 ns/step (2^36 run) [E].
- THP = always is required: with `madvise` the big FLINT products run 2.6x slower and B(r,512) is no faster than
  the baseline (139.2 s at 2^36) [M].

## How many cores the chain needs; the 96-core box measured

Model (from the run box's 2^36 profile and the 48-core runs) [E]:
- Per 2^36 steps the products above the pipeline cost ~5,350 core-s, counting worker, team and FLINT threads with
  their spinning. Of this, the 15 depths with K >= 16,384 take ~2,800-3,450 core-s and the teams at K 512-8,192
  ~1,900.
- The pipeline needs its S threads pinned: 51 for B(r,512), 26 for B(r,256). The teams need cores for latency, and
  the big products need throughput.
- B(r,512) at its measured rate needs ~130-140 cores: 100 pinned plus ~40 of big-product throughput. It should hold
  that rate to ~130 cores, and below ~110 it should be worse than the baseline.

The half box (i8ge.24xlarge, 96 cores, one socket, THP always, checkers off; session 12) [M]. All B(r,256) runs use
`-PK 256 -PC 16 -k 256 -TL 256 -PI 1000` plus the budget shown:

| 96 cores | pinned | 2^34 | 2^36 | ns/step 2^36 run / long-run | busy cores 2^34 / 2^36 | stage spin (cores) | peak RSS 2^36 | box core-ns per step |
|---|---|---|---|---|---|---|---|---|
| baseline (pipeline off) | 50 / 52 | 34.05 s | 145.15 s | 2.11 / 2.16 | 38.1 / 41.1 | - | 104.2 GB | 207 |
| B(r,256) `-TF 2 6` (teams of 6 at 256-8,192) | 77 | 33.85 s | | | 60.2 | | | |
| B(r,256) `-TF 2 6 -T 4` (6 at 256/512, 4 above) | 69 / 71 | 31.33 s | 130.00 s | 1.89 / 1.91 | 58.8 / 65.2 | 15.2 | 104.2 GB | 184 |
| B(r,256) `-TF 2 8 -T 4` | 73 | 32.74 s | | | 61.5 | | | |
| **B(r,256) `-TF 2 6 -T 4 -w 4`** (big products on 4 FLINT threads) | 69 / 71 | **29.85 s** | **120.27 s** | **1.75 / 1.75** | 58.6 / 67.3 | 15.0 | 109.5 GB | **168** |
| B(r,256) `-TF 2 6 -w 4` | 77 | 31.79 s | | | 60.7 | | | |
| B(r,256) `-TF 2 6 -T 4 -w 2` | 69 | 34.76 s | | | 53.7 | | | |
| B(r,512) `-TF 1 8 -T 4` (teams shrink to 3) | 86 | 38.86 s | | | 68.6 | | | |
| **B(r,256) best, on 64 cores** (taskset 0-63) | 56 | 48.18 s | 199.85 s | 2.91 / 2.94 | 49.6 / 50.0 | 18.5 | 99.5 GB | |
| baseline on 64 cores | 50 / 52 | 48.66 s | 257.99 s | 3.75 / 4.06 | 27.3 / 23.4 | - | 109.4 GB | |

- **Where the best configuration's 120.27 s goes** (main thread, 2^36):

  | item | seconds | ns/step |
  |---|---|---|
  | pipeline nodes (4,194,304 x 13.0 us) | 54.5 | 0.79 |
  | waits for the K = 256 product | 12.8 | 0.19 |
  | waits above | 32.2 (26.7 of it at K 512-32,768) | 0.47 |
  | main's adds | 15.4 | 0.22 |
  | fixed | ~5 | |

  The stage threads work 5.0 cores' worth and spin 15.0.
- On 96 cores the chain is bound by the team and worker products just above the pipeline:
  - Teams of 4 at K 1,024-8,192 are too small.
  - Teams of 6 there leave only 19 free cpus for the big products, and those runs lose.
  - Giving each big product 4 FLINT threads instead of 8 gains 7.5%; with 2 threads they are too slow.
- On 64 cores the engine's layout keeps teams only at K 256 and 512, because main, 25 stages and 22 workers take 48
  of its 56 spinning slots. The waits reach 125 s. The baseline on 64 cores keeps only 23 cores busy, and its
  K = 2^27 product waits 48 s.
- Against the predictions:

  | 96 cores | predicted | measured |
  |---|---|---|
  | baseline | 2.05-2.3 | 2.11 |
  | B(r,512) | loses (1.9-2.4) | loses: 38.9 vs 34.0 s at 2^34 |
  | B(r,256) | 1.3-1.55 | 1.75 |

  The B(r,256) miss came from assuming the 192-core box's team latencies. The model counted only the big products'
  throughput.
- Levers left on the half box [E, unmeasured]:
  - A budget tuned for ~56-64 cores, for the disk phases: smaller first teams, `-R` below 8, `-w 3-4`. The 64-core
    layout above is just the engine's automatic shrink.
  - Teams of 5 at K 1,024-8,192 with `-w 3`.
  - Either might give 5-15%. The 2^36 profile's waits at K 512-32,768 show the effect directly.
- Not included: the disk depths (DISK lane). There the chain pool and the disk products share the free cores.

## Intel (session 14) [M]

i7ie.48xlarge, Xeon Platinum 8559C, 96 cores / 192 threads, 2 sockets (node 0 = cpus 0-47 + 96-143), THP always.
All runs use `-t 192`. B5 = `-PK 512 -PC 16 -PI 1000`, B2 = `-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000`.
The layout switches:
- `-PH`: stages on SMT sibling pairs.
- `-PH2`: stage 1 on main's sibling, then pairs.
- `-PX`: pinned threads get whole cores, with FLINT's and OpenMP's pools kept to the free set.

| Intel | 2^34 | 2^36 | ns/step 2^36 / long-run | busy cores 2^36 | peak RSS 2^36 |
|---|---|---|---|---|---|
| baseline | 41.05 s | 167.73 s | 2.44 / 2.46 | 50.1 | 104.0 GB |
| B5 -TF 1 8, one stage per core | 35.41 s | 139.71 s | 2.03 / 2.02 | 91.5 | 103.8 GB |
| B5 -TF 1 8 -PH -PX -w 4 | 32.34 s | 130.65 s | 1.90 / 1.91 | 98.1 | 123.2 GB |
| B5 -TF 1 8 -w 4 -PH2 -PX | 32.69 s | 128.73 s | 1.87 / 1.86 | 99.1 | 122.4 GB |
| B2, one stage per core | 34.60 s | 136.58 s | 1.99 / 1.98 | 81.7 | 103.8 GB |
| **B5 -TF 1 8 -PH -PX -w 4 -M3 4 -M3K 4096** | | **126.25 s** | **1.84** | 91.9 | 124.5 GB |
| Graviton4 B(r,512), for comparison | 26.61 s | 84.97 s | 1.24 / 1.13 | 107.8 | 117.8 GB |

More 2^34 layouts are in `LOG.md`: pairs alone 32.73 s, team of 6 / 4 at K = 512 34.68 / 34.04 s, B2 with pairs
35.70 s. On Intel, -M3 5 lost 4.4% and -M3 4 with -M3S gained 2.5%.

Where 2^36 goes (ns/step):

| | Intel, B5 -PH -PX -w 4 | Graviton4 |
|---|---|---|
| pipeline | 0.92 (30.2 us node) | 0.73 (24.05 us) |
| per block: main's leaf / other / waiting for stage 1 (us) | 0.463 / 0.136 / **0.343** | 0.557 / 0.130 / 0.064 |
| main's adds | 0.66 | 0.28 |
| main's waits for products | 0.27 | 0.10 |
| processor | 12,814 core-s | 9,159 core-s |

**The pipeline cycle** (standalone, B(r,256), 26 stages, mode 0, GMP):
- Graviton4: 0.741 us per block (leaf 0.532, other 0.13, waiting 0.077).
- Intel: 0.830 (leaf 0.398, other 0.147, waiting 0.283), while stage 1 is busy only 48% of the time.
- So on Intel the stage 0 -> 1 -> 0 loop is bound by latency. ~0.43 us of it is the two message transfers (3 cache
  lines each, read one after another) [E from M]. The 17x26 product takes 0.215 us (Graviton4 0.296).
- A full cycle of slack for stage 1 would save at most the wait: <= 0.07 ns/step on Graviton4, ~0.28-0.34 on Intel
  [E]. No retiming creates that slack. leaf(b+1) needs (P X_1(b)) mod B, and X_1(b) needs leaf(b-1)'s overflow;
  moving stage 1's product onto main is modes 1/2 (measured slower).
- Only a shorter loop helps. Stage 1 on main's sibling (-PH2) halves the wait but slows main's leaf by as much
  (0.617 us): measured, no gain. The kernel's prefetch modes (fetch a message's lines together) are untested on Intel.
  Even with the wait gone Intel would be ~105-110 s at 2^36 [E].

**One thread, 2^32**: Intel 114.52 s = 26.7 ns/step; Graviton4 172.2 s = 40.1. Per-depth tables are in `LOG.md`
(sessions 13-14).

## Threads against processor time, nobody spinning (session 13, stopped by the change of direction) [M]

Graviton4, 2^32, baseline path:
- Options: `-B` (no spinning), `-P` (no pinning), `-T 1 -w 1`, workers at K >= 1024, taskset to C cores.

| threads | 1 | 2 | 4 | 8 |
|---|---|---|---|---|
| ns/step, wall | 40.1 | 21.6 | 12.4 | 8.4 |
| core-ns/step, processor | 40.1 | 41.7 | 41.7 | 41.5 |
| busy cores | 1.0 | 1.9 | 3.4 | 5.0 |

Processor time per step stays flat while the wall time stops halving by 8 threads.

## What binds now (B(r,512), run box, 2^36 [M])

1. The pipeline: 2,097,152 nodes x 24.05 us = 0.73 ns/step, the standalone rate; its leaf is 0.52 of it.
2. Main's adds above the pipeline: 19.2 s = 0.28 ns/step (M3's target; -A 2^17 takes ~0.025 off).
3. The K = 512 product: 5.65 s of waits = 0.08 (24.5 us in situ against a 24.05 us node). Sessions 23-24 found the
   cause (the CRT on three threads, and the worker napping between products); with -TC 1 -TQ 1 -WS 1 it is 13-14 us
   in situ and stops binding (see "The team products above the pipeline").
4. Waits above: 0.02. Fixed per run: ~8 s.

## Cores for the big RAM products (session 26, r8g.16xlarge) [M], and what they predict [E]

- Every big product from K = 4,096 to 2^22 uses np 5. **Five threads per product** (one prime each in the transforms)
  run at 0.95-1.00 time efficiency, against 0.70 on today's 8 (3 idle through the transforms) and 0.70-0.74 on 4
  (two rounds). Pool 5 and team 5 are equal in isolation.
- Product / window at 1.05 ns/step: pool 8 0.45-0.59, pool / team 5 0.50-0.68, team 4 0.82-1.17. K = 8,192 on
  today's teams of 4 is 0.82: rehearsal 4's 124 s there. Teams of 5 (-TK 4096 5) give 0.50.
- Free cpus the 14 big depths need at ~1.05 ns/step [E]: ~72-121 with 8 threads everywhere (today), ~57-84 with
  per-depth counts (-WA: 5 threads to 2^24, 6 at 2^25-2^26, 8 at 2^27; uncached products keep 8). That is about
  30% fewer at the peak; busy cpus are unchanged (~45).
- Branch `cores` (off next2, 14d7652):
  - -WD K:t,... / -WA ns table [frac]: per-depth counts for cached-transform products;
  - -TB K1 K2: napping teams floating on the free set.
  Defaults unchanged; bit-exact on whale.
- Plan for rehearsal 5: arm c + -WA 1.05 box/cores_table.txt (the pool) + -TK 4096 5; napping teams (-TB, flat or
  hub via -TBQ) only if s27 shows them winning. SUMS reviewed the branch (fixes in 29e37cf).
- Predicted [E]:
  - rehearsal 5: main's waits ~595 -> ~120-170 s, ~38-39 min against 45.6;
  - s27 (staged): c + -WA on 140 cpus ~79-80 s against 80.8.

## The chain configuration for the next rehearsal (session 25, run box, next2 e0ed91d, 2^36) [M]

All arms: -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -PI 1000, and -TK 4096 4 -WS 1 unless noted.

| arm | 2^36 s | long-run ns/step | pinned (stage threads) | cpus free | main's waits s: K 512 / 1024 / 2048-8192 / 16K-2^20 / above |
|---|---|---|---|---|---|
| a: B(r,512), team 8 at K = 512 | 76.3 / 76.8 | 1.008 / 1.016 | 81 (51) | 111 | 0 / 0.1 / 6.3 / 1.4 / 4.9 |
| **b: a with team 6** | 76.1 / 76.9 | **1.006 / 1.018** | **79** (51) | 113 | 0 / 0 / 6.6 / 1.3 / 4.9 |
| c: B(r,256), 26 stages, teams of 6 | 79.5 | 1.066 | 60 (26) | 132 | 0 / 0.2 / 5.4 / 6.3 / 1.6 |
| e: a without -WS 1 | 77.4 | 1.025 | 81 (51) | 111 | 0 / 0.2 / 6.8 / 2.5 / 5.1 |
| f: a, teams of 6 at K = 4,096-8,192 | 76.3 | 1.008 | 85 (51) | 107 | 0 / 0 / 0.4 / 2.0 / 9.2 |
| d: b with -w 6 | 93.6 | 1.261 | 79 (51) | 113 | 0 / 0.1 / 6.5 / 1.3 / 15.9 |
| g: b on 140 cpus (beside a 52-cpu disk set) | 91.4 | 1.229 | 79 (51) | 61 | 0 / 3.3 / 16.5 / 10.2 / 0 |

- To rehearse: **b**, `-PK 512 -PC 16 -TF 1 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1`. Long-run
  1.006-1.018 ns/step against s21's 1.075; K = 512 no longer waits.
- -WS 1 is worth ~1.3%. Teams of 6 at 4,096-8,192 only move the waits to the top depths. -w 6 costs 23%.
- Confined like the disk split (g), the chain loses 20%, waiting for mid-size FLINT-pool products (K = 16,384) on too
  few free cpus. c's 21 fewer pinned threads might win there [E]: worth one confined b-vs-c run.
- Gate on the box: crttest 118,800 products, fusetest 8 x 500, test.sh 2 x 272 with real teams: all clean.

## The team products above the pipeline (sessions 23-24, Graviton4) [M]

With the phase timers (`-TP 1`), the K = 512 product (19.5 us isolated, 25 in situ against the 22.7 us node) split
as: residues 1.7 us, transforms 7.3 (one prime per thread at np 6), CRT 10.3.
- The CRT ran on three threads at every team size. FLINT splits it only at 256-coefficient blocks; a K = 512 product
  has ~760 coefficients and the easy part ends at 512, so two threads get a block each and the last takes the ~250-
  coefficient tail on the scalar path.
- In situ that slowest share grew to 14.2 us (9.9 isolated), which was most of the gap.
- The input/output cache state with main costs 0.1-0.4 us. Busy neighbours and memory traffic cost nothing. Only
  threads landing on the team's own cpus hurt: FLINT's pools wandering there, or more floaters than free cpus.
- Fixes, all bit-exact and off by default:
  - **`-TC 1`, range CRT**: the same additions and overhang carries, split at any 16-coefficient boundary.
  - **`-TQ 1`, flat teams**: one post per product, flag barriers between the phases.
  - **`-WS 1`**: spin-only waits between main and its spinning workers. The worker had napped between products, and
    the hand-over took 8-37 us per post.

Per product, us:

| K | team | before (in situ) | -TC 1 -TQ 1 isolated | -TC 1 -TQ 1 in situ |
|---|---|---|---|---|
| 256 | 6 / 8 | 14.0 / 14.2 | 7.3 / 7.1 | 7.9 / 7.6 |
| 512 | 6 / 8 | 23.5 / 23.6 | 13.7 / 12.8 | 14.3 / 13.1 |
| 512 | 12 | | 11.7 | |
| 1024 | 4 / 6 / 8 | 84 (team 4) | 42.8 / 26.0 / 23.9 | 66 (team 4, helpers napping) |

- With -TC 1 the CRT's in-situ inflation is gone: 3.97 us in situ against 3.95 isolated.
- -WS 1 cut main's K = 512 wait 3.02 -> 0.30 s on the 64-core B(r,512) cut and 0.73 -> 0.04 s on B(r,256).
- So K = 512 stops binding, and a team of 6 is enough.
- Correctness: crttest 138,600 products on arm64 and 54,000 on x86 equal to flint_mpn_mul; test.sh 3 x 42 with -TC 1
  and 4 x 42 with -TQ 1.

## M3: what was built and what it measured

Built (selectable, all bit-exact): workers add their own products into the node's output, low limbs first, with
progress records; trailing adds stay a cache line behind; main waits only where it reads.
- `-M3 1`: main waits for each add.
- `-M3 2`: main waits for the limbs it reads and for each q.
- `-M3 3`: workers wait for their own inputs.
- `-M3 4`: as 3, and main adds each product's first 512 limbs itself.
- `-M3 5`: as 4, with main waiting for q.
- `-M3K K`: worker adds only at depths with K >= K.
- `-M3S 1`: workers spin until the hand-over.
- Truncated nodes and the disk depths keep the old path, and dlevel's interface is unchanged.
- Since 1bdb157 there are no sched_yield loops: main spins; workers spin, then sleep on the record's bell.

| 2^34, 48 cores [M] | time vs M3 off | note |
|---|---|---|
| -M3 1 / 2 / 3 (2^32) | +9% / +3% / +17% | hand-overs; step 3's leaves wait for the low limbs through a worker |
| -M3 3 | +14% | team products ~20% slower |
| -M3 2 -M3K 4096 | +5.5% | ~50 us per hand-over (wake-ups) |
| -M3 5 -M3K 4096 | **+2.9%, +3.6%** | team products normal; ~14 us of extra waiting per hand-over |
| -M3 4 -M3K 4096 (no yield loops) | +13.8% | team products ~20% slower again |
| -M3 4 -M3K 16384 | +10.8% | the same, even though those depths keep the old path |
| any -M3S 1 (yield loops, then pure spin) | +20-30% | 30 busy cores; team products 22-35% slower |

- On 48 cores the chain is bound by the products (main waits 25 s at 2^34) and main's adds are 3.2 s of 55.5, so
  M3 can at best break even there.
- Step 5 keeps most adds on the chain: q is the top of the sum, so waiting for q means waiting for the whole add.
- Step 4 is the variant that could free the ~14 s of 2^36's ~19 s of adds at K >= 4,096 (~0.15-0.18 ns/step), for
  ~10 more busy cores [E].
- Open: why the team products slow down when main runs ahead of the adds (steps 3 and 4; not the yield loops, not
  the depths' own M3 use).
- Not chased (lead's call).

## Dead ends, with their numbers

- Moving the late part's product between stage 0 and stage 1 (pipeline modes 1/2): slower than the plain map
  (mode 0) [M].
- Block size: c = 8 is hand-off bound, 0.97 ns/step; c = 32 is 1.24 (its leaf alone 0.80); c = 16 is best at 0.72 [M].
- Whole A-nodes in the pipeline (`-PA`, q inside): 0.84 ns/step standalone at K = 128; slower in the engine [M].
- B(r,1024): rejected (lead). The K = 1,024 product took 37.1 us in situ on 48 cores against a ~48 us window, and
  the stage count doubles.
- More primes or bigger teams for the K = 512 product: no gain. Every CRT profile ends at the same 768-point
  truncated transform, and the team product has a ~16-18 us latency floor [M].
- Split first-child product (q halves on two teams, then one add): 19.5-22.7 us against 18.6 for one team of 6 [M].
- A faster leaf multiply loop (GMP mpn_mul_1, an 8-limb arm64 loop): no gain [M]. The leaf is latency-bound,
  ~57 cycles per 40-step pass on the carry chain.
- Pre-faulting the big buffers: the unaccounted ~8 s is fixed per run, not per step (0.12 ns/step at 2^36 only).
- `-A 131072` (adds serial up to 2^17 limbs): -1.7 s at 2^36 (0.025 ns/step) [E from M]; kept as the default.
- Column-slice kernel (the stages computing the K = 512 product in their idle time): **1.62 cycles per MAC** [M],
  above the agreed 1.5. It would fit today's idle time (saving the team's 8 cores for ~0.03 ns/step) but not with a
  faster leaf. In the tree, unwired.
- M3: the table above.

## Correctness

- Kernel: tested against hk() and literal iteration. Thousands of cases per configuration (random, all-ones,
  zero/ones chunks, sparse, short, at capacity, nodes back to back), plus a stress build (random delays, forced
  carry path, 2x oversubscribed) and ThreadSanitizer: 0 failures. Mutants are caught.
- Engine: test.sh 272/272 in every configuration run (pipeline on/off, -Z 2, all M3 steps). test_disk 40/40 with
  the pipeline and M3.
- Certificate: one cert_leaf per pipeline block on stage 0 (X_0, c limbs, in step order). The lane's test_engine.sh
  passes with and without the pipeline and M3. HYDRA_FAULT and the pipeline's PIPE_FAULT with -Q 1 fail the
  certificate (every fired fault caught).
- **The leaf sequence changed**: split() above the pipeline sends K mod 16 to the first child instead of a separate
  "remainder first" node, which the certificate's leaves would not have covered.
- m3addtest: up to 12 chained adders, readers following the progress, long carry runs across blocks, split adds,
  aligned and unaligned buffers: 0 bad; four mutants caught.

## The leaf (sessions 16-17) [M on Graviton4 unless marked]

Main's leaf (c = 16, 1,024 steps per block) was the largest single item: 0.53-0.56 us of a 0.75 us block.

**The lead's suspects** (`leafbench.c`: c = 16 variants checked against ll2_A, timed as a dependent chain):
- (a) store-to-load forwarding: not it. Scalar or aligned loads and stores are slower.
- (b) branches: not it. 0.01 misses per block.
- (c) constant shifts: 2-10%.

**The chain alone** is 38 cycles per 40-step pass with the 10-bit table and 26-29 with 12-13-bit tables. The 552
limb MACs per block add ~0.15 us on top of it.

**Multiply facts** (`mulbench.c`): MUL and UMULH each issue 2 per cycle (latency 2 and 3), and MADD forwards its
accumulate input in 1 cycle. The multiply-throughput floor for the leaf is ~0.25-0.27 us [E].

**The lead's index recurrence** (`chainbench.c`) puts one load and one add on the chain per 13-step round:
s' = u' + Tlo[s] with a 2^14-entry uint16 table, and everything else off the chain. Exact against the classic rounds.
Chain alone: 0.178 us per block, against 0.227 classic.

**In the per-pass leaf**:
- With a 13-bit table, 39-step passes, constant shifts, worst-case lengths and the recurrence: **0.382 us per block**
  standalone (`v_rec2`), against 0.484 for today's leaf (-21%).
- In pipe.c behind `-DPIPE_LEAFREC=1 -DLL2_TB=13`: pipetest 3,000 cases, 0 failures.
- In the pipeline the leaf takes 0.387 us per block (0.542 before). The block goes from 0.742 to 0.689 us
  (0.724 -> 0.673 ns/step), because main now waits 0.200 us for stage 1: the stage 0 -> 1 -> 0 loop binds.

**Round-structured generated leaves** (`gen_leaf16.py`, `gen_leaf16r.py`, bulk product once per round) are bit-exact
but slower (0.49-0.71 us): GCC spills the huge straight-line functions (1,000-1,750 stack accesses). They need
generated assembly with explicit registers and scheduling. Expected gain from there: 0.38 -> ~0.30-0.33 [E].

**Next, the stage-1 loop** (counted in `LOG.md`; lead's variant):
- Main adds (Z1 P) mod B itself.
- Stage 1 sends (R_1 P) mod B a block early and corrects piece [1] by the carry.
- Lower stages send their low piece first.
- Count: ~0.57 us per block with the current leaf (~0.56 ns/step), ~0.52-0.55 with a 0.33 us leaf [E].

## Files

- Kernel and tests: `pipe.c`, `pipe.h`, `pipetest.c`, `pipebench.c` (per-stage accounting).
- Team products: `teambench.c` (the engine's team product with main's hand-over, phase timers, interference loads),
  `crttest.c` (every team product path against flint_mpn_mul), `box/s23.sh`, `box/s24.sh`, `box/tab23.py`.
- Measurement and checks: `prodbench.c` (product latency vs team and CRT profile), `m3addtest.c`, `engquick.sh`
  (quick engine check), `leafbench.c`, `chainbench.c`, `mulbench.c`, `gen_leaf16.py`, `gen_leaf16r.py` (the leaf).
- Notes: `M3.md` (design notes), `box/` (session scripts `push.sh`, `s1.sh`-`s12.sh`, `s12c.sh`, `thp.sh` in `results/s3/`),
  `results/s1/`-`results/s12/` (raw logs; s6's are in `results/s7/`; s9's were lost with the box).
- Engine branch `pipe`: `hydra.c` (Bp, split rounding, remainder to the first child, stage cores, `-PK -PC -PM -PS
  -PU -PA -PW -PT -PI -TF -PN`, certificate hook, `-M3 -M3K -M3S`, fixed-cost timers, the thread layout from the affinity mask), `dlevel.c` (M3 drains in the
  RAM subtree), `fftp/pipe.c/h`, `fftp/m3add.h`, `fftp/hp_mul.c` (`hp_precomp_init_np`). `test.sh` and `test_disk.sh`
  take `PIPE="..."`.
- Build: `make` here (needs `../engine/fftp/ll_kern2.h` and GMP); `make tsan`; on arm64 run TSan under
  `setarch $(uname -m) -R`.

## Spend

- Sessions 1-2 (c8g.12xlarge): ~$0.11.
- Session 3 (i8ge.48xlarge, the confirmation): ~$0.54.
- Sessions 4-5: ~$0.055.
- Sessions 6-9 (one c8g.12xlarge, ~58 min): ~$0.24. Session 9 was lost to a probable spot reclaim at 02:20Z.
- Session 10: ~$0.045. Session 11: ~$0.04.
- Session 12 (i8ge.24xlarge, the half box, ~25 min at $1.19/h): ~$0.49.
- Session 13 (c8g.12xlarge, stopped): ~$0.06. Session 14 (i7ie.48xlarge): ~$1.96.
- Sessions 16-17 (c8g.8xlarge, the leaf): ~$0.11.
- Sessions 18-22 (dev boxes: modes, messages, the assembly leaf): ~$0.16; session 21 (run box, the cores table): ~$0.86.
- Sessions 23-24 (c8g.16xlarge, the team products): ~$0.09.
- Session 25 (run box, the chain configuration, ~23 min incl. ~5 idle after a start-up slip): ~$0.95.
- Session 26 (r8g.16xlarge, the big products, ~27 min): ~$0.20.
- **Lane total ~$5.95** (this round's $8: ~$4.45 spent).
