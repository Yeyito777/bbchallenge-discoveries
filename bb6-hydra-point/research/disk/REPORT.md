# DISK lane: report

2026-11-12. The disk part of the run: the out-of-core products of depths 2–9, ~258 TB of product output [C], on one
i8ge.48xlarge (192 Graviton4 cores, 1.5 TB RAM, 16 NVMe).
- Code: branch `disk` (`../engine-disk`, almost all in `ooc/`), merged into `integration` (`../engine-int`).
- The lane's later work: on `integration` (sums at the disk depths, the store-file pool, per-drive queues, `-XT`) and
  on `next` / `next2` (the `-DC` cpu split).
- History, commands and dead ends: `LOG.md`. Labels: [M] measured, [E] estimated (model stated), [C] counted.

## The full run: current estimate

**About 1.64 days [E] with the candidate engine**: `next2` e0ed91d, arm c of PIPE's session 25, the disk products on a
52-cpu set of their own (`-DC 52`), per-drive I/O queues. **About 2.15 days [E] for the same engine without the cpu
split.** Built from these measurements:
- **Four 2^41 rehearsals from disk** (below):
  - 60.8 -> 54.2 -> 50.6 -> 45.6 min, all certified with one output hash [M];
  - the model's prediction was written before each run (LOG).
- **The chain:** rehearsal 4 runs 1.13 ns/step with no disk product in flight, + 0.015 ns/step per disk product in
  flight [M, fit over 128 RAM subtrees].
  - Without the split that term was +0.25-0.29 per product [M, rehearsals 1-2]: the disk products slowed the RAM
    products' helper threads on the cpus they shared.
- **The disk products:** one product of full-size shape (depth 6, 0.58 TB out, cached transform, 24 threads on 52
  cpus): **20.6 core-s per GB of output at 1.11 GB/s** [M session 12].
- **The model** (`model/runpick.py slow=0.015 disk=r4:20.6:1.11:0.03:1.035:0.56 chain=dc52:1.13:52:0`) [E]:
  - the drive writes limit the products ~70% of the time they run;
  - ~3 products in flight on average;
  - -DC 60 gives 1.68 days.
- **Largest uncertainty:** the chain's base rate under the split for the full run's RAM subtrees, 2^37.7 steps
  against the rehearsals' 2^34 (see "What is open").

Peak RAM ~1,100 GB [E] (in-RAM levels ~820 + products ~277; -SM adds ~40-60 GB [E, SUMS]); peak disk ~91-95 TB [E]
(model/disk.py), which leaves no room for the store-file pool's default cap at full size (see the RUNBOOK draft).

### Superseded estimates, and why
- **1.74 days, then 1.82** (earlier REPORT table). The products came from the drive model at 25 core-s/GB with 90
  free cores. Two things were missing:
  - the disk depths' adds on the main thread (~0.20 days at full size, `model/adds.py`);
  - any effect of the disk products on the chain.
- **1.94 days** (the same plus the adds): still without the chain slow-down, which rehearsals 1-2 then measured at
  +0.25-0.29 ns/step per disk product.
- **2.3-2.5 days** (session 9 model). Its per-product inputs (36-42 core-s/GB, 0.30-0.37 GB/s) came from oocbench's
  default small-tile shape (12 KB tiles), not the engine's (200 KB, `-mem 4`). The engine's shape measured ~21
  core-s/GB and 0.8-1.1 GB/s (sessions 10, 12). Its structure (cores and the chain binding) was right; its inputs were
  not.

## The 2^41 rehearsals (sessions 10-12, run box) [M]

`hydra 41 -t 192 -b 1 -Z 3 -PK 512 -PC 16 -TF 1 8 -PI 1000 -M 2^27 -C`, sums and the store-file pool on, `OOC_IOQ=16
OOC_IOTH=128` (8 disk depths, 128 RAM subtrees of 2^34 steps, 240 disk products, 3.37 TB of product output, 49.4 TB
moved).

