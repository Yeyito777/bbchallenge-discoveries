# ENGINE: the fast exact program for H^N(x)

`H(n) = floor(3n/2)`. Target: `N = m = 114,817,814,715,809` steps from `x = 10`; the final number has 6.7e13 bits
(8.4 TB), and only its last bit decides the hydra point. Dated history, commands and dead ends: [`LOG.md`](LOG.md).
Labels: **[M]** measured (machine, size), **[E]** extrapolated (model stated), **[C]** counted by the simulator.

## Programs

| File | What it is |
|---|---|
| `hydra.c` | The engine (current version, "v3"). `make bin/hydra`; `bin/hydra -n N [-x X] [-o FILE] [-b LIMBS] [-t THREADS]`, `-v` for per-depth timers. |
| `hydra_v1.c` | v1, frozen for comparisons. |
| `fftp/hp_mul.c` | Private copy of FLINT 3.4.0 `fft_small/mpn_mul.c` + multiply against a cached transform of one operand (`hp_precomp_*`), + extra CRT profiles (8 primes, 152–176 bits) for operands past ~2^30 limbs. |
| `fftp/hp_team.c`, `fftp/ll_kern2.h` | From LOWLEVEL: one cached-transform product split over a spinning team (bit-identical), and a MULX/UMULH bottom kernel for nodes of K <= 16 limbs. ENGINE fixed a lost wake-up in the team (see LOG). |
| `ooc/ooc.c`, `ooc/oocbench.c` | Out-of-core multiply: four-step NTT on fft_small's primes, tiles on striped NVMe files with O_DIRECT; residue check; cached transform of a fixed operand (`ooc_bhat_*`); memory-aware shape. |
| `dlevel.c` | The disk level of the recursion (included by hydra.c): disk numbers, products, adds, powers, manifest checkpoints, resume, integrity checks. |
| `fftp/resid.h` | Residues mod a random 61-bit prime (Montgomery), for the integrity checks. |
| `test_cert.sh` | The run certificate (`-Z`) in disk mode: segments, faults, kill/resume. |
| `test_disk.sh` | Forced out-of-core mode (`-M` caps the RAM depths) checked bit for bit against the reference, incl. truncated mode. |
| `bench/ckpt_store.py` | Off-box checkpoint copy: <= 4 GiB objects over 16 key prefixes + manifest with sha256 each; parallel worker processes; `dir:`, `s3://` or presigned `urls:`. |
| `bench/s3bench.py`, `bench/copytest.sh`, `bench/freecpus.sh` | S3 throughput per stream and in aggregate; the copy alongside a disk run (slowdown, kill/wipe/pull/resume); CPUs the engine leaves free. |
| `ref/hydra_ref.c` | `naive/hydra_naive.c` verbatim + byte export (env `REF_OUT`): the reference for every check. |
| `test.sh` | Bit-exact check of `bin/hydra` against the reference. |
| `model/sim.py`, `model/mem.py`, `model/estimate.py` | Product sizes per depth, peak memory per depth, and the time/cost model. |
| `model/diskplan.py` | Dry run of the full-size disk plan: disk use over time, checkpoint size, reclaim trade-off (`results/diskplan.txt`). |
| `RUNBOOK.md` | The real run: launch, monitor, checkpoints, failures and resume, collecting the bit. |
| `bench/progress.sh` | Chain progress of a running disk-mode run, from its manifest. |
| `bench/*.sh` | The box sessions that produced `results/`. |

Build: FLINT 3.4.0 from the release tarball into `deps/` (not in git), see LOG.md "Setup". The Makefile expects
`deps/flint` and `deps/src/flint-3.4.0`. On AWS: `aws/bootstrap-hydra.sh` in the discoveries repo.

## Method

- **Limb-aligned halving recursion.** Every step count above the leaf is a multiple of 64, so the split
  `x = [r | q]` at K limbs is a pointer: `A(x, K) = q 3^(64K) + B(r, K)`, `B(r, K) = A(A(r, K1), K - K1)`.
  `N mod 64` single steps go first. Leaf: 64 steps on 128 bits with a 16-bit table, or LOWLEVEL's 40-step-pass
  kernel for whole K <= 16 subtrees.
- **One worker thread per depth.** At each depth one node is in flight at a time, and its product
  `q 3^(64K)` runs on that depth's worker while the main thread recurses into `B(r, K)`. So depths run
  concurrently and the main thread carries only the leaves, the small products and the adds. Spinning hand-offs
  (pause, yield, then 100 us futex naps), workers pinned one per physical core, deepest next to the main thread.
