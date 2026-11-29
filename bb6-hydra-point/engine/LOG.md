# ENGINE log

Dated history of the fast program for `H^N(x)`. Newest last. [M] measured (machine, size), [E] extrapolated (model
stated), [P] published. Machines: **whale** = Ryzen 5 3600XT (Zen 2, 6 cores, AVX2), shared and often loaded, so
used for correctness only after the first day; **m7a** = AWS m7a.32xlarge spot, AMD EPYC 9R14 (Zen 4, 128 cores,
16 CCDs of 8 cores, 32 MB L3 each), 493 GB RAM, eu-north-1.

## 2026-11-08

### Setup
- FLINT 3.4.0 built from the release tarball (`deps/`, not in git): `./configure --prefix=$PWD/../../flint
  --disable-static CFLAGS="-O3 -march=native"`, then `make`, `make install`. On the box the same, after
  `apt-get install build-essential m4 libgmp-dev libmpfr-dev` (MPFR is required by configure). Box bootstrap:
  `../../aws/bootstrap-hydra.sh` (relative to the discoveries repo root), launched with
  `BOX=run BOX_TYPES="r7a.32xlarge m7a.32xlarge" BOX_DISK_GB=100 BOX_BOOT=bootstrap-hydra.sh ./box.sh up`
  (env overrides added to `box.sh` for this lane).
- `ref/hydra_ref.c` = `naive/hydra_naive.c` verbatim plus a byte export (env `REF_OUT`). `test.sh` compares
  sha256 of the engine output with it at 17 sizes (1 ... 25,000,001 steps, powers of two and odd sizes) under
  several configurations, plus the truncated mode against the reference value mod 2^(64L).

### FLINT vs GMP multiply [M]
`bench/mulbench.c`, balanced n x n limbs, 1 thread. whale: fft_small 2.2–2.8x faster than GMP `mpn_mul` from
2^16 limbs up (2^22: 0.73 s vs 2.02 s, 87 ns per output limb). m7a: the same per core (2^24: 3.33 s vs 8.32 s,
99 ns per output limb); Zen 4 is no faster per core than whale here because fft_small uses AVX2 only.
`bench/mulbench2.c` (1.585K x 1.585K limbs, the shape of the second product of each node) vs threads, m7a:
fft_small scales to 7–8x with 8 threads at >= 2^14 limbs, but gives nothing below ~3000 limbs. It never uses more
than 8 threads per product (one per prime).

### v1: limb-aligned recursion (`hydra_v1.c`)
- Every step count above the leaf is a multiple of 64, so the split `x = [r | q]` is a pointer, not a shift.
  `A(x,K) = q 3^(64K) + B(r,K)`, `B(r,K) = A(A(r,K1),K-K1)`. Leaf = 64 steps on a 128-bit value with a 16-bit
  table (`x = (x >> 16) 3^16 + T[x mod 2^16]`). `N mod 64` single steps first.
- Depths with K >= PARK hand the product to that depth's worker thread (one node per depth is in flight at any
  time) while the main thread recurses.
- Result: 170/170 bit-exact. whale 1 thread: 2^27 in 4.34 s (naive 7.8 s). m7a: 2^30 in 34.6 s on 1 thread,
  15.9 s with PARK 16384, 9.8 s with PARK 1024 (naive on whale: 85.6 s).
- Profile (m7a, 2^30, 1 thread): every depth costs about the same (1.2–2 s), i.e. ~1.2–1.9 ns/step per depth,
  plus ~2.9 s computing powers of 3 serially at the start.

### Size simulator (`model/sim.py`)
Walks the recursion with exact-enough sizes (memoized). At the target N = 114,817,814,715,809: 42 depths; every
depth from 4 down does ~5.16e12 limbs (41 TB) of product output; 1609 TB in total (112 output limbs per limb of
steps). Truncation (only the low m-j+2 bits after step j) gives 1585 TB: about −1.5%. Products over 1e10 limbs
(80 GB operands) are at depths 2–8 only: 236 TB (195 TB for depths 2–7). [C]

### v2 (`hydra.c`)
Changes, in order:
1. Cached transform of each 3^(64K) (`fftp/hp_mul.c`: a private copy of FLINT's `fft_small/mpn_mul.c` plus
   `hp_precomp_init` / `hp_mul_precomp`, scale folded into the stored points). `bench/precompbench.c`, whale,
   bit-exact at 2^9–2^20: 1.36–1.57x on the 1.585K x 1.585K product; 3.3–3.9x on the K x 1.585K product,
   because FLINT's default profile choice is poor for that unbalanced shape (25969 x 16384 limbs took 4.45 ms vs
   2.02 ms for the larger 25969 x 25969). Below K = 512 limbs the precomputed path is slower (it forces an FFT
   where FLINT uses Toom): PREK = 512.
2. Powers and transforms built bottom-up by a background thread; the main thread only waits if it gets ahead.
3. Only (depth, K) slots that ever see q != 0 get a power (a memoized walk of input sizes). Depths 0 and 1
   never do (the number is shorter than K there), and their powers were the largest.
4. Workers at all depths from K = 32 limbs; depths below 2^16 limbs spin instead of sleeping; workers pinned,
   deepest next to the main thread (cpu 0); fft threads only for K >= 8192; adds over 2^16 limbs split over the
   FLINT pool; FFT scratch released after products of >= 2^22 limbs (FLINT keeps it per thread otherwise);
   per-depth timers only at K >= 256 (rdtsc was ~29% of the main thread's samples).
- Results [M, m7a, 128 threads, bit-exact]: 2^30 in 3.0 s, 2^32 in 12.6 s (6.7 GB peak RSS), 2^34 in 52.5 s
  (26.8 GB). 1 thread: 2^30 in 25.0 s. Before change 3, 2^32 took 21.3 s and 24 GB, and 2^36 reached 230 GB RSS.
- The main thread is the critical path: user+sys time = wall time. At 2^34, adds on the main thread take 19 s of
  52.5 s (they pull the product from a worker on another CCD at ~3 GB/s), waits for the mid-depth workers
  (K = 256–1024) 7 s, the rest is leaves and inline small products.
- Pinning, parallel adds and per-depth fft threads each changed 2^32 by under 3%.
- Dead end: perf with hardware events gives no samples on this VM; `-e cpu-clock` works.

### Notes
- whale load reached 37–108 from other work; whale timings after 19:20 local are not used.
- Spinning threads must not spin forever on a shared machine: waits now spin ~4096 pauses, yield ~2000 times,
  then nap on a futex with a 100 us timeout.

### v1 -> v2 ablation (`bench/box_ablate.sh`) [M, m7a, 2^30, 128 threads, 3 runs each, spread about ±2%]
| configuration | seconds |
|---|---|
| v1, PARK 16384 (v1 default) | 15.9 |
| v1, PARK 1024 (v1 best) | 9.9–10.1 |
| v2, all on | 2.99–3.03 |
| v2 without cached 3^k transforms (`-k 1e12`) | 3.18 |
| v2 without background power thread (`-B`) | 3.97 |
| v2 building every power, not only used ones (`-N`) | 4.70 |
| v2 with sleeping instead of spinning workers (`-s 0`) | 3.15 |
| v2 without pinning (`-P`) | 3.79 |
| v2 with FFT threads at every depth (`-W 0`) | 4.16 |
| v2 without parallel big adds (`-A 1e12`) | 3.03 |
| v2 with timers at every depth (`-V`) | 3.06 |
| v2 with workers only from K = 16384 (`-p 16384`) | 13.6 |
| v2 with all of the above off | 15.9 (= v1 default) |

Verdict: the main factor is taking products off the main thread at every depth down to K = 32 limbs, which needs
cheap hand-offs. The other changes matter 5–57% each when removed alone. They interact (once the chain is short,
power precomputation and FLINT thread-pool overheads show), so the numbers don't add up. Parallel adds do nothing
at 2^30.

### Split products (`-S lo hi`: 2x2 split of q and 3^K over the worker + 3 helpers in one CCX) [M, m7a]
2^30: 3.00 → 2.86 s with `-S 256 1024`, others within ±3%. 2^32: 12.5 → 11.9 s. A small gain; LOWLEVEL's
prime-split team product (`lowlevel/pmul/hp_team.c`) is the better way to get threads into the mid-depth products.

### Memory (`model/mem.py`) [C]
Per depth at the target, the largest node's buffers: at depth 2, q 2.7 TB x 3^K 5.7 TB → product 8.4 TB
(untruncated); with truncation the largest product is at depth 3: 2.84 x 2.84 TB → 5.7 TB. Summing every depth's
largest buffers (products, held first-child outputs, powers): 51 TB untruncated, 42 TB truncated. With products in
flight at every depth at once, FLINT scratch (7.5x) would add 117–148 TB. So a 1.5 TB box keeps depths >= 10 in
RAM (their scratch sums to ~0.6 TB) and does depths 2–9 out of core.

### Out-of-core multiply (`ooc/ooc.c`, `ooc/oocbench.c`)
Four-step NTT on fft_small's primes and its `sd_fft_trunc` / `sd_ifft_trunc` kernels, `to_ffts` / `from_ffts`
conversions (from `fftp/hp_mul.c`). Coefficient n = m + r C; pass 1 column transforms truncated to the R_out rows
the product needs, then the twist by e(bitrev(i)/2^(l1+l2))^m; pass 2 row transforms, pointwise, inverse rows;
pass 3 untwist, inverse columns, CRT per run of M3 coefficients straight into Z, overhangs kept in RAM and added
by a streaming fix-up. Tile store: tile (g, j) = G rows x M columns x np primes, so all disk I/O is whole tiles.
Objects in RAM or in files striped over several directories (one per drive), pread/pwrite, optional O_DIRECT.
- Bit-exact against `flint_mpn_mul` [M whale] at 20000^2, 100000 x 60000, 300001 x 170000, 1048576 x 1662000,
  2^24 x 2^24, 2^24 x 26591232 limbs (RAM store), and 2^24 x 26591232 and 1000003 x 700001 with files and O_DIRECT.
- First version: compute about 4.7x FLINT's in-RAM multiply; the transposes and the strided twist were half of
  it. Batching 8 rows in the conversions and running the twist with m outer and a running factor per slot cut
  pass 1 from 1.49 to 0.75 s at 2^24 (4 threads). Pass 3 still does a strided gather. Whale timings from this point
  are noisy (load 20–40 from other work).
- I/O per product: 22x the output bytes in this version: pass-1 reads of A and B, then write/read/write/read of two
  transforms of e = 64 np / bits ≈ 2.7–2.9 times the output each, the output, and 2x the output for the fix-up.
  Planned: cache 3^K's transform on disk per depth (saves B's pass 1), fuse the fix-up and the following add into
  pass 3: ≈ 16x. Packing residues into 7 bytes: ≈ 14x.