| | 1: integration cb8f860 | 2: next 9e17360 (-UW 1 -TK 4096 4 -SM 1 -SMF 1) | 3: next e9b5486 + -DC 44 (session 11) | 4: next2 e0ed91d, arm c + -DC 52 (session 12) |
|---|---|---|---|---|
| wall | **60.8 min, 1.659 ns/step** | **54.2 min, 1.479 ns/step** | **50.6 min, 1.381 ns/step** (the first attempt was lost to the box's safety timer; rerun alone) | **45.6 min, 1.244 ns/step** |
| inside the RAM subtrees | 27.8 s each, 1.62 ns/step | 24.8 s, 1.44 | 22.1 s, 1.29 | 20.5 s, 1.19 |
| chain slow-down per disk product in flight [fit] | +0.248 ns/step | +0.293 | **+0.016** | +0.015 |
| processor | 121.4 cores on average | 137.0 cores on average | 137.7 (disk side 37.8 of its 44 cpus, chain side 42.5 of 64) | 133.7 (disk side 39.6 of 52, chain side 48.2 of 77) |
| main's waits for RAM products | 1,174 s (K 512-65,536) | 1,189 s | 968 s | 595 s (16,384: 257, 8,192: 124, 32,768: 70) |
| main's waits for disk products | 0.01 s | 0.02 s | 117 s | 25 s |
| disk products in flight 3+ | 19% of the run | 31% | 68% | ~54% |
| per product (depths 4-7) | 0.71-0.75 GB/s | 0.58-0.63 GB/s | 0.32-0.36 GB/s | 0.45-0.48 GB/s |
| peak RSS | 128.5 GB | 134.9 GB | 188.1 GB | 183.8 GB |
| peak disk | ~1.65 TB | ~2.39 TB | ~2.89 TB | ~2.87 TB |
| certificate, output | OK, sha 0b0f8fcfa1d13bd7 | OK, same sha | OK, same sha | OK, same sha |

- One full-size-shape product (depth 6, 0.58 TB, cached transform, 24 threads on 52 cpus) [M]: **20.6 core-s/GB at
  1.11 GB/s**. Full run with rehearsal 4's chain and `-DC 52` [E]: **1.64 days** (2.15 without the split); the chain
  base for the full run's larger RAM subtrees is not measured.
- The split (`-DC n`, next) removes the disk products' slow-down of the chain. With 44 cpus the disk side was the
  fuller one (main waited 117 s for its products); full-run estimates with the fitted term [E]:
  - 1.77-1.83 days with the split against 2.18 without, if full-size products cost ~21 core-s/GB as in the
    engine-shape test;
  - 1.95 (`-DC 60`) against 2.33-2.47, if they cost the rehearsals' ~35.
- Prediction for rehearsal 1, written before the run: 48-49 min. The miss is the RAM part's rate: the RAM products
  slowed while disk products shared their cpus. The model takes the chain rate as an input and has no term for that
  interaction.
- Predicted correctly: disk products' core-h (20 vs 19.5), main's waits for disk products (~0), peak disk.
  Over-estimated: peak RSS (175-225 predicted vs 128.5).

## Memory (2026-11-12, model) [E calibrated on M]

The run's RAM subtree is B(K) on a full K-limb input, which is heavier per K than a `hydra E` run from 10. The old
335 GB for the in-RAM levels scaled the latter and is wrong.

The model:
- **Walk.** The recursion is walked with one node in flight per depth. RSS = held first-child outputs + RAM powers +
  s x products in flight + the RAM-subtree input/output buffers (2.6 x K bytes) + precomp.
- **s ~ 7**, the FLINT scratch of the products in flight plus their outputs. It is fitted on seven measured runs: RAM
  only at 2^34-2^38, full output and `-b 1`, s 6.0-7.9; disk mode at 2^36/2^38 matches to ~10%.
- **Precomp: 11.8 GB at every size from 2^34 up [M].**
- **Disk products** use the engine's own full-size plan (`-plan`) [C]. One product needs threads x 0.5-2.2 GB plus a
  fixed part, 31 GB at depth 2 and 14 GB at depth 3. At 24 / 12 threads that is 83 / 57 GB at depth 2 and 66 / 40 GB
  at depth 3.
- `model/disk.py` takes the per-depth need (`ram_need=`) and a RAM budget like `-XB` (`ram_budget=`).

| peak RSS [E] | configuration | run days (chain 1.27) | core-h | processor core-h | disk products | peak disk |
|---|---|---|---|---|---|---|
| ~1,100 (today) | -M 2e9 (10 disk depths), 24 threads/product: in-RAM ~820 + products 277 | 1.74 | 8,000 | ~6,600 | 258 TB | 91.5 TB |
| ~710 | -M 1e9 (11), 24 threads: 420 + 290 | 1.82 | 8,400 | ~6,800 | 299 TB | 92.6 TB |
| ~540 | -M 1e9, 12 threads, -XB 120: 420 + 120 | 1.89 | 8,700 | ~6,800 | 299 TB | 93.3 TB |
| ~335 | -M 5e8 (12), 12 threads, -XB 120: 215 + 120 | 2.04 | 9,400 | ~7,000 | 340 TB | 94.9 TB |
| ~245 | -M 2.5e8 (13), 12 threads, -XB 130: 115 + 130 | 2.21 | 10,200 | ~7,100 | 381 TB | 95.4 TB |

- **Run days are the earlier model's** (before session 9, without the disk adds): read them as relative costs between rows. The absolute estimate is the section above.
- **Cost of each added disk depth:** +41 TB of disk products, +0.23 days of drive time (the drives become the limit)
  and ~+170 core-h.
- **What does not scale down:**
  - precomp, 11.8 GB;
  - the fixed part of each disk product, 31 GB at depth 2;
  - the RAM powers (2 per RAM depth, ~44 GB at -M 2e9).
- **Being priced, not built:**
  - a lean in-RAM multiply for the top one or two RAM depths. FLINT's scratch is 8.8-12.6x the product [M whale,
    small shapes]; the packed four-step stores are ~4.6x;
  - products of different depths not computing at the same moment (they start together on the left spine).