- **Cached transforms of 3^k.** Built bottom-up by a background thread, only for (depth, K) that ever see
  `q != 0`, used from K >= 512 limbs. At K = 512–8192, products are split over a 6-thread team (LOWLEVEL).
- **Truncation** (`-b L`): `H^k(x) mod 2^j = H^k(x mod 2^(k+j)) mod 2^j`, so the run needs only the last bits;
  the full mode is what the checks compare.
- **Out-of-core multiply** for products that don't fit in RAM: coefficient n = m + rC as an R x C matrix;
  pass 1 column transforms (truncated to the R_out rows the product needs) with the twist; pass 2 row transforms,
  pointwise product, inverse rows; pass 3 inverse columns, CRT straight into the output, overhangs added by a
  streaming fix-up. All disk I/O is in whole tiles (G rows x M columns x np primes).

## Correctness

`./test.sh`: for 17 sizes (1, 63, 64, 65, 75, 127, 128, 129, 1000, 4095, 4096, 4097, 100003, 1e6, 3333333,
2^24, 25000001 steps), sha256 of the engine's bytes vs the reference under 13 configurations (leaf sizes, split
ratios 0.37/0.55/0.63, workers at every depth, split products, teams, no teams, no bottom kernel, cached
transforms forced at small K, memory caps, parallel adds), plus the truncated mode at 3 widths against the
reference mod 2^(64L). **272/272 checks pass** on x86-64 (whale) and on arm64 (i8ge.24xlarge and i8ge.48xlarge,
Graviton4) [M]; earlier versions of the suite (70–204 checks) passed on m7a and i7ie.
The out-of-core multiply is checked against `flint_mpn_mul` limb for limb at 20000^2 ... 2^24 x 26591232 limbs in
RAM, at 1000003 x 700001 and 2^24 x 26591232 with files (whale), and at 2^27 x (2^27 + 1) and 2^28 x 2^28 with
O_DIRECT files on 8 NVMe drives (i7ie) [M]; every CRT profile (84 ... 184 bits) is checked at 2000003 x 1500001.

## Measured times (all bit-exact)

Machines: whale = Ryzen 5 3600XT (6 Zen 2 cores); m7a = m7a.32xlarge (128 Zen 4 cores, 16 CCDs); i7ie.24xl =
48 Emerald Rapids cores / 96 threads, 768 GB, 8 NVMe; i8ge.24xl = 96 Graviton4 (Neoverse V2) cores, 768 GB,
8 NVMe; i8ge.48xl = 192 Graviton4 cores, 1.5 TB, 16 NVMe.

| Program | Machine | Threads | Steps | Seconds | ns/step | Peak RSS |
|---|---|---|---|---|---|---|
| naive (GMP mpz) | whale | 1 | 2^27 | 7.8 | 58 | — |
| naive | whale | 1 | 2^30 | 85.6 | 80 | — |
| v1 | whale | 1 | 2^27 | 4.34 | 32 | 0.23 GB |
| v1 | m7a | 1 | 2^30 | 34.6 | 32 | 1.8 GB |
| v1 (PARK 1024) | m7a | 128 | 2^30 | 9.8 | 9.1 | 4.1 GB |
| v2 | m7a | 1 | 2^30 | 25.0 | 23 | 5.3 GB |
| v2 | m7a | 128 | 2^30 | 3.0 | 2.8 | 1.9 GB |
| v2 | m7a | 128 | 2^32 | 12.6 | 2.9 | 6.7 GB |
| v2 | m7a | 128 | 2^34 | 52.5 | 3.1 | 26.8 GB |
| v2 | i7ie.24xl | 1 | 2^32 | 110.4 | 26 | 6.5 GB |
| v2 | i7ie.24xl | 96 | 2^32 | 13.2 | 3.1 | 6.9 GB |
| v2 | i7ie.24xl | 96 | 2^34 | 54.3 | 3.2 | 27.4 GB |
| v2 | i7ie.24xl | 96 | 2^36 | 246.7 | 3.6 | 96.8 GB |
| v3 | i8ge.24xl | 96 | 2^30 | 2.10 | 1.96 | 1.9 GB |
| v3, no teams | i8ge.24xl | 96 | 2^30 | 2.47 | 2.30 | 1.9 GB |
| v3 | i8ge.24xl | 96 | 2^32 | 8.54 | 1.99 | 7.1 GB |
| v3, no teams | i8ge.24xl | 96 | 2^32 | 9.93 | 2.31 | 7.1 GB |
| v3 | i8ge.48xl | 192 | 2^34 | 34.9 | 2.03 | 28.1 GB |
| v3, no teams | i8ge.48xl | 192 | 2^34 | 42.1 | 2.45 | 28.1 GB |
| v3 | i8ge.48xl | 192 | 2^36 | 141.1 | 2.05 | 107 GB |
| v3, no teams | i8ge.48xl | 192 | 2^36 | 170.8 | 2.49 | 107 GB |
| v3 | i8ge.48xl | 192 | 2^37 | 284.5 | 2.07 | 202 GB |
| v3 | i8ge.48xl | 192 | 2^38 | 570.3 | 2.07 | 412 GB |

