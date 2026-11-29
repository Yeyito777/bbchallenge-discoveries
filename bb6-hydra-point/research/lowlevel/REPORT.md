# LOWLEVEL report: assembly, SIMD and systems tuning

2026-11-08/09. Labels: **[M]** measured by us (machine, size and threads given), **[E]** extrapolated (model given).
Machines (AWS spot, eu-north-1): **Zen 4** = c7a.8xlarge / m7a.8xlarge (32 cores, EPYC 9R14, 4 CCDs of 8, one
socket); **Graviton4** = c8gd.8xlarge (32 Neoverse V2 cores) and i8ge.6xlarge (24 cores, 2 x 7.5 TB instance NVMe,
the drives of the planned i8ge.48xlarge); **Intel EMR** = i7ie.6xlarge (Xeon Platinum 8559C, 12 cores / 24 threads).
"Engine" = ENGINE's committed `engine/hydra.c` (revision named) built by `mkll.py`. Everything is bit-exact against
the naive reference: `test_ll.sh`, 272 checks, 0 failures, on Zen 4 and on Graviton4. Code hand-over:
`FOR-ENGINE.md` (ENGINE has integrated both kernels, commit 2d01848). History and dead ends: `LOG.md`.

## Bottom line

- **The in-RAM chain is bound by core-to-core transfers, so Graviton4 is the faster box** [M]. Same 32 cores:
  2^30 in 2.99 s vs 3.50 s on Zen 4, 2^32 13.45 vs 15.3 s (1.15x, and cheaper per hour), although Graviton4
  multiplies 1.5-1.9x slower per core. Handing n limbs from one core to another and adding them costs 1.0 ns/limb
  on Graviton4 (any pair), 1.3 within a Zen 4 CCD but 4.3 across CCDs, and 2.1 on Intel EMR.
- **Mid-size products 2-5.7x lower latency** [M] with `pmul/hp_team.c`: ENGINE's cached-transform product split over
  a spinning team, bit-identical. K = 2^8..2^15 limbs of steps: 17.3 -> 8.3 us (5 threads) up to 2711 -> 480 us
  (8 threads) on Zen 4; same factors on Intel. No end-to-end gain shown on 32-core boxes: the helpers compete with
  the 18 workers, and the binding waits move to K = 128-256, where products (~10-30 us) are too small to split.
  Needs the big box, with the smallest-K workers kept in main's CCD.
- **NVMe on i8ge: 3.05 GB/s read, 1.51 write per drive, regardless of pattern** [M] (block 128 KB-16 MB, queue depth
  4-64, strided, random; linear over drives; no write cliff over 360 GB). 16 drives [E]: ~48 GB/s for balanced
  read/write traffic, 2-3x HARDWARE's 15-25 GB/s assumption, if the 48xlarge has no instance-level cap.
- **THP = always**: 7% at 2^32 on Zen 4 (15.4 -> 14.35 s), ~2% on Graviton4 [M]. Free.
- **Bottom levels (K <= 16) 2x faster** [M] with an asm kernel (`ll_kern2.h`): 0.37-0.50 ns/step at K = 8 on the
  three machines, vs ~1.6 for the engine's earlier code. Not binding today.
- **AVX-512 IFMA NTT**: no gain on Zen 4 (HEXL ties FLINT, 3.69 vs 3.65 ns/point), 1.1-1.44x on Intel EMR at 2^10-2^15
  points, none from 2^17 up [M]. Not built; worth ~1.2x on mid-size products on Intel boxes only [E].
- **Effect on the full run** [E]: in RAM, the box choice (Graviton4 ~0.87x) and THP (~0.95x on x86) are measured
  gains of ~1.15x; ENGINE's ~5 days becomes ~4.3 days on Graviton4, before any team gain. The team kernel could take
  the per-depth product floor from ~1.2-2.0 to ~0.5 ns/step at K >= 256 once K = 128-256 stop binding: up to ~2x on
  the in-RAM part. Disk part: if ENGINE's out-of-core multiply runs at the measured drive limits (and does ~16x the
  output in I/O), the top levels take ~0.75-1 day on one i8ge.48xlarge instead of ~1.7.

## 1. The critical path

### 1a. Bottom kernel (K <= 16 limbs of steps), `ll_kern2.h`
- 40-step passes `x <- (x >> 40) * 3^40 + H^40(x mod 2^40)`: 3^40 < 2^64 is one word (the "TB up to 40" question:
  yes, as the pass multiplier). H^40(r) stays below 2^63.4, so the leaf runs in 64-bit words with a 4 KB table
  (2^10 entries, 4 rounds, in L1). 2^12-2^16 tables need as many rounds or sit in L2 and are slower.