### Hardware session 1: i7ie.24xlarge (half of i7ie.48xlarge: 48 cores / 96 threads, 768 GB, 8 x 7.5 TB NVMe)
The 192-vCPU spot quota in eu-north-1 was partly used by another lane's 32-vCPU box, so the 48xlarge types did not
fit; the 24xlarge halves have half the drives and cores, and the drive numbers scale per drive. `bench/hw_bench.sh`.
- Results [M, i7ie.24xlarge, 96 threads, v2]: test 70/70; 2^32 13.2 s, 2^34 54.3 s, 2^36 246.7 s (96.8 GB), 1 thread
  2^32 110.4 s. fio (8 drives): write 12.7, read 25.5, randread 256 KB 24.8, randwrite 12.7, randrw 512 KB 12.3 + 12.3
  GB/s. FLINT 1 thread 2^24: 82 ns per output limb (Zen 4: 99).
- Out of core [M]: bit-exact with O_DIRECT files at 2^28 x 2^28; 2^30^2 27 s, 2^32^2 109 s, 2^32 x 6.8e9 143 s,
  2^33^2 217 s, all ≈ 13.9 GB/s, 22x output bytes. Pass 1 runs at the drives' write limit (12.6 GB/s); the
  single-threaded fix-up took a quarter of the time at 2^30 (now parallel).
- 2^32 operands first gave "no plan": no FLINT CRT profile has few enough bits per coefficient. Added 8-prime
  profiles of 152, 160, 168, 172 and 176 bits to `fftp/hp_mul.c` (each checked against flint_mpn_mul with
  `oocbench -bits B`). The target's largest product (340e9 x 710e9 limbs) plans as np 8, 176 bits, l1 17, l2 22,
  49 TB of transforms.
- 2^36 with -v: the main thread waits on depths 2–3 (the 2 GB products share the 96-thread pool) and on K =
  256–1024, and spends ~80 s in adds. The adds were serial all along: the main thread runs with 0 FLINT workers, so
  `flint_request_threads` gave the parallel add no threads. Fixed (lift the worker count around the request).

### LOWLEVEL kernels integrated
`fftp/hp_team.c` (team product, bit-identical to hp_mul_precomp) and `fftp/ll_kern2.h` (bottom kernel, K <= 16),
copied from `lowlevel/` with a relative include. Teams at K = 512–8192 (`-T 6 -TL 512 -TH 8192`), bottom kernel
`-L 16`. Two bugs found on the way:
- **Oversubscription**: the old team check counted only the team itself and SMT siblings as cores; later workers
  ended up among spinning helpers and the unpinned power thread starved (i8ge.24xlarge 2^32: 213 s with teams vs
  10.5 s without). Now one thread per physical core (first SMT sibling), spinners = main + spinning workers + all
  helpers must fit in the cores minus 8 reserved (`-R`), teams shrink 6 → 2 and then drop from the largest K.