The 2^38 run (H^(2^38)(10) mod 4 = 3, 1.6e11 bits) compares with the community record of 2^38 steps in ~30 h on one
core with 128 GB; it is beyond the naive baseline, so only sizes up to 2.5e7 steps are checked bit for bit.

v1 → v2 ablation at 2^30 on m7a (LOG.md): the main factor is handing products to workers down to K = 32 limbs
(13.6 s without it); building only the powers that are used, FFT threads only above K = 8192, the background
power thread and pinning each matter 25–57% when removed alone.

Out-of-core multiply, files striped over the instance-store drives, O_DIRECT [M]:

| Machine | Drives | A x B limbs | Product | Seconds | GB/s | disk bytes / product bytes |
|---|---|---|---|---|---|---|
| i7ie.24xl | 8 | 2^30 x 2^30 | 16 GB | 27.2 | 13.9 | 22 |
| i7ie.24xl | 8 | 2^32 x 2^32 | 64 GB | 109 | 13.9 | 22 |
| i7ie.24xl | 8 | 2^32 x 6.8e9 | 89 GB | 143 | 14.0 | 22.6 |
| i7ie.24xl | 8 | 2^33 x 2^33 | 128 GB | 217 | 13.9 | 22 |
| i8ge.48xl | 16 | 2^27 x (2^27+1), checked | 4 GB | 2.7 | 17.5 | 22 |
| i8ge.48xl | 16 | 2^32 x 2^32 | 64 GB | 52.0 | 29.1 | 22 |
| i8ge.48xl | 16 | 2^33 x 2^33 | 128 GB | 109.9 | 27.5 | 22 |
| i8ge.48xl | 16 | 2^34 x 2^34 | 256 GB | 221.1 | 27.4 | 22 |
| i8ge.48xl, 96 threads | 16 | 2^32 x 2^32 | 64 GB | 58.5 | 25.9 | 22 |

Engine and multiply at once on i8ge.48xl [M]: hydra 2^36 141.1 → 158.8 s (+12%), multiply 2^33^2 111.8 → 121.3 s
(+8%).

fio, all drives at once, O_DIRECT [M]: i7ie.24xl (8 drives) write 12.7, read 25.5, random 256 KB read 24.8,
mixed 512 KB 12.3 + 12.3 GB/s. i8ge.48xl (16 drives) write 25.3, read 50.8, mixed 512 KB 25.1 + 25.1, mixed 4 MB
for 2 minutes 24.3 + 24.3 GB/s: linear in drives, no box-level cap. The multiply's pass 1 runs at the drives' write
limit; the whole multiply gets 55% of the mixed bandwidth.

FLINT fft_small, one thread, 2^24 x 2^24 limbs [M]: 99 ns per output limb on Zen 4, 82 on Emerald Rapids, 101 on
Graviton4. Graviton4 still wins the engine: the chain is bound by core-to-core hand-off latency, which its
single-die mesh does better than Zen 4's chiplets (LOWLEVEL measured 1.0 vs 2.1 ns per limb moved, Graviton vs Intel).

## Extrapolation models

- **naive**: T ~ N log(N)^2.85 from 2^27–2^30 → ~374 days on one core (BRIEF) [E].
- **Engine chain** (in RAM): the main thread is the critical path. Total work is only ~60–70 core-days, far
  below cores x wall time, so wall time = N x sigma(N), with sigma the measured ns/step, extrapolated linearly in
  log2 N from the two largest measured sizes on the same machine [E].
- **Out-of-core depths**: from `model/sim.py`, with truncation, depths 2–9 do 254 TB of product output (a 1.5 TB box
  keeps depths >= 10 in RAM, `model/mem.py`). Disk time = f x 254 TB / bandwidth, with f = 22 measured; f ≈ 16 once
  3^K's transform is cached on disk per depth and the fix-up is fused into pass 3 [E].