- Sliding bit offset instead of a per-limb shift; inner loop MULX (memory operand) + one ADC chain at 1.65
  cycles/limb on Zen 4 (GMP mpn_mul_1 2.1-2.5); arm64 MUL/UMULH/ADCS at 2.0 (GMP 1.4, not tuned further). The next
  pass's leaf (a ~25-cycle chain) needs only the two lowest new limbs and overlaps the rest of the pass.
- ns per Hydra step, random inputs of 1.6K+1 limbs, 1 thread [M]:

| K | 1 | 2 | 4 | 8 | 16 | 32 | 64 |
|---|---|---|---|---|---|---|---|
| Zen 4 | 0.56 | 0.48 | 0.41 | 0.40 | 0.56 | 0.98 | 1.79 |
| Graviton4 | 0.54 | 0.49 | 0.49 | 0.50 | 0.65 | 1.03 | 2.04 |
| Intel EMR | 0.47 | 0.43 | 0.38 | 0.37 | 0.43 | 0.75 | |

- Engine at 2^30 on Zen 4 (`-t 32 -p 32`, engine a49654f): the K <= 16 subtrees take 0.80 s of main-thread time with
  the kernel vs about 1.7 s before; the total does not move (3.5 s) because main then waits on the workers [M].
- Floor: the low limb evolves sequentially, one 40-step leaf (~25 cycles) per pass = ~0.65 cycles per step.
  K = 4..8 is within 2x of it.

### 1b. Small products by fixed powers of 3 (K = 32..256, 50-400 limbs)
- FLINT is at ~1.0 cycle per limb^2 at 64 limbs (1.25 us for 64x64 on Zen 4) and 0.73 at 256 (Toom) [M]; scalar
  MULX/ADX code cannot beat that by a useful margin.
- IFMA: Zen 4 does one zmm VPMADD52 per cycle, Intel EMR two (`ifma/ifmatp.c`) [M]. A radix-2^52 schoolbook or
  Karatsuba against a pre-laid-out 3^(64K) could be 1.5-2x faster at 100-400 limbs on Zen 4 and more on Intel [E].
  Not written: x86 only, and the best box (Graviton4) has no IFMA.

### 1c. What binds the chain [M]
- Zen 4, 2^28, `-L 16`, perf + `-V`: main thread 0.83 s = bottom kernel 0.20 + adds of worker results 0.25 +
  waiting on workers 0.37 (K = 128-512). Each depth's worker handles its nodes in turn, and node i+1's product needs
  node i's result, so each depth carries T(K)/(64K) ns per step of serial product time: 1.0-1.65 in isolation and
  1.2-2.0 in situ at every K from 128 up. The chain is about the max of these over depths, plus the adds and hand-offs.
- Hand-off and add cost per node is the core-to-core transfer (section 3). On Zen 4 a CCD has only 8 cores: main plus
  the 7 smallest-K workers. Everything else hands off across CCDs at 3.4x the cost.
- Teams bring K >= 256 to 0.25-0.57 ns/step in isolation; K = 128 (203-limb products, ~10 us) stays at ~1.2 and then
  limits. Below that needs a faster ~200-limb product (1b) or a structural change at those depths (ENGINE/OPT).

## 2. Big-multiply kernels

| 1 thread unless noted | Zen 4 | Graviton4 | Intel EMR |
|---|---|---|---|
| FLINT one-prime NTT fwd+inv, ns/point, 2^12 / 2^16 / 2^20 | 3.65 / 4.62 / 6.01 | 7.67 / 10.17 / 13.47 | 3.98 / 5.31 / 7.01 |
| HEXL NTT, IFMA prime < 2^50, 2^12 / 2^14 / 2^20 | 3.69 / - / - | n/a | 3.52 / 3.40 / 7.36 |
| cached-transform product K=2^10 / 2^12 / 2^14, us | 115 / 279 / 1327 | 110 / 506 / 2274 | 96 / 313 / 1449 |
| same, team (threads) | 23.7 (6) / 61.6 (8) / 232 (8) | | 25.1 (7) / 71.0 (7) / 273 (8) |
| flint_mpn_mul K=2^14, 8 threads, us | 520 | 526 | 1182 (ENGINE, 24xlarge) |
| flint_mpn_mul K=2^20 (1.66M^2 limbs), 1 / 8 threads, ms | 217 (169 THP) / 35 | 333 / 40 | 178 / 25 (ENGINE) |

- FLINT 3.4 fft_small is AVX2/NEON only (`vec8d` is two `__m256d`). HEXL (github.com/intel/hexl) without IFMA
  (prime >= 2^50) is 1.6-1.7x slower than FLINT on both x86 machines.