- **Lost wake-up in the team**: the leader bumped `gen` with a release store and read `sleeping` relaxed; the read
  can pass the store, so a helper going to sleep at that moment was never woken (seen as a stall on arm64, where
  the helper's futex wait had no timeout). Fixed with seq_cst + a fence, and a 1 ms timeout on the helper's wait.
- Dead time: twice a benchmark ran with a leftover engine process from an earlier script pinned to the same cores
  (once after `pkill -f` killed the ssh session instead of the script, once when a background waiter started a
  second copy). Those numbers were thrown away. Benchmarks must check `pgrep -x hydra` first; never `pkill -f` a
  pattern that appears in the ssh command itself.

### Hardware session 2: i8ge.24xlarge (96 Graviton4 cores, 768 GB, 8 NVMe), v3 [M]
272/272 bit-exact on arm64 (FLINT's NEON path). Clean runs: 2^30 2.10 s with teams, 2.47 s without, 2.14 s with
teams of 8; 2^32 8.54 s with teams, 9.93 s without. Per core, the Graviton box beats m7a (128 Zen 4 cores, 2^32
12.6 s) and i7ie.24xl (13.2 s).

### Hardware session 3: i8ge.48xlarge (192 Graviton4 cores in 2 sockets, 1.5 TB, 16 x 7.5 TB NVMe), v3 [M]
- 272/272 bit-exact.
- fio, 16 drives, O_DIRECT: write 25.3, read 50.8, randrw 512 KB 25.1 + 25.1, randrw 4 MB for 120 s 24.3 + 24.3 GB/s.
  Linear in the drive count; no box-level cap.
- Engine, 192 threads: 2^34 34.9 s (no teams 42.1), 2^36 141.1 s (no teams 170.8, 107 GB), 2^37 284.5 s (202 GB),
  2^38 570.3 s (412 GB, H^(2^38)(10) mod 4 = 3). ns/step 2.03, 2.05, 2.07, 2.07. Main thread at 2^36: user 109 s,
  sys 29 s (spin-wait naps).
- Out of core, 16 drives: 2^27 x (2^27+1) checked, 2.7 s; 2^32^2 52.0 s (29.1 GB/s); 2^33^2 109.9 s; 2^34^2 (256 GB
  product, 1.65 TB of transforms) 221.1 s (27.4 GB/s). 96 threads: 2^32^2 58.5 s, so it is disk-bound.
- Together: hydra 2^36 141.1 → 158.8 s, multiply 2^33^2 111.8 → 121.3 s.
- FLINT 1 thread, 2^24: 101 ns per output limb.

### Estimate (`model/estimate.py`, README "Estimates") [E from the measurements above]
One i8ge.48xlarge: chain 2.16 ns/step → 2.9 days; depths 2–9 out of core, 254 TB of product output → 2.4 days of
disk (1.7 with planned I/O cuts); overlapped with the measured +12% → 3.3 days, ≈ $190 spot; back to back 5.3 days,
≈ $300. Multi-machine in RAM: chain-bound too, ≈ 20 x x8g.48xlarge for ~3 days, ≈ $3K. AWS spent by this lane:
≈ $7 (m7a 1.8 h, i7ie.24xl 1.1 h, i8ge.24xl 0.9 h, i8ge.48xl 1.15 h).

### Not done yet
- `ooc_mul` is a standalone multiply; the engine does not yet call it for depths <= 9 or keep numbers on disk.
- Caching 3^K's transform on disk, fusing the fix-up and the following add into pass 3, packing residues: the
  model's f = 22 → ~16.
- Checkpoints (spot boxes get reclaimed; a 3-day run needs them).
- The chain: deferred adds (OPT §3) and a faster pass 3 in the multiply.

## 2026-11-09: run-readiness

### Disk level of the recursion (`dlevel.c`, `-D dirs -M RAMK`)
Depths whose K exceeds RAMK limbs are disk depths. Their numbers ("dnums") are write-once striped files named by
node path (`n<path>` node output, `b<path>` RAM-subtree output, `t<path>` product, `p<K>`/`s<K>` powers). A disk node
runs its product with `ooc_mul` on its own thread while the subtree runs; the add and loads are streamed in
parallel; the deepest disk node's B() runs entirely in RAM through the in-RAM engine. Disk powers come from disk
squaring of the half power (x 3^64 for odd K, streamed). Disk products under 2^20 output limbs go through RAM
(`-Z`).
Bugs found on the way, all fixed:
- Unaligned O_DIRECT writes from parallel threads raced on shared 4 KB pages (read-modify-write). Earlier
  checked runs had passed by luck; the new residue check caught it at once. Fix: striped page locks around the RMW.
- `ooc_mul`'s temporary stores were opened by fixed names and then unlinked; two products running concurrently at
  different disk depths could open (and truncate) the same inode. Fix: unique names, O_EXCL.
- Tiny products (truncation makes some disk products a few limbs long) underflowed the depth split in `plan_init`
  and asked FLINT for a 2^64-8 transform depth. Fix: pad L to at least 16.
`test_disk.sh` (forced spill at RAMK 1024..16384 limbs, 4 configurations incl. truncated mode and forced
out-of-core products, 5 sizes up to 25,000,001 steps, leak check): 30/30 [M i8ge.6xlarge, 2 NVMe drives].
Dead time: twice two copies of a test ran on the same drives (a leftover background run); `pkill -f` patterns kept
matching the ssh command itself. Tests now take a lock (`flock /tmp/hydra-disk-test.lock`).

### Error detection
- `fftp/resid.h`: residues mod a random 61-bit prime (Miller-Rabin; `-Q seed`, `-Q 1` turns checks off), Horner
  over 4-limb blocks with one 128-bit reduction each.
- Out-of-core products: residues of A and B as read in pass 1, of the output from pass 3's buffers plus the
  overhangs; `ra rb = rz` or the run stops (exit 3). Every dnum records its residue when written; every full
  read (add inputs, RAM loads, a node's input as consumed by its subtree and product) is compared with it.
- RAM products of at least 2^14 output limbs (`-K`) are checked in their worker, off the main thread
  (3^K's residue cached per power slot).
- Fault injection: `OOC_FAULT=1` (one flipped bit in pass 3) and `HYDRA_FAULT=depth` (one flipped bit in a RAM
  worker product) are both caught.
- Cost [M whale, noisy]: 2^27 2.23 s without checks, 2.44 s with (493 products checked).

### Checkpoints (`-C`, resume `-r`, log `-G file`)
Every live disk number goes through a manifest (keys A/B/T/P/X + node path); each change fdatasyncs the files and
atomically rewrites `DIRS[0]/manifest` with the run parameters, every entry's size and residue, and a running
FNV hash chain over all manifest states (logged with `-G`). Resume replays the deterministic recursion and skips
every node whose output, product or subtree output is in the manifest; only the RAM subtree and the products in
flight are redone. Test [M whale]: SIGKILL after 8 s (71 checkpoints, 11 live entries), resume → reference sha256,
no files left.
Off-box copy (`bench/ckpt_store.py`): independent objects of <= 4 GiB from a fixed pool plus two manifest slots
(sha256 per object), stores `dir:`, `s3://` (aws CLI) or `urls:` (presigned PUT/GET URLs, curl). Test [M whale, dir
store]: engine killed at 25 s, both "drives" wiped, `pull` (every sha256 checked), resume → reference sha256.
S3 from the box is blocked: the account guardrail `ExocortexGuardrails` / `NoTemporaryCredentials` denies every
action by temporary credentials (federation tokens, instance roles); I can't create IAM users or roles. The
bucket `bbch-hydra-ckpt-ACCOUNT` (eu-north-1, SSE-S3, public access blocked) exists and is empty. Owner to
choose: a bucket-only IAM user key on the box, or presigned URLs made on whale (the `urls:` store).

### I/O cuts (`ooc/ooc.c`)
- Fix-up: was a full read and rewrite of the product (2x its bytes); now each run's overhang is added with a small
  read-modify-write at the run boundary (page-locked, parallel; rare long carries afterwards). At the target's run
  length (8192 coefficients, 180 KB) that is ~4% of the product's bytes. Measured disk bytes per product byte:
  22.6 → 20.6.
- Cached transform of 3^K (`ooc_bhat_*`): made once per disk power for an_max = 1.585K + 8, reused by every
  untruncated product at that depth (disk budget `-H GB`). 20.6 → 18.3–18.7 disk bytes per product byte in
  `oocbench`; in the engine at 2^24 with 6 disk depths, 4.3 → 3.1 GB moved. Bit-exact including an_max > an.

### Step 1 proof at scale [M i8ge.6xlarge: 24 Graviton4 cores, 192 GB, 2 NVMe] (`bench/eq_test.sh`)
| size | in RAM | forced disk | disk depths / products / bytes moved | full-output sha256 |
|---|---|---|---|---|
| 2^34 | 79 s | 893 s (RAMK 2^22) | 6 / 56 / 371 GB | equal (07d89812...) |
| 2^36 | 401 s | 3318 s (RAMK 2^24) | 6 / 56 / 1.44 TB | equal (8ede2668...) |
The disk runs are slow on this box (2 drives, and each disk product then started 24 OpenMP threads on top of the
engine's spinners: load ~40 on 24 cores). Now: threads per disk product default to cores/4 (`-O`).

### More fixes and limits
- Disk budget (`-U TB`; first written as `-S`, which the older split option shadowed, renamed 2026-11-09): a disk product reserves its transform stores before it starts and waits while others
  hold the budget. At the target, products in flight at all disk depths would need ~90 TB of stores on top of
  ~42 TB of live numbers; the big products have windows of hours, so they can queue.
- Memory-aware multiply shape (engine default, `-X GB` per thread, 4 GB): tiles of 4 x 1024 coefficients
  (256 KB at 8 primes), split C = 128 R so pass 1 and pass 2 blocks are equal, pass-3 width capped. First version
  picked a pass-3 width of 3072 columns that does not divide C, so the last columns were never computed; the
  residue check caught it in `oocbench -mem 0.05`. Fixed (power of two) and asserted. The target's largest
  product plans as l1 16, l2 23, 4 GB per thread.
- Error checks after the Montgomery rewrite [M]: i8ge.6xlarge 2^34 72.0 s off vs 72.3/72.6 s on; i8ge.48xlarge 2^38
  574.9 s off vs 575.7 s on (1,048,535 RAM products checked): +0.15%.
- **Disk mode ran on one core.** Threads started by the main thread inherit its pinning to cpu 0: every disk
  product's thread and its 48 OpenMP threads, and OpenMP's pool for the streamed adds and loads. Found when a
  2^38 forced-disk run on the i8ge.48xlarge sat at 1.8 cores (gdb: main yielding in A() with 0 cpu ticks in 10 s,
  starved by 49 threads on its own cpu). The 2^34/2^36 disk timings on the dev box above (893 s, 3318 s) are
  therefore pessimistic; the results were still right. Fix: create OpenMP's pool before pinning, and give
  product threads every cpu but the main thread's. The 2^24 test's disk products went from 28.9 to 11.4 s.

### Step 4 measured at scale [M i8ge.48xlarge, 16 NVMe, O_DIRECT, 2^33 x 2^33 limbs, 137 GB product]
| version | seconds | disk bytes / product byte |
|---|---|---|
| before (full read+rewrite fix-up) | 109.9 | 22.0 |
| boundary-RMW fix-up | 98.9 | 20.0 |
| + cached 3^K transform (per product; built once in 48.9 s) | 80.3 | ~17 (pass 1 of B gone) |
i.e. 0.80 → 0.585 s per GB of product for repeated products at one depth.

### Step 5: dress rehearsal [M i8ge.48xlarge, `bench/rehearsal.sh`, results/i8ge.48xlarge-rehearsal.txt]
- test.sh 64/64, test_disk.sh 12/12 on the box.
- 2^38: in RAM 574–630 s (checks on and off vary by ±5% run to run); forced disk, RAMK 2^28, 4 disk depths,
  10 disk products, 2.6 TB moved: 670 s (678 s on a rerun); full 20 GB output identical (415a3a25...).
- 2^40, beyond what fits in RAM: run 1 RAMK 2^30 (4 disk depths) with checkpoints, killed with SIGKILL at 1500 s
  (28 checkpoints), resumed from checkpoint 28 (6 live entries): 1530 s more, 736 GB peak RSS. Run 2 RAMK 2^29
  (5 disk depths, 25 disk products, 16.8 TB moved, 4,194,237 RAM products checked), no kill: 2952 s, 535 GB.
  **Both give H^(2^40)(10) with 643,173,071,360 bits, sha256 fd433b6f4370b632...; mod 4 = 1.**
- Overhead of disk mode over the in-RAM chain (extrapolated 2.09 ns/step): 2^38 1.17x (2 product depths),
  2^40 1.28x (3), dev box 2^34 1.36x (4, 72 → 98 s after the pinning fix): ~0.09 per depth with disk products.
  The largest part is the disk adds, which run on the main thread: 463 s of 2952 s at 2^40, at only ~3 GB/s.
  Not the extending-write serialisation I suspected: preallocating the files changed nothing on the dev box
  (adds 11.4–12.0 s either way, already near its 2 drives' limit). On 16 drives they presumably lose bandwidth to
  the concurrent products, which are off the critical path. Next fix: give the main thread's disk I/O priority
  (products pause between tiles while it runs), or fuse the add into the following consumer.

### Updated estimate (`model/estimate.py` + the measured overhead) [E]
Chain in RAM 2.16 ns/step x 1.15e14 = 2.92 days; disk mode adds ~0.09 per disk depth with products, 8 of them at
the target: x1.72 → **5.0 days, ≈ $290** as measured today; with the adds at drive speed (~0.03 per depth, not yet
built) x1.24 → **3.6 days, ≈ $210**. Disk traffic (254 TB of product output x ~17 bytes per byte at 27.4 GB/s)
is 1.8 days and runs alongside. AWS spent in this phase ≈ $9.5 (i8ge.48xlarge 3.7 h, i8ge.6xlarge ~2.5 h).

## 2026-11-09 (afternoon): the chain's disk adds

### What was slow [M i8ge.48xlarge]
- `-addbench` (the same streamed add, nothing else running): 19.4 GB/s moved, then 39–42 GB/s once its buffers
  were aligned. Inside the engine the adds ran at 3–5 GB/s.
- Throttling background products while the chain streams (`-I`, background objects pause before each I/O) changed
  nothing: 2^38 adds 63.0 s with, 64.1 s without (384 pauses).
- Phase timers: the time was in the add's own loop; perf: the add's threads were in 0.15% of samples, i.e.
  runnable but not running. With checks off the add ran at 20.7 GB/s; standalone residues scale fine (2.2 ns/limb
  per thread at 32 threads). Cause: the chain's OpenMP pool was unpinned and its threads kept landing on the cores
  where the depth workers and team helpers are pinned and spin (spin-waiting was ~21% of all samples).
- Also: the add's buffers were never 4 KB aligned (the earlier alignment edit had no assertion and did not apply),
  so every O_DIRECT access went through a bounce buffer allocated per call; and team helpers re-spun 2^16 pauses
  after every 1 ms futex backstop wake.
- Dead ends: XFS extending-write serialisation (preallocation changed nothing), drive contention (throttle changed
  nothing), smaller add teams (`-J 32` vs 192: same).

### Fix
The chain's pool (adds, loads, stores) and the disk product threads are restricted to the cores no spinner is
pinned to (144 of 192 on i8ge.48xlarge); per-thread aligned buffers in the add; per-thread bounce buffer in
`ooc_obj_rw`; helpers stay asleep after backstop wakes. 2^36 forced disk: adds 13.0 → 1.6 s, run 162 → 147 s
(141.6 s in RAM).

### Re-measured per-disk-depth slowdown [M i8ge.48xlarge, 192 threads]
| run | before | after | in RAM | disk depths with products | slowdown |
|---|---|---|---|---|---|
| 2^38, RAMK 2^28 | 670 s (adds 63 s) | 591 s (adds 6.4 s) | 577 s | 2 | 1.024 |
| 2^40, RAMK 2^29 | 2952 s (adds 463 s) | 2445 s (adds 44.7 s, 43.5 GB/s) | ~2320 s [E, 2.11 ns/step] | 3 | 1.054 |
Both bit-exact (2^38 full output equal to the RAM run; 2^40 sha256 fd433b6f... as in the two earlier runs).
So ~0.012–0.018 of the chain per disk depth with products (was ~0.09).

### Deferred add (OPT §1.4): not built
At 2^40 the adds are now 44.7 s of 2445 s (1.8%); at the target ~82 TB per depth at ~43 GB/s ≈ 2000 s per depth,
≈ 4.4 h over 8 depths (≈ 6% of the chain). Deferring the first child's sum (low limbs materialised for the
subtree, high limbs fused into the next product's pass 1 with one guard bit per coefficient, the carry folded in as
c·3^K) would remove about half of that: ~2–3% of the run, for multi-operand pass 1, guard-bit profiles, sums of
residues, and manifest entries that are lists of terms. Not worth the risk now; revisit if a later profile shows
the adds above ~5%.

### Updated estimate [E]
Chain in RAM 2.92 days x (1 + 8 x 0.012–0.018) = **3.2–3.3 days, ≈ $185–190** on one i8ge.48xlarge spot
(2.39 $/h); disk traffic 1.8 days alongside. AWS this afternoon ≈ $6.6 (i8ge.48xlarge 2.75 h); total ≈ $23.

## 2026-11-09 (evening): truncated disk powers, the full-size disk plan, runbook

### Truncated disk powers [M whale]
A disk power is stored mod 2^(64L) when every node that uses it is truncated (`mark()` records the low limbs each
power slot needs; `dplen_plan()` takes the maximum per K and passes it down the squaring chain). At the target only
depth 2's power qualifies: depths >= 3 are used in the full first half of a truncated parent. Disk powers 9.2 TB
instead of 11.3 TB. A use that needs more than the stored limbs stops the run (`disk power stored too short`).
Test: power 20638 → 13022 limbs, bit-exact; `test_disk.sh` 35/35 (now with a `-U` budget configuration).

### Integrity on resume, failure exits [M whale]
- Corrupting a checkpoint file was not caught: entries already replayed are memoised and never reread, and power
  operands read by products were only checked through ra·rb = rz. Now `-r` streams every manifest entry against its
  recorded residue before anything uses it (log: `resume verified <n> entries, <GB>, <bad>`; ≈ 15 min at the
  target's 35 TB peak), and products compare the power operand's read residue with the stored one.
  Test: 4 bytes flipped in an A entry → `INTEGRITY FAILURE: checkpoint entry Ar000 ...`, exit 3; `-r -drop Ar000`
  → reference sha256 d4c3db75fb746f16.
- Drive full: exit 4 with `DISK FULL` (posix_fallocate ENOSPC). Test in a 90 MB tmpfs (user namespace): exit 4
  after 2 entries, the drives copied to a larger tmpfs, `-r` → reference sha256. Drive I/O errors exit 5 (not
  testable here).
- Bug: the disk budget `-S TB` was shadowed by the older split option `-S lo hi` and never reachable; renamed `-U`.
  Test: `-U 0.00002` queues every product (58 s vs 37 s), bit-exact.
- `-H` caches transforms first come, and the shallowest (largest) depths come first; `-HK D` limits caching to
  depths >= D. `-HK 6` test: 4 built, 184 reused, bit-exact.
- `bench/devbox.sh` reformatted unmounted drives, so a reboot would have wiped the checkpoint, and mounted them in
  kernel order, which can change. Now: format only blank drives, label `hyd<i>`, mount by label. Test [M
  i8ge.6xlarge, ~10 min]: files written, reboot (device order changed), remount → files intact.

### Disk plan at full size [C] (`model/diskplan.py`, `results/diskplan.txt`)
Event simulation of disk depths 0–9 in execution order with the engine's sizes and the measured speeds.
- `-U 40`, cached transforms at depths 5–9: **peak 72.8 TB at day 2.1** (stores 38.5, held first-child outputs 9.5,
  powers 9.2, cached transforms 8.4, products 7.2) against 110 TB usable (99 TB with a 10% margin); the main thread
  waits ≤ 0.11 h for the budget. No budget: 101 TB. `-U 30`: same peak, waits 1.1 h.
- Checkpoint live set: peak 35.4 TB, average 22.5 TB; 369 TB written over the run (4.7 TB/h).
- Spot reclaim: Spot Advisor puts i8ge.48xlarge at <5% interruptions a month (us-east-1, us-west-2, eu-west-1;
  eu-north-1 not listed) → expected loss without an off-box copy ~0.2 h. A continuous S3 copy costs ~$60–85 of
  storage (S3 Standard $0.022/GB-month) and saves ~1–3 h per reclaim at pessimistic rates (1 per 3–10 days).
  On-demand is $23.89/h (10x spot). Recommendation in RUNBOOK.md: no off-box copy unless the owner wants the tail
  covered.

AWS this phase ≈ $0.1 (i8ge.6xlarge ~10 min).

## 2026-11-09 (night): the off-box copy, parallel and measured

### ckpt_store.py
- Push and pull ran one object at a time over one connection (~0.1 GB/s). At the target's 1.3 GB/s average upload
  the copy would have fallen a day or more behind. Now W worker processes each move one chunk (sha256 while
  streaming as before), and the two-slot manifest commit is unchanged.
  - Processes, not threads: one Python process with a thread pool tops out near 1.5 GB/s of GETs, because TLS
    reads hold the GIL (32 GET streams: 1.53 GB/s with threads, 3.19 GB/s with processes).
  - The workers persist for the whole push.
  - A failed round waits for its in-flight uploads before their objects can be reused.
- The urls.json file is re-read when its mtime changes, so it can be re-signed past the 7-day limit without a restart.
- Snapshot links: hard-linking every listed file kept deleted entries on the drives until the round ended. With
  rounds that upload multi-TB entries, the model put that at up to 22 TB on top of the 72.8 TB peak. Now only
  pieces still to upload are linked, each is unlinked once uploaded, and pieces already stored are reused even
  after the engine deletes them (model: < 0.1 TB held).
- After each commit, objects only the superseded checkpoint used are emptied with a 0-byte PUT (presigned URLs
  can't delete). The store then holds about one live set, not its high-water mark. Bucket versioning is off.
- Pool keys are spread over 16 prefixes (`obj/<i mod 16>/<i>`), the same mapping as `aws/presign_ckpt.py` and the
  s3:// store. The model needs 9,344 objects at most (live set plus the last committed one, 4 GiB chunks, 16 pieces
  per entry); presign 12,000.
- A piece reused across rounds must have the same name and size, and, if this push process saw it before, the same
  inode (a recomputed entry after `-drop` is uploaded again).
- New `bench/freecpus.sh`: the CPUs no hydra thread is pinned to, for `taskset`.
- Tests [M whale, dir: store]: engine killed during a back-to-back push, drives wiped, pull, resume → reference
  sha256 d4c3db75fb746f16 (all three versions of the code).

### S3 throughput [M i8ge.12xlarge, eu-north-1, presigned URLs, 4 GiB objects] (`bench/s3bench.py`)
48 vCPUs, 4 NVMe drives (fio: 12.6 GB/s read), 75 Gbit/s NIC.

| streams | PUT GB/s | GET→/dev/null GB/s | notes |
|---|---|---|---|
| 1 | 0.12 | 0.10 | the per-stream rate stays at 0.116 up and 0.100 down at every count below |
| 16 | 1.85 | 1.60 | ~1.1 cores per GB/s up, ~1.3–1.8 down |
| 32 | 3.70 | 3.19 | one prefix |
| 64 | 3.24 (stragglers at 0.05) | 5.08 | one prefix: the prefix limit |
| 64, 4 prefixes | 7.39 | 4.52 | |
| 96, 4 prefixes | 7.90 | 6.77 | near the NIC (63 Gbit/s) |
| 128, 4 prefixes | 4.40 (stragglers at 0.03) | 8.06; **5.75 into the drives** | 32 streams per prefix: throttled again |

A 96-stream run over 64 keys (two writers per key) got `503 SlowDown`. For an i8ge.48xlarge (300 Gbit/s NIC,
16 drives): uploads alongside the run at 64 streams ≈ 7 GB/s (~8 cores); a restore with nothing else running
should beat the 5.75 GB/s measured here, perhaps 12+ GB/s with 16 prefixes and 160+ streams [E, not measured].
The cost was the box (~2.3 h at $0.60/h, ~$1.4) plus requests (~$0.01); the test objects were deleted afterwards (bucket empty).

### Copy alongside the engine [M i8ge.12xlarge, 2^35 steps, -M 2^25, 4 drives, 48 threads] (`bench/copytest.sh`)
- Alone: 153.3, 153.2 s (a first run on fresh drives: 133.0 s).
- With push to S3 alongside (64 workers, on the CPUs freecpus.sh lists; old per-round workers): 155.9, 155.3 s,
  i.e. **+1.5% ± 0.2%**, with the copy averaging only 0.19 GB/s (26 GB in 137 s) on a box where the engine uses
  every core.
- With push's worker processes persistent for the whole push (they had been started fresh each round): 153.24,
  153.38 s, i.e. **no measurable slowdown** (24–28 GB uploaded per run). All outputs identical.
- Push crashed when the engine removed its manifest at the end of the run; it now waits.
- The results file on the box was lost at teardown (a zsh glob on the fetch); `results/copytest-i8ge.12xlarge.txt`
  is transcribed from the session output.
- Killed with -9 at 60% while pushing, push left to store the last checkpoint, every drive wiped, pull (7.1 GB),
  resume: **output identical** to the run alone and to the run with push (sha256 db71e726edb85027...).

### Full-size figures [C] (`model/diskplan.py`, now with the copy: rounds back to back, measured per-stream rate,
round overhead 3 s; `results/diskplan.txt`)
- 64 upload streams (7 GB/s), restore 5.75 GB/s: 378 TB uploaded (1.34 GB/s on average). **Staleness 0.5 min
  on average, 22 min at worst** (a round carrying a multi-TB entry). Restore 65 min on average, 103 min at
  worst.
- **Per reclaim: ~1.9 h on average, 3.0 h at worst.** That is staleness, plus the RAM subtree in progress
  (≤ 9 min), relaunch (30 min, estimated), the restore, and the 15 min verify. With a 12 GB/s restore: 1.3 h / 1.9 h.
- S3: ~$65 for the run (22.5 TB on average, 3.3 days, $0.022/GB-month; requests ~$1).
- Slowdown: none measurable with persistent workers (+1.5% with the old per-round workers) on a box with no spare
  cores. The copy's average at the target is 7x the test's (1.34 vs 0.19 GB/s): ~1.5 cores of the 144 the engine
  leaves unpinned and ~3% of the drives' bandwidth, so [E] < 1%.
- The previous figure (5 GB/s assumed, one stream in fact) was wrong. The tool as it was could not have kept up.

## 2026-11-10: pre-flight of the largest multiply, startup limits, RAM budget

### Startup check of every product shape (`dplan_check`, `-plan`) [C]
At startup (and every resume) the engine lists every disk product shape it will meet, from `mark()`'s size walk
(upper bounds). The list covers node products q x 3^K (truncated where the node is), cached-transform plans and
the squarings that build the disk powers. Each shape is checked by `ooc_plan_limits`:
- transform length 2^(l1+l2) against the 2-adic order of each prime;
- CRT headroom: log2 of the product of the primes, minus 2 bits, minus log2 of the shorter length, must be > 0
  (plus FLINT's exact bn bound);
- coefficient index x bits < 2^64, byte offsets < 2^63;
- sub-transform depth below FLINT's twiddle tables;
- per-thread buffers;
- transform stores against the free disk;
- the RAM budget (below).

Any failure stops the run with exit 2 before anything starts. At the target there are 70 shapes, all inside the
limits (`results/preflight-i8ge.48xlarge.txt`, on the run box with 117.7 TB free). The extremes:
- largest product: 355,433,458,474 x 355,433,458,476 limbs (2.84 TB x 2.84 TB → 5.69 TB): np 8, 176 bits,
  l1 15, l2 23, transform 2^38 against a 2-adic order of 41 for all 8 primes;
- CRT headroom 8.6 bits (least of all shapes), index 45.5 bits, stores 33.26 TB (not the 49 TB `oocbench -plan`
  gave for the untruncated 340e9 x 710e9 shape), overhang array 7.1 GB.

The shape occurs twice:
- at depth 3, the node product at chain day ~2.1;
- as the squaring that builds the depth-2 power (3^(64 K2) mod 2^(64 L)), which the power thread does in the
  first hours of the run. So a failure there would have cost hours, not 1.6 days.

The untruncated depth-2 product (8.4 TB) cannot occur. Every depth-2 node with a product lies in the root's second
half, which is truncated to 1 limb, and the depth-2 node at N/2 gets bl = K2 + 2. The reset rule
(bl + 8 >= n + K log2 1.5 + 2) is not met there (n ≈ 1.17 K2), so its product is 76e9 x 448e9 limbs (4.20 TB).
The engine's walk and the simulator agree on every depth's largest product (4.20, 5.69, 2.84, 1.42 ... TB).

### Bugs the full size would have hit [found by reading the paths the pre-flight takes]
- **Truncated outputs loaded into RAM.** For the residue of a truncated sum or product, the engine loaded the
  whole truncated value: `malloc(n * 8)` then `dload`, in `dadd`, `dmul` and `dpow3`. At depths 2–3 that is
  3.59 TB on a 1.5 TB box, first at the depth-2 power build in the first hours. Now streamed (`dresid`). Tests:
  `test_disk.sh` 40/40, `test.sh` 16/16.
- **Product buffers above RAM.** Every product thread holds up to -X (4.3 GB) of buffers. Pass 3 sizes its
  blocks to it and pass 2 holds G rows of both operands, so with 48 threads a product holds about 206 GB. One
  product can be in flight at each of the 8 disk depths, plus a power build: 1.85 TB worst case against 1.5 TB of
  RAM. The model has up to 7 at once. Fixed below.
- `x 3^64` (odd K powers) streamed sequentially at 1.1 GB/s: 54 min for the 3.59 TB depth-2 power. It is now
  chunk-parallel, with the 2-limb carries added in order afterwards, and the stored value is re-read against
  res(s) res(3^64). Multi-chunk test (pretest K = 4194305): passed.

### RAM budget, enforced by the engine (`-XB GB`, default 40% of RAM: 608 GB on the run box)
- Each product uses -O threads, at the per-thread buffer size that needs the least RAM at that count (-X halved
  down to 0.5 GB; smaller blocks mean a larger overhang array, so there is a minimum).
- `dplan_check` adds up the largest need at each disk depth plus the largest power build. If that is over the
  budget, it lowers -O (binary search) until it fits; below 4 threads it refuses to start (exit 2).
- At run time a product that would take the total past the budget waits (it cannot happen while one product per
  depth runs); the -v summary prints the peak held and the waits.
- The -O default is now half the cores (96 on the run box), since speed follows threads (below). On the run box
  the check settles at **75 threads per product, 0.5–1.1 GB each, 602 GB if all 9 run at once**.
- Tests [M whale, 25,000,001 steps, forced disk]:
  - `-XB 2.5` lowers -O 6 → 5 (2.1 GB worst case), peak held 1.8 GB, bit-exact;
  - `-XB 1` refuses at startup (exit 2);
  - a budget cut to a third after the check (test hook `HYDRA_RAMTEST=3`): peak held 0.6 of 0.8 GB, 67 waits, bit-exact;
  - `test_disk.sh` now includes `-O 6 -XB 2.5`: 40/40.

### Pre-flight at full size [M i8ge.48xlarge, 16 NVMe, `bench/preflight.sh`, `-pretest`]
The depth-2 power, built as the run builds it:
- 3^(64·1,751,980,815) in RAM;
- disk squarings at K = 3.5e9, 7.0e9, 14e9, 28e9, 56e9, 112e9 and 224e9, with x 3^64 for odd K;
- last, the largest shape: h^2 with h = 3^(64·224,253,544,366), 355,433,458,474 limbs, truncated to L = 448,507,088,735.

The intermediate squarings ran with 192 threads, the last with the engine's then-default 48. O_DIRECT, 16 drives,
4 MB stripes, -U 40, run prime p1. Checks of the last square, independent of the multiply's own check (`results/preflight-i8ge.48xlarge-pretest.txt`):
- h mod p1 equals the stored residue and 3^eh mod p1 computed directly; h mod p2 = 3^eh mod p2, where p2 is a second random 61-bit prime;
- Z mod p1 and Z mod p2 = 3^(2eh) mod p;
- the low 1024 limbs of Z = 3^(2eh) mod 2^65536 (GMP powm);
- the top 256 bits of h and of Z equal those of 3^e (MPFR, 512 bits);
- the final truncated power's low 1024 limbs = 3^(64K) mod 2^65536, and its residue re-reads the same.

**All passed.** Figures:
- last square: **10,718 s (2.98 h), 1.885 s per GB of product**.
  - pass 1 took ~100 min at 5.3–5.7 GB/s written;
  - pass 2 ~50 min at 10 + 10 GB/s;
  - pass 3 ~28 min.
  - The CPU was 75% idle: each thread waits on its own synchronous I/O, so it is not disk-bound.
- the 192-thread squarings ran at 0.70–0.735 s/GB (0.71, 1.42 and 2.84 TB products).
- 8 products, 222.2 TB moved for 11.33 TB of output: **19.6 disk bytes per product byte**.
- peak disk 46.89 TB (stores 33.26 TB plus operands and powers); peak RSS 955 GB with 192 threads, 247–354 GB at 48.
- The whole build took 5.7 h, of which ~54 min was the old sequential x 3^64 on the 3.59 TB power.
- The model figure (0.58 s/GB → 55 min, 49 TB) assumed the 2^34 rate at 192 threads and the untruncated shape.

### Speed against threads and buffer size [M i8ge.48xlarge, 2^34 x 2^34 = 256 GB product, `bench/threadmem.sh`]
| per-thread buffers x threads | RAM per product | time | s/GB | GB/s moved |
|---|---|---|---|---|
| 4.29 GB x 48 | ~206 GB | 425.8 s | 1.66 | 12.9 |
| 1.07 GB x 48 | ~51 GB | 727.7 s | 2.84 | 7.6 |
| 0.54 GB x 48 | | ~708 s | 2.77 | 7.8 |
| 1.07 GB x 96 | ~103 GB | 473.7 s | 1.85 | 11.6 |
| 4.29 GB x 192 | ~824 GB | 186.5 s | 0.73 | 29.5 |

Threads matter more than buffers: 96 small-buffer threads get 90% of the speed of 48 large ones in half the RAM.
At the run box's 75 threads x ~1 GB, interpolated: ~2.1 s/GB at 2^34, i.e. **~2.4 s/GB at the largest shape**
(scaled by the measured 1.885/1.66) [E].

### Windows [C] (`model/windows.py`)
The simulator's products, each alone at s s/GB, share the drives as a fluid (40 GB/s total, 19.6 bytes per output
byte). A product that ends after its node's chain time makes the main thread wait.

At s = 2.4 (the run box's 75 threads):
| depth | products | largest alone h | longest in flight h | shortest window h | min slack h |
|---|---|---|---|---|---|
| 2 | 2 | 2.80 | 3.10 | 19.63 | 16.53 |
| 3 | 6 | 3.79 | 3.89 | 9.82 | 5.93 |
| 4 | 14 | 1.90 | 1.91 | 4.91 | 3.00 |
| 5 | 30 | 0.95 | 1.01 | 2.45 | 1.44 |
| 6 | 62 | 0.47 | 0.53 | 1.23 | 0.70 |
| 7 | 126 | 0.24 | 0.28 | 0.61 | 0.33 |
| 8 | 254 | 0.12 | 0.15 | 0.31 | 0.15 |
| 9 | 510 | 0.06 | 0.08 | 0.15 | 0.07 |

- Every depth fits with about 2x slack, and the main thread never waits: the run stays chain-bound at 3.27 days.
- Every depth still fits at s = 3.2 (the 48-thread small-buffer rate) and at s = 6.
- At s = 8 depth 3 misses by 2.8 h, depths 4–9 miss by 1–20%, and the run grows by 21 h to 4.16 days. The
  threshold is ~6 s/GB, i.e. 2.5x the expected rate.
- Products now last longer, so the transform stores are held longer. With -U 40 the queue would make the main
  thread wait up to 1.3 h. **The runbook now uses -U 60: peak disk 85.9 TB (99 TB with the margin), no waits.**
- If more speed is wanted: async (write-behind) I/O per thread would let few threads keep many I/Os in flight.
  Speed would then no longer depend on threads, and both product time and RAM would drop. Not needed for the
  windows.

### On the run box after the pre-flight
- Startup check with the final binary and the run's options (`results/plan-i8ge.48xlarge.txt`):
  - 70 shapes, 0 outside the limits, largest store 33.26 TB of 117.7 TB free;
  - RAM budget 638 GB (40% of 1.6 TB) → **80 threads per product, 634 GB worst case**;
  - the check takes 89 s.
- Restore rate (`bench/restoretest.sh`, `results/restore-i8ge.48xlarge.txt`, presigned URLs, 16 key prefixes):
  - push at 64 workers: 5.37–5.55 GB/s;
  - pull of 412 GB (96 objects, so at most 96 streams): 4.75 GB/s at 64 workers, 8.3–8.7 GB/s above that;
  - pull of 1.1 TB (256 objects): **11.8 GB/s at 160 workers, 19.7 GB/s at 256**.
- With those rates (`diskplan.py store_tb=60 f_io=65.8 put_gbs=5.5 get_gbs=19.7`):
  - the off-box copy is stale by 0.7 min on average and 28.5 min at worst;
  - a restore takes 18 min on average and 30 min at worst;
  - a reclaim costs ~1.1 h on average and 1.9 h at worst;
  - S3 ~$58.
- AWS this phase: i8ge.48xlarge ~7.0 h ≈ $16.7. Box down, bucket empty. Total for the lane ≈ $41.

## 2026-11-11: the run certificate in the engine

### What is built (`-Z threads`; BREAKTHROUGH's `breakthrough/cert` library and `cert/engine-hooks.patch`)
- The patch is in, with leaf hooks at the two bottom-call sites of `A()`.
- **Checker threads** run on cpus of their own: the highest cpus free of spinning threads. They are taken out of
  the set the OpenMP pool and the disk products use.
- **Resume.** Every manifest entry for a finished subtree (A, B) carries its certificate sum (line `S`):
  - a RAM subtree's sum comes from `cert_take` at its end, and `dB` joins left then right;
  - `dA` keeps its `dB`'s sum, since the q part adds no steps;
  - a skipped (memoised) subtree returns its stored sum;
  - the 4 primes are stored (`CERTP`), and resume reuses them; resume refuses if `-Z` and the manifest disagree.
- **Segment form** for `-b` runs on disk (REPORT §1):
  - on the right edge of the truncated run, each first child is computed whole (bl 0), and so is the last piece
    at the first RAM depth (its input cut to K + bl limbs);
  - each such whole number ends a segment, checked at once from libcert byte residues of its input and output
    (streamed, in parallel chunks) against the segment's joined sum (line `G`);
  - the run fails at once (exit 3) if a segment does not check.
- **At the end** (`dcert_final`):
  - the first N mod 64 steps are recomputed;
  - every segment is checked again from its stored residues;
  - each segment's input residue must equal the previous segment's output prefix residue, computed in the same
    pass over the same bytes;
  - the segments must cover 64K steps;
  - the result's low limbs must equal the last piece's low limbs plus 3^(64K) q for every right-edge node whose
    input had high limbs (line `Q`; GMP powm mod 2^(64 bl)).
- Without `-b`, or with all in RAM (BL is set to 0 internally), there is one segment: the whole run.
- `mark()` mirrors the right-edge rule (edge flag, also in the SEEN key), so the powers, the startup shape check
  and the RAM budget see the real shapes. `model/diskplan.py seg=1` mirrors it too.

### Tests [M whale]
- `breakthrough/cert/test_engine.sh` on this tree: 117/117 accepted with output identical to hydra_ref, 43/43
  faults caught, forced disk 6/6.
- New `test_cert.sh`:
  - 32/32 forced-disk runs, 4 sizes x 4 configurations, `-b 1` and whole: certificate OK and output equal to the reference;
  - faults with `-Q 1` (RAM products, HYDRA_FAULT at depths 9/11/13, and every disk product, OOC_FAULT): 8/8 caught;
  - kill -9 at 58/142/339 checkpoints, then resume: certificate OK, reference low limb;
  - a fault made before a kill (5 and 20 checkpoints) is caught after the resume, 2/2, in segment r0.
- `test_disk.sh` 40/40, `test.sh` 16/16.
- Bug found on the way: the root's value can now be longer than BL, and main loaded all of it into a BL-limb
  buffer; it now loads BL limbs.

### Full size [C]
- Startup check: 64 shapes, all inside the limits.
- New largest product: 76,212,567,702 x 710,866,916,950 limbs (0.61 x 5.69 → 6.30 TB). It is depth 2's node at
  N/2, now whole, at chain day ~1.8.
  - np 8, 176 bits, l1 16, l2 23, transform 2^39 against a 2-adic order of 41;
  - headroom 10.8 bits, index 46.5 bits, stores 36.8 TB.
- The depth-2 power is now whole: disk powers 11.3 TB instead of 9.2.
- Product output 257.7 TB against 253.5 TB without segments: +4.2 TB, against +12.6 TB in REPORT's paper count.
- `model/windows.py seg=1`: every depth still fits its window at the estimated speed; the run stays 3.27 days.
- Disk peak 94 TB at -U 60 with waits ≤ 0.1 h (99 TB with the margin). The figure without segments was 85.9 TB.

### Pre-flight of the 6.3 TB shape [M i8ge.48xlarge, `-multest`, `bench/certbox.sh 1`]
Pseudo-random operands of the exact shape, through `dmul` as a node product (no truncation, no cached transform),
192 threads, O_DIRECT on 16 drives.
- First attempt aborted: the RAM budget's smallest per-thread buffers (1.07 GB) shrank the disk tiles to 16 KB at
  l1 16 (G = 1, M = 256), and writes ran at 0.6 GB/s (threads in D state; XFS converting unwritten extents per
  small direct write). `results/multest-6.3TB-16KBtiles-aborted.txt`.
- Fix: products choose only buffer sizes whose tiles stay ≥ 256 KB, so the largest shapes take 4.3 GB per thread.
  With `-Z 3` on the run box the startup check then gives **29 threads per product** (633 GB), against 74 before
  the fix: 37 at -XB 800, 46 at -XB 1000.
- Second attempt (`results/multest-6.3TB-i8ge.48xlarge.txt`):
  - operands written in 387 s; **product 6,007 s, 0.954 s/GB**; peak RSS 802 GB;
  - passes 1, 2 and 3 ran at ~17–19 GB/s written, ~30 + 12 GB/s, and ~6.5 + 4 GB/s;
  - checks: A and B read back as written; Z mod p1 and mod p2 = A B; low 1024 limbs = the product of the low
    1024 limbs; top 32 limbs = those of the product of the top 64 limbs. **All passed.**
- At 29 threads I estimate ~3 s/GB from the 48→192-thread scaling measured on 2^34. Windows (`windows.py
  s_alone=3.1 seg=1`): slack from 14 h at depth 2 down to 0.07 h of a 0.15 h window at depth 9, no waits. With
  -U 60 the queue waits stay under 0.1 h (peak 94 TB); -U 50 would mean ~2 h.
- AWS: ~2.5 h of i8ge.48xlarge, ≈ $6. Box down, nothing tagged bbch-run left.

### (d) and (e) on a small box [M i8ge.6xlarge, 24 cores, 2 NVMe, `bench/certbox.sh 23 34`, `results/certbox-i8ge.6xlarge.txt`]
- (e) Forced disk, 2^34 steps, RAMK 2^24 (4 disk depths), `-b 1 -Z 3 -C`:
  - uninterrupted: 5 segments OK, certificate OK, low limb equal to the in-RAM run, 103 s;
  - killed with -9 at ~50% (27 checkpoints) and resumed: certificate OK on the resumed half's 8.4M leaves plus the
    stored sums, low limb equal.
- (d) Chain speed in RAM, 2^34:
  - with the default spinner layout the box has no free core: 71.9 / 71.9 s alone, against 96.3 / 94.9 s with 3
    unpinned checker threads (+33%; they share the spinners' cores);
  - with spinners leaving 4 cores free (`-p 1024`): 127.7 / 127.5 s alone, 128.4 s with 3 checker threads and
    128.9 s with 1, each on a core of its own: **+0.7–1.1%**, inside the expected < 2%.
  - The pinning rule was too strict (it pinned only with more than 16 + 3 free cpus) and now pins whenever the free
    cpus allow. On the run box 144 cpus are free of spinners, so the checkers get their own.
- AWS: i8ge.6xlarge ~0.7 h ≈ $0.2.

## 2026-11-12: test_disk.sh and test_cert.sh rerun with real disk products (at 9437a33)
My certificate commit gave `-Z` to the certificate, but `-Z` was already the disk-product size threshold (DSMALL).
So from then until 9437a33 (the speed lead's fix: DSMALL is now `-DS`), `test_disk.sh` and `test_cert.sh` ran with
0 disk products, and the 40/40 and 32/32 reported on 2026-11-11 did not exercise them. Two results stand, because
neither passed `-Z` as the threshold: the small-box rehearsal (8 disk products) and the 6.3 TB `-multest`.

Rerun [M i8ge.6xlarge, 24 cores, 2 NVMe as `DISKS=/mnt/d0,/mnt/d1`, THP always, engine at 9437a33 unchanged]. The
scripts ran as copies that add only `-v` and a line recording each run's disk-product count
(`results/tests-9437a33-products.txt`, outputs in `results/tests-9437a33-i8ge.6xlarge.txt`):
- `test_disk.sh`: **40 checks, 0 failures.** Disk products per run, at N = 1000037 / 3333333 / 16777216 / 25000001:
  - `-M 1024 -DS 1024`: 12 / 59 / 246 / 508;
  - `-M 2048 -DS 2048` with `-O 2`, `-U 0.00002` and `-O 6 -XB 2.5`: 4 / 27 / 119 / 252 each;
  - `-b 1` and `-b 17` (`-M 2048 -DS 2048`): 2 / 24 / 114 / 242;
  - `-M 16384 -nodirect -DS 4096`: 0 / 0 / 10 / 28, and `-M 4096 -t 4` (default threshold 2^20 limbs): 0 in all,
    as designed. N = 100003 has no disk depths.
- `test_cert.sh`: **exit 0.**
  - True runs: 32/32 accepted with the reference output. Disk products with `-b 1` / whole:
    - `-M 1024 -DS 1024`: 8/12, 55/59, 240/246, 497/508;
    - `-M 2048 -DS 2048 -O 2`: 2/4, 24/27, 114/119, 242/252;
    - `-M 16384 -nodirect -DS 4096`: 0, 0, 8/10, 22/28;
    - `-M 4096`: 0.
  - Faults (`-M 1024 -DS 512 -Q 1`): **12 caught, 0 missed.** This includes OOC_FAULT, a flipped bit in disk
    products, at both sizes, with and without `-b`. 4 runs where the hook did not fire (HYDRA_FAULT 11 and 13 at
    3333333) completed with 55–59 disk products and the reference output.
  - Kill -9 at 48 / 120 / 263 checkpoints and resume (`-M 2048 -DS 2048 -b 1`): 3/3 certificate OK with the
    reference low limb. The resumed parts ran 231 / 216 / 190 disk products.
  - A fault made before a kill (HYDRA_FAULT=11, a RAM product; kill at 5 and 20 checkpoints): 2/2 caught after
    the resume, in segment r0. (Correction 2026-11-12: I wrote here that the first half has no disk products. That
    is wrong: deep first-half nodes do, e.g. Tr000010 below; the fault in this case was in a RAM product.)
- AWS: i8ge.6xlarge ~0.35 h ≈ $0.1. Box down; nothing tagged bbch-run left.

## 2026-11-12: a disk-product fault before a kill; THP check in the runbook
- `test_cert.sh` part 3 has a new case: a fault inside a disk product before a kill. OOC_FAULT flips a bit in pass
  3 of every out-of-core product, never in a RAM product. It runs with `-Q 1` and checkpoints on. The run is
  killed once a node product has finished (a `T` entry in the manifest), then w = 0 and w = 20 checkpoints later,
  and resumed without the fault; the certificate must fail.
  - Control: the same run with the engine's own checks on stops at the first disk product, a disk power:
    `INTEGRITY FAILURE: product residue (s12207)`.
  - Both kills had a finished node product (`Tr000010`, a first-half node at depth 6) in the manifest. Neither run
    was caught before its kill. Both resumes failed in segment r0 (`certificate segment does not check`).
- `test_disk.sh`: a comment says why `-M 4096 -t 4` sets no `-DS` (the default DSMALL configuration, 0 disk
  products at these sizes).
- RUNBOOK:
  - transparent huge pages must be `always` (big FLINT products ran 2.5x slower under Ubuntu's default `madvise`,
    per the speed lead's measurement);
  - the start command refuses to start if THP isn't `always`;
  - after a reboot, `devbox.sh` sets it again.
- Correction to the 2026-11-12 entry above: the first half does have disk products (deep nodes such as Tr000010).
- Rerun [M i8ge.6xlarge, THP always, `results/tests-diskfault-i8ge.6xlarge.txt`]:
  - `test_cert.sh` exit 0: 32/32 true runs, 12/12 faults, 3/3 resumes; faults before a kill 2/2 (RAM product) and
    2/2 (disk product), control 1;
  - `test_disk.sh` 40/40.
  - AWS ≈ $0.1. Box down; nothing tagged bbch-run left.