## The end-to-end measurement [M, i8ge.48xlarge, 2^38, -b 1 -Z 3, B(r,512) c 16 with a team of 8, THP always]

| | old engine (1c03431) | integration build |
|---|---|---|
| from disk (-M 2^28, 4 disk depths, checkpoints) | 670 s (full output, no certificate) | **438.3 s = 1.594 ns/step**, 105.5 cores on average, peak RSS 238 GB, peak disk 211 GB, 1,277 GB moved, certificate OK |
| in RAM | 574 s | **357.4 s = 1.300 ns/step**, 119.4 cores on average, peak RSS 514 GB, certificate OK |

Disk and RAM outputs identical; H^(2^38)(10) mod 4 = 3 as before.

## The out-of-core multiply: what changed and what it measured

| change | effect [M] |
|---|---|
| asynchronous I/O (pool of I/O threads, read-ahead and write-behind rings) | 2 drives, 8 threads: 5.21 -> 3.83 s/GB at the same RAM |
| residues packed to 50 bits in the transform stores | 18.25 -> 14.70 disk bytes per output byte |
| cached-transform products use their own rows | 14.70 -> 13.72 B/B (T(a) 87 -> 80.5 GB at 2^31) |
| pass 3 writes whole pages (edge pages), no fix-up pass | fix-up 5.6 s -> 0 at 2^31 |
| pass 2 streams the cached transform (one row buffer) | pass 2 -1.5 s; half of pass 2's per-thread RAM at full size |
| transform stores in RAM, whole or in part (`-XR`) | 40 GB: 10.0 B/B; all of T(a): 4.5 B/B; ~0.02 days of disk part per 100 GB [E] |
| `-XT KB` tile floor (was `-TK`), `-HX d,...` per-depth caching switch | options; `-XT 64` saves ~2 GB per thread at full size for ~6% time, ~10% processor |
| tried, kept off: Garner CRT (`OOC_GARNER=1`), NEON transposes (`-DOOC_NEON_TR8`), deeper pass-3 read-ahead (`OOC_QD3`) | slower or equal on Graviton4 |

- On the run box (2^33, 137 GB output):
  - The new code at 48 threads runs at the old code's 192-thread speed: 0.696 vs 0.721 s/GB, with 13.72 vs 19.01 disk
    bytes per output byte.
  - 192 threads add nothing (0.716 s/GB).
  - Three products at once reach 28.5 GB/s in aggregate, which is the box's ceiling for this request mix.
- Processor time: ~17 core-s per GB of output at 8 threads (2 drives), 25.3 at 48 threads on the run box; FLINT's
  FFT kernels are ~47% of it and its CRT ~15%. The 13 core-s/GB target was not reached.
- Every change is bit-exact: flint_mpn_mul checks at many shapes and CRT profiles (4–8 primes), the residue check on
  every product, `OOC_FAULT` caught. Suites: test_disk.sh (55 checks, with disk products in every -DS configuration),
  test_cert.sh, test.sh, with and without the pipeline and the certificate (LOG).

## Disk products' processor time and the disk adds (2026-11-12, session 8 and whale) [M unless marked]