- **Overlap**: each out-of-core product runs inside its node's window, concurrently with the in-RAM subtree, so the
  wall time is about max(chain, disk) [E]; `model/estimate.py` reports both max and sum.

## Run readiness (2026-11-09)

Run the target as `hydra -n 114817814715809 -b 1 -t 192 -D /mnt/d0,...,/mnt/d15 -M <RAMK> -C -G run.log` on an
i8ge.48xlarge, with `bench/ckpt_store.py push` alongside for the off-box copy and `-r` to resume.

- **Disk depths** (`-D dirs -M RAMK`): depths whose K exceeds RAMK limbs keep their numbers in write-once striped
  files; their products go through the out-of-core multiply on a thread per node, concurrent with the subtree;
  adds and loads are streamed; the deepest disk node's subtree runs in RAM. Forced-disk runs are bit-exact against
  the in-RAM engine on the full output: 2^34 and 2^36 (i8ge.6xlarge), **2^38 (i8ge.48xlarge, 4 disk depths,
  2.6 TB moved: 670 s vs 574 s in RAM)**; `test_disk.sh` 30/30. A disk budget (`-U TB`) makes big products queue
  for transform-store space; the multiply's buffers are sized per thread (`-X GB`, default 4).
- **Checkpoints** (`-C`, `-r`): every live disk number is in a manifest (node path, size, residue), rewritten
  atomically after fdatasync of its files; resume replays the recursion and skips what is done. Kill -9 and resume:
  bit-exact (whale, 25,000,001 steps; i8ge.48xlarge, 2^40, see LOG). Off-box: `ckpt_store.py` (objects of <= 4 GiB
  from a fixed pool, two manifest slots, sha256 per object; restore checks every hash). Tested with a `dir:` store
  and wiped drives. **S3 waits on the owner**: the account guardrail denies temporary credentials (federation
  tokens and instance roles), so the box needs either a bucket-only IAM key or presigned URLs from whale
  (`aws/presign_ckpt.py`, `urls:` store). Bucket `bbch-hydra-ckpt-ACCOUNT` exists, empty.
- **Integrity**: a random 61-bit prime per run (`-Q`); every disk product (A B = C mod p), every RAM product of
  >= 2^14 output limbs (checked in its worker, after the hand-off), every write and full read of a disk number;
  the manifest logs each number's residue and a running FNV hash chain of the checkpoint states. Injected one-bit
  faults (`OOC_FAULT=1`, `HYDRA_FAULT=depth`) are caught. Cost at 2^34 +0.3-0.8%, at 2^38 within run-to-run noise.
- **I/O cuts**: boundary read-modify-write instead of the full fix-up pass, cached 3^K transform per disk power:
  2^33 x 2^33 limbs on 16 drives 109.9 → 98.9 → 79 s per product (0.80 → 0.58 s per GB of product).
- **Rehearsal past RAM** (i8ge.48xlarge): 2^40 steps twice, once killed with -9 at 1500 s and resumed (4 disk
  depths), once uninterrupted with a different RAM cap (5 disk depths, 16.8 TB moved, 2952 s): identical
  643-Gbit results (sha256 fd433b6f...). Disk mode costs ~0.09x of the chain per disk depth with products,
  mostly the main thread's disk adds (~3 GB/s, competing with background products for the drives).

**Run certificate (2026-11-11, LOG)**: `-Z 3` logs every bottom call to checker threads running BREAKTHROUGH's
independent code. With `-b 1` the run is cut into 11 segments, each ending in a number kept whole on the right edge,
each certified from byte residues; at the end the checker links them and rebuilds the result's low limbs. Sums of
finished subtrees and the primes live in the manifest, so the certificate survives resume. The cost is +4.2 TB of
product output and a new largest product of 6.30 TB (76e9 x 711e9 limbs), pre-flighted on the run box (passed).
Tests: `test_cert.sh`.

**Pre-flight of the largest multiply (2026-11-10, LOG)**: the run's largest shape (2.84 TB x 2.84 TB → 5.69 TB), built
as the run builds the depth-2 power, passed independent checks (two primes against 3^e mod p, low limbs against
GMP, top bits against MPFR) on the run box. Time: 1.885 s/GB at 48 threads, 0.73 s/GB at 192. Every product
shape is now checked at startup. Two full-size bugs were fixed: TB-sized truncated values were loaded into RAM, and
product buffers could exceed RAM; a RAM budget enforced by the engine (`-XB`) now prevents the second. With the
budget's 80 threads per product (~2.4 s/GB), every depth's product still fits its window with ~2x slack, so the
estimate below stands.