- Team split vs FLINT's own threads: FLINT does nothing below K = 2^11 and reaches 255 us at 2^13 with 8 threads
  (ours 118); ENGINE's 2x2 split (`-S`, twice the work) made 2^30 slower on 32 cores (3.50 -> 6.10 s).

## 3. Systems

| core-to-core: write n limbs, add them on another core (`xfer/xfer.c`) | flag round trip | 512 limbs | 4096 limbs |
|---|---|---|---|
| Zen 4, same CCD | 58-61 ns | 0.96 us | 1.3 ns/limb |
| Zen 4, other CCD | 389-415 ns | 3.3 us | 4.3 ns/limb |
| Graviton4, any pair | 256-271 ns | 1.2 us | 1.0 ns/limb |
| Intel EMR, other core | 105-122 ns | 1.4 us | 2.1 ns/limb |
| Intel EMR, SMT sibling | 44 ns | 0.37 us | 0.77 ns/limb |

- **Placement**: ENGINE pins main to cpu 0 and the deepest workers next to it, and keeps team/split groups inside a
  CCX. On Zen 4 the smallest-K workers should get main's CCD first; teams go to other CCDs.
- **Spinners must never exceed physical cores**: 38 spinners on 32 cpus turned 0.9 s into 324 s; ENGINE's default
  teams on a 12-core/24-thread box made 2^30 3x slower (12.27 vs 4.13 s with `-T 1`).
- **THP**: always vs madvise (Ubuntu default): Zen 4 2^32 15.33/15.50 -> 14.32/14.39 s, big single-thread products
  1.08-1.28x; Graviton4 ~2%. 1 GB pages not tried (THP already removes most of the fault cost: main-thread sys
  1.6 -> 1.0 s at 2^32 on Zen 4).
- **NUMA**: not measured; all my boxes were one socket. The 128- and 192-core boxes are two: keep main, the deep
  workers and their teams on one socket.
- **NVMe** (i8ge.6xlarge, `disk/nvme_fio.sh`, fio + io_uring + O_DIRECT on raw drives, `results/fio_i8ge6.txt`):
  per drive 3.05 GB/s read and 1.51 GB/s write at every block size from 128 KB to 16 MB and queue depth 4 to 64;
  strided (1 MB of every 8 MB) and random 4 MB reads the same; 50/50 mixed 1.51 + 1.51; two drives exactly 2x; no
  write slowdown over 4 min (~360 GB). CPU: 1-3% of a core per drive at >= 4 MB requests. For the out-of-core
  multiply: request size and order don't matter above 1 MB; per drive, reads + writes share ~3 GB/s with writes
  capped at 1.5, so spread the writes over all drives; queue depth 4 per drive is enough.
- [E] Disk-part time: ENGINE's top ~6 levels are ~195 TB of product output; at its planned ~16x the output in I/O
  that is ~3.1 PB, i.e. ~0.75 days at 48 GB/s for balanced traffic (~1 day if two thirds of it is writes, which
  cap at 24 GB/s), vs ~1.7 days in the current estimate, provided the multiply's compute keeps up with the drives. Confirm the 48xlarge has no instance-level cap with one fio run on it (192 vCPUs: the whole quota).

## Files and how to rerun

- `mkll.py`: writes `hydra_ll.c` from ENGINE's committed `engine/hydra.c` (adds the `-L`/`-T` hooks for revisions
  before 2d01848, copies it unchanged after) and copies ENGINE's `hp_mul.c/h`, `hydra_ref.c` and kernels into `eng/`.
  `make` builds into `bin/` against `../engine/deps` (on a box: symlink `~/deps/flint` and `~/deps/src/flint-3.4.0`
  there). `test_ll.sh`: the bit-exact suite.
- Kernels: `ll_kern2.h` (bottom kernel; `ll_kern.h` and `ll_kern40.h` are the earlier v0/v1, x86 only),
  `pmul/hp_team.c/.h` (team products). Benches: `kbench.c` (`bin/kb2`), `mbench.c`, `pmul/teambench.c`,
  `pmul/teamstress.c`, `ntt/nttbench.cpp` + `ntt/flint_ntt.c` (HEXL vs FLINT; HEXL built from github.com/intel/hexl
  with cmake), `ntt/flintntt_main.c`, `ifma/ifmatp.c`, `xfer/xfer.c`, `disk/nvme_fio.sh` + `disk/fiosum.py`.
- Boxes: `aws/box.sh up` with `BOX_BOOT=bootstrap-lowlevel.sh`, plus `BOX_TYPES=... BOX_ARCH=arm64` for Graviton.
  Logs from the boxes: `results/`.