- **Kernel time, not the multiply.** A 2^30 x 2^30-limb product (17.2 GB out, cached transform, 12 threads,
  i8ge.6xlarge, 2 drives):
  - from disk: 868 core-s, 584 of it kernel;
  - with its stores in RAM: 287 core-s (16.7 core-s/GB), as FLINT (16.2-16.6).
- **The cause:** XFS converting the preallocated (unwritten) extents of every new store file on first write.
  `OOC_POOL_GB` keeps freed store files and hands them, already written, to the next store. The second product:
  93.2 -> 64.9 s, 827 -> 332 core-s (kernel 545 -> 51), i.e. ~48 -> 19.3 core-s/GB.
  - One I/O queue per drive (`OOC_IOQ`) or fewer I/O threads cut the kernel time by a third without the pool, but
    are slower on 2 drives.
  - Both switches are off by default until the 16-drive measurement.
- **The disk depths' adds** are 663 TB of drive traffic and ~0.20 days on the main thread at full size [E,
  `model/adds.py`, matching the measured 2^36/2^38 runs to 2-8%].
- **Sums at the disk depths (`-DSUM`)** remove the add passes:
  - a value stays a sum of addends;
  - no carries are needed: H^k(2^k q + r) = 3^k q + H^k(r) for every r >= 0;
  - the product's first pass sums its q ranges' residues; the RAM-subtree load sums the low ranges.

  Modelled: -490 TB of drive bytes (12%) and the 0.18 days of adds [E]. Bit-exact and certified on whale
  (test_disk.sh, test_cert.sh including kill/resume while a value is a sum); off by default until the 16-drive
  run.
- **Lean in-RAM multiply, priced, not built** (decided):
  - FLINT's scratch is 11.4x the product, the four-step in RAM ~5.1x, at +30% processor;
  - the in-RAM peak is the top product's own scratch (serialising products: -3.6%);
  - -M 1e9 + lean + 12 threads per product: ~456 GB at +0.12 days [E].

## What is open
1. **The chain's base rate under the split at full-size RAM subtrees** (2^37.7 steps; the rehearsals had 2^34): the
   largest uncertainty of the 1.64-day estimate.
   - Model [E]: 1.12-1.20 ns/step with no disk product in flight (rehearsal 4: 1.13), i.e. a run of ~1.63-1.72 days.
   - Cheapest measurement: `hydra 39 -M 2^30` with rehearsal 4's options, about 11-12 min of run plus ~10 of
     bootstrap, ~$1.
     - Its four RAM subtrees are 2^37 steps; the last two start from full-size inputs, as the run's do.
     - The run log's subtree lines give each one's ns/step.
   - A RAM-only 2^38 confined to 140 cpus (~6 min) is cheaper, but from x = 10 its largest full-input subtrees are
     only 2^36 steps.
2. **The store-file pool at full size.** Its default cap (5% of the drives, ~5.5 TB) would sit on top of a modelled
   ~91-95 TB peak, while the engine's large tiles leave it almost no gain (sessions 10, 12): run it off
   (`OOC_POOL_GB=0`) or capped low (RUNBOOK draft).
3. **Pass 1 and pass 3 request sizes** (10 M reads of 22 KB, 26 M writes of which half under 8 KB per 0.58 TB
   product): worth ~1-2 core-s/GB. Coalescing costs RAM per product thread; deferred.
4. **One-process multi-product benchmark:** deferred; the rehearsals measure the engine's own products directly.
5. **Smaller boxes:** off, as decided (disk floor ~51-55 TB against ~50 / ~37 usable).
- Done since the first version of this list:
  - per-drive I/O queues: 34.6 GB/s, past the old 28.5 ceiling;
  - the cpu split (`-DC`);
  - test_cert.sh with the pipeline;
  - disk mode's cost at 2^38 (24 threads per product).

## Engine patch for the lead (marked `[DISK]`)
- `dlevel.c`:
  - `-XR` RAM stores per depth;
  - `-HX` per-depth caching switch;
  - `TILE_MIN` as `-XT` (was `-TK`);
  - `cfg.bhat` set where cached transforms are planned;
  - the disk reservation lowered by the RAM part;
  - one summary field.
- `hydra.c`: the options and the summary field.
- `test_disk.sh`: `-XR` and `-HX` configurations, and the per-configuration disk-product count.
- `test_cert.sh` (integration): the `PIPE` hook and the fault-fired check.
- Everything else is in `ooc/`, `bench/` and `model/disk.py`.

Spent on AWS by this lane: ~$20.8 (dev-box sessions, run-box sessions 6-12; session 12 ~$2.9).