**Updated estimate (one i8ge.48xlarge)** [E from 2^34–2^40 measurements]: chain 2.92 days in RAM x (1 + 8 disk
depths x 0.012–0.018) = **3.2–3.3 days, ≈ $185–190**. The rehearsal's 5.0 days came from the chain's disk adds
running on cores shared with spinning threads (and unaligned buffers); with the chain's pool on its own cores the
adds run at ~43 GB/s and forced-disk 2^38 / 2^40 cost +2.4% / +5.4% over RAM (LOG, 2026-11-09 afternoon). Disk
traffic 1.8 days, alongside. Disk plan (`model/diskplan.py`, `-U 40 -H 12000 -HK 5`): peak 72.8 TB at day 2.1 of
110 TB usable, with truncated disk powers (9.2 TB instead of 11.3); checkpoint live set ≤ 35 TB. Run steps in
RUNBOOK.md. Open for the owner: an off-box checkpoint copy to S3 by presigned URLs (measured: ~$65, stale by 0.5 min on
average, a reclaim then costs ~1.1 h on average and 1.9 h at worst, no measurable slowdown; the runbook recommends
none at AWS's <5%/month interruption rate for this type) and how the bit is checked independently.

## Estimates for the target

N = 114,817,814,715,809, truncated recursion. `model/estimate.py` with the measured inputs below.

**(a) One i8ge.48xlarge spot** (192 Graviton4 cores, 1.5 TB RAM, 16 x 7.5 TB NVMe, eu-north-1, $2.39/h):

| Term | Value | Basis |
|---|---|---|
| chain | 2.16 ns/step x 1.15e14 = **2.9 days** | [M] 2.03/2.05/2.07/2.07 ns/step at 2^34/36/37/38 on this box; [E] +0.013 ns per doubling to 2^46.7 |
| out-of-core depths 2–9 | 254 TB of product output [C] x 0.80 s/GB = **2.4 days** of disk (≈1.7 days with 3^K's transform cached on disk and the fix-up fused, [E]) | [M] 27.4 GB/s, 22 disk bytes per product byte at 2^32–2^34 limbs on this box |
| both at once | chain x 1.12 = **3.3 days** | [M] +12% on the chain with a multiply running alongside |
| peak RAM | depths >= 10 in RAM (~0.6 TB of products in flight, [C]) + multiply buffers (~0.4–0.8 TB at 96–192 threads) | [M] 412 GB RSS at 2^38 |
| peak disk | ~49 TB of transforms for the largest product, + the live numbers (≤ 6 TB) | [C] `oocbench -plan` at 340e9 x 710e9 limbs |

**Wall clock ≈ 3.3 days, ≈ $190** if the disk products run alongside the chain (they fit their windows: depth 2's
products take ~1–1.5 h of disk against a ~17 h window, depth 9's ~2.4 min against ~8 min). Run back to back:
5.3 days, ≈ $300. Measured: everything up to 2^38 steps in RAM and products up to 2^34-limb operands from disk;
extrapolated: the remaining 8.7 doublings of the chain, and the disk sum from the simulator's product list.
Still to build for the real run: wiring `ooc_mul` into the engine for depths <= 9 (with numbers held on disk),
checkpoints, and the I/O reductions; and the chain can still shrink (deferred adds, OPT §3).

**(b) Cheapest multi-machine setup that holds it in RAM**: the in-RAM schedule needs about 40–60 TB with the deep
products serialized (`model/mem.py`: 42 TB summed over depths with truncation, plus one top product's four-step
store, ~33 TB, minus overlap). The cheapest RAM per dollar is x8g.48xlarge spot (3 TB, ~$2.2/h, 50 Gbps EFA):
**~20 nodes, ~$44/h**. The chain still runs on one node, so the wall clock stays ~3 days: **≈ $3K**, needing a
distributed (MPI over EFA) four-step multiply that does not exist yet and ~3,840 vCPU of spot quota (we have 192)
[E]. It is ~16x the cost of (a) for no speed-up. Not recommended. (A single u7in-32tb.224xlarge, 32 TB, on-demand
$361/h: ~$26K for 3 days, still too small without truncation and a chunked multiply.)
