# DISK lane: log

Lane brief: make the disk part of the run (the out-of-core products of depths 2–9, ~254 TB of product output) as
short as it can be on one i8ge.48xlarge, measured. Speed program: `../speed/DESIGN.md`. Code: worktree
`../engine-disk/` (nested engine git, branch `disk`, from engine commit 1c03431). Labels: [M] measured (machine,
size), [E] estimated (model stated), [C] counted.

## 2026-11-11

### Setup
- `git -C ../engine worktree add ../engine-disk -b disk 1c03431`, `ln -s ../engine/deps deps`.
- `aws/box.sh`: any `BOX` name other than box/run/hunt used to fall through to the shared box's tags and state
  (`bbch-box`, `state/`), while `bbbox`/`bbsync` read `state-<name>`: `BOX=disk box.sh down` would have torn down
  the shared box. Added a branch: other names get `bbch-<name>` tags and `state-<name>` (defaults i8ge.6xlarge,
  bootstrap-hydra.sh, 12 h safety stop, 60 GB root disk). Told the lead.

### Where the bytes go (per product, today) [C from the code]
With z = output bytes, a = q (the node's high part), e = transform bytes per output byte = 8 residues x 8 bytes /
176 bits = 2.91 (+ tile rounding):
- cached 3^K transform (depths >= -HK): read a, write T(a); read T(a) and T(3^K), write T(c); read T(c), write z;
  fix-up 0.04 z: a/z + 5e + 1 + 0.04 = 0.45 + 14.55 + 1.04 = **16.0 bytes per output byte, 6.8 of them writes**.
- no cached transform: read a, b; write T(a), T(b); read both, write T(c); read T(c), write z: 2 + 6e + 0.04 =
  **19.5**.
- a/z per depth from `model/sim.py` [C]: 0.145 (depth 2, truncated), 0.38 (3), 0.43–0.45 (4–9).

The drives [M lowlevel, fio on i8ge]: per drive 3.05 GB/s reads and writes together, 1.51 GB/s writes. With 6.8 of
16 bytes as writes (43%) the total is the binding limit, not the writes. So the floor of today's pass structure on
16 drives is 254 TB x 16 / 48.8 GB/s = 0.96 days; the run gets 55% of that (1.8 days).

### Why the multiply gets 55% of the drives
Each thread of a product does: read one 22 KB run of a (synchronous), ... repeat Rx times, compute, write nG tiles
of 256 KB one at a time (synchronous). Per drive that is at most threads/16 requests in flight, and fewer since every
thread also computes. The pre-flight's "75% idle CPU" is this: threads waiting on their own I/O. More threads help
(0.58 s/GB at 192), but each thread costs its column/row buffers (0.5–4 GB), hence the RAM budget's 80 threads.

### Change 1: asynchronous I/O (`ooc/ooc.c`)
- A pool of I/O threads (env `OOC_IOTH`, default 64; 0 = the old inline behaviour) runs `ooc_obj_rw` requests;
  completion by futex. RAM objects stay inline.
- Every pass has a read-ahead ring (env `OOC_QD` slots, default 32) and a write-behind ring per thread: pass 1 keeps
  32 runs of a in flight and writes tiles behind; pass 2 reads the 2 nJ tiles of its row group ahead and writes
  behind; pass 3 reads its tiles ahead and writes the output runs behind. The fix-up's boundary RMWs run as chunks
  of 256 runs on the pool.
- Extra RAM per thread: 2 x 32 slots (tile or run size), ~13–25 MB, counted in `ooc_plan_limits`' thread bytes.
- Not done: prefetch across work items (the next column block while the current one computes). Other threads
  cover that; measure first.

### Change 2: 50-bit residues in the stores
fft_small's primes are all below 2^50 (from 0x0003f00000000001 down). Tiles are packed per run of M residues of one
prime: each reduced to [0, p) and 32 residues stored in 25 words. A different representative of the same residue
class, so products are bit-identical. e: 2.91 -> 2.27 (8 x 50 / 176, + rounding to 4 KB per tile). Bytes per output
byte with the cached transform: 0.45 + 5 x 2.27 + 1.04 = **12.85 (5.6 writes)**, without: 15.7.
`cfg.nopack` / env `OOC_NOPACK=1` turns it off for comparisons. Cost on whale (RAM only, 2^24 x 26591232, 4
threads): within run-to-run noise (1.84/1.79 s packed vs 1.88/2.75 s raw).

### Change 3: stores in RAM, whole or in part (`cfg.ram`, engine `-XR GB`)
- New object kind: hybrid, the first `ramb` bytes in RAM (an anonymous mapping, 2 MB pages, lazily zeroed), the rest
  in a file object. `mkstore` gives T(a) as much RAM as `cfg.ram` allows (whole tiles), then T(b) when there is no
  cached transform.
- Bytes per output byte with T(a) fully in RAM and the cached transform: a/z + e + 1 + 0.04 = 0.45 + 2.27 + 1.04 =
  **3.77, 1.0 of them writes**. Each byte of T(a) in RAM saves 4 disk passes.
- Engine (`dlevel.c`, small separated patch, marked `[DISK]`): `-XR GB` is split per depth in `dplan_check`,
  deepest disk depth first, each depth up to its largest T(a) store; a node product passes its depth's share as
  `cfg.ram`; its disk reservation (-U) is lowered by that much; the -v summary prints the RAM-store bytes. `hydra.c`
  gets only the option and one summary field.
- RAM objects are now anonymous mappings above 64 MB instead of `memset` of the whole size (a 200 GB store would
  have spent ~20 s zeroing).
- Disk-byte accounting (`io=` in oocbench, `GB moved` in the engine) now counts only bytes that reach the drives.

### Change 4: compute of the transposes
perf on whale (2^24 x 26591232, RAM only, 4 threads): the four-step's own loops were 46% of the time, FFTs ~25%,
pack50 6%. 78% of pass 1's own time was one line, the extraction of tiles from the column block (one double per
cache line, stride R), and 73% of pass 3's own time the scatter of tiles into the column block. Now both move 8
rows x 8 columns at a time (whole cache lines both ways, through an 8 x 8 local block): **1.80 -> 1.31 s** for the
product (default shape), 1.59 -> 1.57 s in the memory-aware shape (pass 2 dominates there).

### Correctness [M whale]
- oocbench vs `flint_mpn_mul`, limb for limb: 20000^2, 100000 x 60000, 300001 x 170000, 1048576 x 1662000 (RAM);
  1000003 x 700001 with files and O_DIRECT, packed and raw; 1048576 x 1662000 with the cached transform (2
  products); hybrid stores (0.05 GB of 0.07 in RAM) and all-RAM stores with files for the operands; the memory-aware
  shape (-mem 0.02 / 0.05 / 0.1) with the residue check; tile shapes G x M = 1x256, 2x512, 4x1024, 8x256, 16x64;
  profiles 84 and 176 bits. All equal.
- `OOC_FAULT=1`: RESIDUE CHECK FAILED, as before.
- `test_disk.sh` (now 7 configurations, two of them `-XR 0.02` partial and `-XR 100` whole stores in RAM): 50/50.
  At 3,333,333 steps with -M 2048: bytes moved 6.5 GB (no -XR) -> 5.4 (-XR 0.02) -> 2.4 (-XR 100), same sha256.
- Dead end in testing: zsh does not split `$x`, so a loop over option strings passed them as one argument (blank
  results); use `${=x}`. And a pipe into a failing `grep` killed `make` by SIGPIPE (stale binary for one test).

### Change 5: cached-transform products use their own rows
The cached 3^K transform is planned for an_max (the engine: 1.585 K + 8) and every product used the plan's R_out
rows, though q is 0.29 K .. 1.585 K. Each product's own truncated transform is a prefix of the cache's rows (tile
row groups g < nG), so `ooc_mul_bhat` now sets its own R_out (env `OOC_FULLROWS=1`: old behaviour). Saves the
factor (an_max + bn) / (q + bn) on T(a), T(c) and their compute: about 1.10 on average at full size (q averages
~1.3 K), 1.114 measured on the store at 2^31 in oocbench (an_max = 1.33 an). Bit-exact [M whale, forced short
rows -l2 8..10: rows 2048 -> 1792, 18.1 -> 16.1 B/B]; no change in the tiny engine runs (they sit at the 256-row
minimum). Not yet timed on a box.

## 2026-11-11/12: dev box session 1 [M i8ge.6xlarge, 24 Graviton4 cores, 185 GB, 2 NVMe, O_DIRECT, 4 MB stripes]
`bench/diskbench.sh` (results/i8ge.6xlarge-session1.txt). Box up 23:41:52Z, down 00:28:35Z (47 min, ~$0.24).
- Bit-exact on the box: oocbench vs flint_mpn_mul (1000003 x 700001, 4194304 x 6648000 with the cached transform,
  2^24 x 26591232 with -mem 0.2, hybrid store 0.3 GB, all-RAM store), both builds; OOC_FAULT caught.
- fio: my job file named sections with slashes and fio created `mnt/` subdirectories; the terse fields were also
  misread. No drive figures from it; I use LOWLEVEL's (same box type): 3.05 GB/s read, 1.51 write per drive. The
  stray directories then tripped test_disk.sh's leak check: test_disk.sh on the drives still to do.
- One product, 2^31 x 2^31 limbs (34.4 GB output), cached transform (oocbench -bhat 1, an_max = 1.33 an), -mem 1
  (memory-aware shape: tiles 4 x 1024 x 8 primes), every run with the residue check:

| build | threads | product s | s/GB | disk B/B | disk GB/s | p1 / p2 / p3 / fix s | RSS GB | disk peak GB |
|---|---|---|---|---|---|---|---|---|
| base 1c03431 | 24 | 108.5 | 3.16 | 17.75 | 5.6 | 37.1 / 38.9 / 24.4 / 8.2 | 12.9 | 292 |
| base | 8 | 178.8 | 5.21 | 17.75 | 3.4 | 37.5 / 65.8 / 58.9 / 16.7 | 4.5 | 292 |
| async, raw residues | 8 | 131.5 | 3.83 | 18.25 | 4.8 | 47.5 / 45.7 / 32.7 / 5.6 | 4.6 | 249 |
| async, 50-bit | 8 | 104.6 | 3.04 | 14.70 | 4.8 | 29.0 / 42.0 / 28.1 / 5.6 | 4.6 | 243 |
| async, 50-bit | 24 | 86.9 | 2.53 | 14.70 | 5.8 | 29.0 / 29.0 / 23.3 / 5.6 | 13.2 | 243 |
| async, 50-bit, 40 GB of T(a) in RAM | 8 | 86.3 | 2.51 | 10.04 | 4.0 | 19.0 / 35.4 / 26.3 / 5.6 | 43.7 | 203 |
| async, 50-bit, T(a) all in RAM (87 GB) | 8 | 78.6 | 2.29 | 4.54 | 2.0 | 17.1 / 29.8 / 26.0 / 5.6 | 89.8 | 156 |
| base, small tiles (-mem 0.05) | 8 | > 700 | > 20 | | | stopped | 0.6 | |

  The CPU column of this session is not product-only (it includes oocbench's single-threaded fill and the
  transform build; product-only time is now printed). Upper bound from the CPU-bound all-RAM run: 8 x 78.6 s /
  34.4 GB = **18.3 core-s per GB of output**. The async small-tile run was stopped before it finished (the session
  ran over); no figure. Disk peak includes the cached transform and operands.
- What the per-pass times say:
  - **reads and writes are separate limits.** Pass 2 of base at 24 threads read 222 GB and wrote 111 GB in 38.9 s
    (8.6 GB/s on 2 drives): exactly max(222/6.1, 111/3.0) = 37 s, not the 55 s a shared 3.05 GB/s per drive would
    give. Model changed accordingly (per pass max(reads/R, writes/W)).
  - async at 24 threads: pass 1 29.0 s against 87.2 GB / 3.02 = 28.9 s (write limit); pass 2 29.0 s against
    max(174.5/6.1, 87.2/3.02) = 28.9 s. **Passes 1 and 2 run at the drives' limits.**
  - pass 3 + fix-up: 23.3 + 5.6 = 28.9 s against max(87.2/6.1, 34.4/3.02) = 14.3 s: 0.49 of the limit. Suspected
    cause: the unaligned output runs are synchronous read-modify-writes in the pool workers (two 4 KB reads, then
    the write, under page locks), and the fix-up is many small RMWs. Next: more pool threads (cheap test), then
    edges kept apart so pass 3 writes only aligned pages.
  - at 8 threads async+packed is compute-bound in pass 2 (42 s vs 29 s at 24).
  - measured B/B 14.70 vs the formula's 12.85: the an_max rows (x 1.114 on T terms, now fixed) and rounding;
    formula with the factor gives 14.2, within 3%.
- Before/after at the same thread count: 8 threads 5.21 -> 3.04 s/GB (1.71x) at the same RAM; 24 threads 3.16 ->
  2.53 (1.25x; drive-bound). Bytes per output byte 17.75 -> 14.70 (-17%), 10.04 with 40 GB and 4.54 with all of
  T(a) in RAM.

## 2026-11-12: the disk part at full size (`model/disk.py`) [E from session 1's rates]
- Inputs: drives 16 x (3.05 read, 1.51 write) GB/s, passes 1-2 at 1.00 of max(r/R, w/W), pass 3 + fix-up at 0.49
  [M]; e = 2.284 (8 x 50 / 176 x 1.005) and own rows; 20 core-s per GB of output with the cached transform (18.3 [M
  upper bound] x 1.1 for the longer full-size transforms [E]), 28 without [E, a second forward transform]; 0.57 GB
  per thread [M RSS/threads at -mem 1] (4.3 GB with 256 KB tiles at full size, certificate lane [M]); in-RAM levels
  600 GB [C engine README]; 120 cores for the disk products. 3^K transforms cached from depth 3 (-HK 3).
- Scaling 2 -> 16 drives is linear per drive [M LOWLEVEL fio]; expected error 15-20%. Open: the old engine got
  ~67% of the 16-drive limit on the big box (55% of the shared-limit figure; 0.54 s/GB ideal vs 0.80 measured at
  2^33 with its 22 B/B pass mix) against ~100% per drive here in passes 1-2.
- Threads per product: each product alone runs at threads / 20 GB/s of output (compute-bound with async I/O), and
  a node's window holds 0.40 GB/s of output at every depth at 1.0 ns/step (product size and window both scale with
  K). So **8 threads per product meet every window at 1.0 ns/step (11.4 at 0.7)**; 12 used below.
- Results (12 threads per product):

| chain ns/step | pass 3 | RAM stores | disk B/B | drive-busy days | main waits h | run days | peak RAM GB | min slack h |
|---|---|---|---|---|---|---|---|---|
| 1.0 | as measured (0.49) | none | 12.95 | 0.84 | 0 | 1.33 | 655 | 0.010 |
| 1.0 | as measured | 609 GB (depths 9, 8) | 10.00 | 0.71 | 0 | 1.33 | 1257 | 0.016 |
| 1.0 | fixed (0.95) | none | 12.95 | 0.71 | 0 | 1.33 | 655 | 0.020 |
| 1.0 | fixed | 609 GB | 10.00 | 0.57 | 0 | 1.33 | 1257 | 0.021 |
| 0.7 | as measured | none | 12.95 | 0.84 | 0.93 | 0.97 | 696 | -0.25 |
| 0.7 | as measured | 609 GB | 10.00 | 0.71 | 0.11 | 0.93 | 1264 | -0.03 |
| 0.7 | fixed | none | 12.95 | 0.71 | 0.04 | 0.93 | 655 | -0.003 |
| 0.7 | fixed | 609 GB | 10.00 | 0.57 | 0 | 0.93 | 1264 | 0.002 |

  Peak RAM = in-RAM levels 600 GB + products' buffers (12 threads x 0.57 GB per product in flight) + RAM stores. With
  the certificate lane's 4.3 GB per thread: + ~360 GB at 12 threads. Peak disk (diskplan walk with packed stores):
  79.4 TB at -U 60 or 40 (stores 40.2, cached transforms 25.8, powers 9.2), 74.8 TB at -U 30 (products 0.13 h late);
  caching only from depth 5 gives 61-76 TB but the uncached depths 3-4 then miss windows at 8 threads.
- RAM-for-stores trade (`disk.py curve=1 threads=12`, deepest depths first, 1.0 ns/step, pass 3 as measured):

| RAM stores GB | 0 | 100 | 200 | 400 | 600 | 800 | 1000 |
|---|---|---|---|---|---|---|---|
| disk B/B | 12.95 | 12.14 | 11.48 | 10.68 | 10.02 | 9.63 | 9.23 |
| drive-busy days | 0.84 | 0.80 | 0.77 | 0.73 | 0.71 | 0.68 | 0.67 |
| peak RAM GB (with in-RAM levels) | 655 | 755 | 855 | 1055 | 1248 | 1417 | 1617 |

  Each 100 GB of RAM buys ~0.02 days of drive time; no window needs it at 1.0 ns/step. At 0.7 ns/step it removes
  waits only together with the pass-3 fix (table above).
- Processor time of the disk part: 254 TB x ~20 core-s/GB = ~5.1e6 core-s = **~1,400 core-hours** [E, upper bound];
  the transforms' FLINT-equivalent would be ~8-12 core-s/GB, so up to 2x is left in the multiply's compute.

### Change 6: pass 3 writes whole pages only (edge pages)
Run k's bytes are cut at page boundaries: the page holding the boundary with run k+1 is assembled in RAM from run
k's tail and run k+1's head (whichever comes second completes it), run k's overhang is added there, and the page is
written once, whole, as a detached job on the pool; everything else of a run is whole pages written straight from
the ring buffer (placed so Z's page boundaries fall on the buffer's). No reads in pass 3 and no fix-up pass. Pending
edge pages: about (threads + 1) x R_out x 4 KB. Overhangs that would cross their edge page and carries out of a page
are done afterwards by the old RMW path (test hook `OOC_EDGESLOW=1` forces it for every page); `OOC_RMW3=1` restores
the old pass 3. Bit-exact [M whale] on 7 shapes including forced short rows, the memory-aware shape, profiles 84
bits, hybrid stores, and the forced slow path; fault hook caught; test_disk.sh small sizes 20/20 on whale, 30/30
on the box's drives.

## 2026-11-12: dev box session 2 [M i8ge.6xlarge, 2 NVMe, THP always]
Box 00:44–01:24Z (~40 min, ~$0.20). Results: `results/i8ge.6xlarge-session2.txt`. Product-only processor time now
measured (getrusage around the product). 2^31 x 2^31 unless stated, cached transform, -mem 1.

| run | product s | s/GB | B/B | GB/s | p1 / p2 / p3 / fix s | product core-s/GB | RSS GB |
|---|---|---|---|---|---|---|---|
| async packed, own rows, old pass 3, 24 threads | 81.1 | 2.36 | 13.72 | 5.8 | 26.8 / 26.9 / 21.9 / 5.6 | 18.8 | 14.5 |
| same, edge pages | 78.2 | 2.28 | 13.72 | 6.0 | 26.7 / 26.9 / 24.6 / 0.0 | 19.5 | 14.6 |
| old pass 3, 8 threads | 98.4 | 2.86 | 13.72 | 4.8 | 26.7 / 38.8 / 27.3 / 5.6 | 16.8 | 5.9 |
| edge pages, 8 threads | 92.2 | 2.68 | 13.72 | 5.1 | 26.7 / 38.2 / 27.3 / 0.0 | 17.0 | 6.0 |
| 2^30, base, 1 product, 8 threads | 83.0 | 4.83 | 19.00 | 3.9 | 19.6 / 35.4 / 23.8 / 4.2 | | 6.0 |
| 2^30, async, 1 product, 8 threads | 47.1 | 2.74 | 13.72 | 5.0 | 13.4 / 20.0 / 13.8 / 0.0 | 16.1 | 6.0 |
| 2^30, base, 3 at once, 8 threads each | 156 each | 3.03 aggregate | 19.00 | 6.3 aggregate | | | |
| 2^30, async, 3 at once, 8 threads each | 108 each | 2.10 aggregate | 13.72 | 6.55 aggregate | | 18.0 | |
| big box's shape (no cached transform, -M 512 -G 16), base, 24 | 146.8 | 4.27 | 19.26 | 4.5 | 65.6 / 36.4 / 42.7 / 2.1 | | 6.0 |
| same shape, async packed, 24 | 106.8 | 3.11 | 16.48 | 5.3 | 51.6 / 28.3 / 26.8 / 0.0 | 23.8 | 103 |
| async, 8 KB tiles (-mem 0.05), 8 | > 375 | > 11 | | | stopped | | |
| OOC_IOTH=256 | | | | | segfault at start (arm64 only; not reproduced on whale) | | |

- Own rows: T(a) store 87.24 -> 80.53 GB, 14.70 -> 13.72 B/B; passes 1–2 26.7/26.9 s, at the drive limits.
- Edge pages: the fix-up (5.6 s) is gone; pass 3 itself is unchanged at 8 threads and 2.7 s slower at 24, so the
  read-modify-writes were not pass 3's main loss. Pass 3 at 24 threads: 24.6 s, about compute (8 threads x 27 s / 24
  = 9 s) + reads (80.5 GB / 6.1 = 13.2 s): all threads read their block, then all compute, in step, so compute and
  reads add. Fix would be prefetch of the next block (more RAM per thread) or shorter blocks.
- Concurrency: three products at once fill each other's gaps. Async: 6.55 GB/s moved, 90% of the 2 drives' write
  limit (writes ~5.5 of the 13.72 B/B); base: 6.3 GB/s. So the model now uses aggregate read and write limits at 0.90
  for products in flight together; the sequential per-pass time only caps a product alone.
- The big box's 67%: the old engine's big-box run (hw3, 2^33, 192 threads, 512 KB tiles, no cached transform)
  had pass 1 at 98% of the 16-drive write limit but passes 2 and 3 at 38% and 33%. Here, the same shape and code on 2
  drives (raw stores, 2 x 100 GB): pass 1 65.6 s against 200 / 3.02 = 66 s (100%), pass 2 36.4 s against
  max(200/6.1, 100/3.02) = 33 s (91%), pass 3 42.7 s against 16.4 s (38%). So on 2 drives the read-heavy pass 2 runs
  near the limit, while the big box's pass 2 ran at 38%: that part is box-level (two sockets, 192 synchronous
  threads) or scale, and only a big-box run can settle it. Pass 3's loss (compute and reads in lockstep) shows on
  both.
- Small tiles are slow even with deep queues (8 KB tiles: over 11 s/GB). Tile size, not queue depth, sets the
  floor; at full size 200 KB packed tiles mean ~4.3 GB of pass-2 buffers per thread (both rows of G = 4 x C = 2^23 x 8
  primes). 51 KB tiles (G = 1) would need ~1.1 GB per thread: untested.
- Graviton4 profile (RAM only, 2^29, 8 threads, 15.7 core-s/GB): FLINT's FFT kernels ~51%, CRT (from_ffts) 6.7%,
  conversion (to_ffts) 4.4%, pack 6.7% + unpack 4.5%, the passes' own loops (transposes) 9.3% + 5.0%, memcpy ~4%.
  Left: pack/unpack and transposes, ~25% together.
- Product processor time: 16.1–17.0 core-s per GB of output at 8 threads, 18.0 with three products at once, 19.5 at
  24 threads (contention). Model keeps 20 at full size [E: x1.1 for the longer transforms].
- pkill -f once more matched the ssh command's own shell (exit 255): use pids.

### Model with session 2 [E] (`model/disk.py`: aggregate read/write limits at 0.90 [M], pass 3 alone at 0.54 [M],
in-RAM levels 335 GB [E from M: 2^37 202 GB and 2^38 412 GB in-RAM RSS scale with the top node's K; the target's
in-RAM subtree has K9 = 2^31.7 limbs; PIPE's RSS at 2^34 equals the baseline's], 12 threads per product, 1.0 ns/step)
See REPORT.md for the table.

## 2026-11-12: rebase onto engine main (f746ff6, the certificate)
- `git rebase f746ff6`: two conflicts. `ooc_plan_limits` keeps main's new `L->tile_bytes` (the tile in RAM, which the
  engine keeps >= 256 KB) next to my packed store size; `test_disk.sh` configurations use `-DS` (the old `-Z`, now
  the certificate's checker threads).
- `test_disk.sh` now counts disk products per configuration and fails if a `-DS` configuration ran none over a run
  that reaches 16,777,216 steps (the rename once left the suite with no disk products). Two shell traps on the way:
  a false `&&` chain as a loop's last command ends the script under `set -e`, and a `grep` with no match inside
  `$( )` under `pipefail` does too.
- The certificate reads residues of disk numbers and sums per finished subtree. The RAM stores and hybrid objects
  are only the multiply's temporary transform stores, never disk numbers, and the output written through edge pages
  is byte-identical; whale check at 1,000,037 and 3,333,333 steps with -Z 2 -C (and -XR 100, -b 1): certificate OK,
  output equal to the reference, 27 disk products, RAM stores 0.28 / 1.02 GB.
- Box build needs `breakthrough/cert/cert.[ch]` synced next to the engine (main's Makefile links libcert); my first
  session-3 start missed it (wasted ~10 min of box time).

### Change 7: transposes and packing on Graviton, pass-3 read-ahead (both measured: no gain)
- Pass 1's rows-into-columns and pass 3's columns-into-rows transposes as 8 x 8 blocks; pack/unpack in one loop
  writing the store layout directly. Bit-exact. On the box: RAM-only 2^29, 8 threads, product 124.3 core-s against
  123.6 before. No gain on Graviton4; kept (neutral).
- Pass 3 reads a whole sub-block ahead (ring nG tiles deep, blocks claimed from a counter) and transforms each
  sub-block as soon as it is in. At -mem 1 the shape has one sub-block per block (M3 = M), so this is read-ahead into
  the next block only. Measured: pass 3 at 24 threads 23.5 s with it, 22.2 s with the 32-deep ring, 25.0 s before;
  RSS 18.2 against 14.6 GB. Default back to 32 (`OOC_QD3` sets it).
- What pass 3 is limited by (inference, not measured directly): operations, not bytes. Each output run is M3
  coefficients = 23.5 KB here (10 KB at full size with -X 1), plus one 4 KB edge page per run: ~2.9 M write jobs in
  22 s through the pool's single queue. Next: longer output runs or coalesced writes, and batched submission.

### Bug: arm64 crash with OOC_IOTH=256 (found, fixed)
gdb on the box: SIGSEGV in `atoi` from `io_init`, pointer 0xfffffffffffffdf1. `ooc.c` never included
`<stdlib.h>`; on x86 a FLINT header brings it in, on arm64 nothing does, so `getenv` was implicitly `int` and its
pointer was truncated whenever an env value was used (`OOC_IOTH`, `OOC_QD`, `OOC_QD3`; the 1c03431 code only
compared getenv to NULL, which survives). Fixed; on the box OOC_IOTH=256 runs (2^28: 12.8 s; synchronous mode 18.6 s).

## 2026-11-12: dev box session 3 [M i8ge.6xlarge, 2 NVMe, THP always]
Box 01:38–02:15Z (~37 min, ~$0.19). `results/i8ge.6xlarge-session3*.txt`.
- On the drives: **test_disk.sh 50/50**, disk products per configuration over all sizes 825 / 0 / 38 / 402 / 402 /
  402 / 402 / 191 (the 0 is the configuration without -DS); **test_cert.sh**: 32/32 true runs accepted, injected
  faults 12 caught / 0 missed, kill and resume 3/3, faults before the kill 2/2 caught.
- 2^31, cached transform, -mem 1: before (session-2 code) 8 threads 2.715 s/GB, 24 threads 2.285; after 2.672 and
  2.244 (2.206 with the 32-deep pass-3 ring). Product processor 17.1 core-s/GB (8 threads), 19.4–19.9 (24).
- **Tile height**, same shape otherwise (-l2 18 -M 1024 -M3 1024, 8 threads): 4 rows (200 KB packed) 2.605 s/GB,
  13.23 B/B, 20.0 core-s/GB; 1 row (51 KB) 2.775 s/GB, 13.68 B/B, 22.0 core-s/GB. So 51 KB tiles cost ~6% time and
  ~10% processor; at full size they cut pass 2's buffers from ~4.3 to ~1.1 GB per thread. Model: peak RAM 748 ->
  441 GB, drive-busy 0.76 -> 0.77 days, ~1,550 core-h. This needs the engine's ">= 256 KB tiles" rule (dlevel, main)
  lowered to 64 KB in RAM (51 KB packed).
- Graviton4 profile after: FLINT FFT kernels ~45%, pass 1's own loops 10.3%, pack 7.0%, CRT 6.7%, pass 3's own 5.4%,
  memcpy 4.4%, conversion 4.4%.

## 2026-11-12 (night): processor time of the product (target was 13 core-s per GB of output at 8 threads, from 17)

### Session 4 [M i8ge.6xlarge, 2 NVMe; product-only perf profile via oocbench's perf control fifo]
- Files, 2^31, 8 threads, product only: FLINT FFT kernels ~47%, fft_small CRT (from_ffts, 8 primes) 14.4%, pass 3's
  own loops 7.0%, pass 1's 6.0%, pack 4.0%, to_ffts 3.6%, pass 2's 3.6%, residues 1.2%, kernel ~5% (page pinning,
  XFS lock spinning). RAM only, 2^30: 15.3 core-s/GB (sys 2.8 s); files at 2^31: 16.8. So disk mode costs ~1.5
  core-s/GB; the 173 s of sys time in the perf run was mostly perf.
- Residues without per-run exponentiations (r_mulmod is a library 128-bit division on arm64): < 1%.
- Pass 2 in requests of 16 contiguous tiles: 33,429 -> 18,069 requests at one shape; no measurable CPU change.
### Changes after it
- With a cached transform, pass 2 streams B's tiles into A's rows (no second row buffer): pass 2 -1.5 s at 2^31, and
  half of pass 2's per-thread RAM at full size (`cfg.bhat` for the accounting; dlevel sets it where it plans caches).
- 8 x 8 transposes in NEON registers; Garner's mixed-radix CRT in place of fft_small's.
### Session 5 [M i8ge.12xlarge, after the integration tests; results reconstructed, see results/]
- Bit-exact on arm64 (NEON, Garner, 4-8 primes). Files, 2^31, 8 threads: before 16.7 core-s/GB; after with Garner
  17.6 (twice); after with fft_small's CRT 17.1. RAM 2^30: 262.7 / 277.7 / 269.4 core-s.
- Verdict: Garner is slower than fft_small's CRT on Graviton4 (pass 3 +2 s): now opt-in (`OOC_GARNER=1`). NEON
  transposes no faster: off unless built with -DOOC_NEON_TR8. Streaming B in pass 2 kept. The product stays at
  ~17 core-s/GB; 13 is not reachable by cleaning up our share: FLINT's FFT is ~47% and its CRT ~15% (already
  efficient), the rest is spread over many small items.
- Lost: the session's result files (a zsh glob on the remote path `box:.../inttests-*.txt` broke the copy chain and
  the box went down after it). Contents were on the console and are reconstructed in results/. Quote remote globs.

## 2026-11-12 (night): integration branch (worktree ../engine-int, branch integration)
- From engine main d3e1087: merged disk (45181f4) and pipe at e4b95ce (PIPE's last box-tested commit; 4b6a290's M3
  steps 4/5 were only checked on whale), no conflicts; PIPE's ooc.c change is a new hp_pick argument. Added PIPE=""
  to test_cert.sh as test.sh and test_disk.sh have it. Later merged disk again (95ccb7b), whale-checked only.
- Tests on an i8ge.12xlarge (48 cores: the pipeline's 26 stage threads at -PK 256 -PC 16 must not exceed the cores):
  test.sh with pipeline + certificate 272/272; test_disk.sh with the certificate, with pipeline + certificate, with
  the pipeline: 50/50 each, disk products in every -DS configuration; test_cert.sh: see below.
- test_cert.sh, main's newest case (disk-product fault before a kill, d3e1087): run in parallel with test_disk.sh it
  reported "no disk product had finished at the kill (w=20)" (the T entry was consumed before the kill: timing); alone
  it passes for both the integration build and main's own (2 caught, 0 bad).
- With the pipeline the same case reported "MISSED ... rc=0 certificate OK". Reproduced alone: the resumed run's low
  limb equals the reference and the certificate is OK, so the injected fault did not corrupt that product in the
  pipeline's tree (at w=5 the fault fired and was caught; without the pipeline both cases give a wrong low limb that
  the certificate rejects). A coverage gap of the test (it assumes the fault fired), not a wrong answer accepted.
- bench/int38.sh (the 2^38 end-to-end run for the big box) and bench/inttests.sh are staged; the 2^38 run is held.

## 2026-11-12 (night): smaller boxes and peak disk (model, `../engine-int/model/disk.py`)
- disk.py now simulates the -U queue with the products' real speed and takes peak disk from that plus diskplan's other
  live data (main's walk: certificate segments make first children whole on the right edge). 48xlarge peak at 12
  threads per product: 99.9 TB (the earlier 79.4 used diskplan's drive-limited product lifetimes and no segments);
  92 TB at 24 threads.
- 24xlarge / 18xlarge: fit in time and RAM, not in disk (floor ~60 TB with today's levers). Levers modelled [E]:
  powers dropped once cached, first children's q punched, depths 2/3 split into pieces, caching from depth 4-6, -U.
  Best ~51-55 TB, with a disk part of 1.9-2.3 days and 13-26 h of waits at 1.3 ns/step: the target (<= 45 TB,
  disk part < 1.9 d) is out of reach; stopped before splitting products, as agreed. Big box with powers dropped and
  -U 40: 80-84 TB (from 92).
- Built: -HX (per-depth caching switch). Not built: punching first children (resume re-reads every manifest entry
  against its residue, and shrinking the entry would make the resumed second child skip its product: needs a new
  manifest state); dropping powers (the cached transforms are not checkpointed, so a resume would rebuild the powers
  by squarings: hours): a decision for the lead.

## 2026-11-12: the run box session [M i8ge.48xlarge, 192 Graviton4 cores, 16 NVMe, THP always]
Box 03:40-04:29Z (49 min, ~$2.0). Code: integration bdb0554 (main d3e1087 + disk + pipe e4b95ce). Results (copied with
a quoted remote path, checked before teardown): `../engine-int/results/bigbox-48xl/`.
- a. bench/inttests.sh SHORT=1: test.sh with pipeline + certificate 272/272 (20 s); test_disk.sh with pipeline +
  certificate 55/55 (disk products per configuration over all sizes 843 0 41 415 415 415 415 200 415); test_cert.sh
  with the pipeline: exit 1 with 0 bad: the fixed disk-product case reported "not tested" three times (w=0: the fault
  did not change the result; w=5, 20: the product was consumed before the kill on this fast box). Since then the case
  injects OOC_FAULT=2 (the product's lowest limb, kept by every truncated result); checked on whale with the pipeline
  at a small size (caught, exit 3), not yet on a box.
- b. bench/int38.sh, 2^38, -b 1 -Z 3, -PK 512 -PC 16 -TF 1 8 -PI 1000 (51 stage threads):
  - from disk (-M 2^28, 4 disk depths, -C): **438.3 s wall, 1.594 ns/step** (old engine 670 s), user 44,513 s + sys
    1,731 s = 105.5 cores on average, peak RSS 238 GB, peak disk 211 GB, 1,277 GB moved (8 products, 84.3 s, adds
    4.1 s at 46 GB/s), certificate OK (5 segments, 268,435,456 leaves), mod 4 = 3.
  - in RAM: **357.4 s, 1.300 ns/step** (old engine 574 s), 119.4 cores on average, peak RSS 514 GB, certificate OK.
  - outputs identical (sha256 9c161aa2...). Disk mode costs 1.23x here; where the 81 s go is not in the summary lines
    (main-thread waits for products are 0.1-1.6 s): open.
- c. bench/bigbox.sh, 2^33 x 2^33 (137 GB output), cached transform, -mem 1:

| run | product s | s/GB | B/B | GB/s moved | p1 / p2 / p3 s | product core-s/GB |
|---|---|---|---|---|---|---|
| async, 48 threads | 95.7 | 0.696 | 13.72 | 19.7 | 21.1 / 28.1 / 46.4 | 25.3 |
| async, 192 threads | 98.4 | 0.716 | 13.72 | 19.2 | 20.2 / 32.1 / 46.1 | 46.8 |
| async, 3 at once x 48 threads | 197-201 each | 1.44 each, 0.485 aggregate | 13.72 | 28.5 aggregate | 44-50 / 56-62 / 92-95 | 39-43 |
| old code 1c03431, 192 threads | 99.1 | 0.721 | 19.01 | 26.4 | 26.9 / 30.7 / 32.1 (+ fix-up 9.4) | |
| async, 48 threads, OOC_IOTH=256 | 234.6 | 1.71 | 13.72 | 8.0 | 53.5 / 28.3 / 152.8 | 27.7 |

  - The 16 drives top out near 28-29 GB/s aggregate for this request mix (one product 19.7, three 28.5, the old code
    26.4): ~0.48 of the drives' read and write limits that the model had scaled from 2 drives. Linear scaling from the
    dev box held per drive in passes 1-2 there (~100%), not here.
  - New code at 48 threads = old code at 192: same speed, 28% fewer bytes, a quarter of the threads.
  - Pass 3 is the weak part on 16 drives: 46 s against the old code's 32 s (its whole-page writes and edge pages go
    as small requests through one pool). More I/O threads make it much worse (OOC_IOTH=256: 152.8 s), so it is
    contention (the single pool queue and XFS: the profile showed rwsem spinning; first writes into preallocated
    unwritten extents need exclusive conversion), not too few requests in flight.
  - Processor time per GB of output rises with threads on this box (25.3 at 48, 46.8 at 192: threads waiting).
- Not done on the box: test_cert.sh with the pipeline after the OOC_FAULT=2 change; the full inttests (the other
  suites passed on the 12xlarge before the latest disk merge).

## 2026-11-12: session 6, disk mode's extra time [M i8ge.12xlarge, 48 cores, 4 NVMe, THP always, -b 1 -PK 256 -PC 16]
Box 04:42-05:30Z (~$0.48). Results and every run's -v log: `../engine-int/results/s6/`. New in the build: the main
thread's time in the disk recursion by kind (-v), and RAM-subtree buffers kept from subtree to subtree (DSUB_FRESH=1:
the old malloc/free).

| run | wall s | ns/step | notes |
|---|---|---|---|
| 2^34 RAM, branch pipe (1edeeb6) | 62.56 | 3.641 | |
| 2^34 RAM, integration, no -Z | 62.76 | 3.653 | per-depth profile identical to pipe's: the merge costs nothing |
| 2^34 RAM, integration, -Z 3 | 90.03 | 5.240 | depth 20 (K 256) main wait 19.8 -> 45.8 s; "3 checker threads (unpinned)": no free cores on 48 |
| 2^34 disk (-M 2^24, 4 disk depths, -C), -Z 3 | 75.99 | 4.423 | cheaper than RAM here |
| same, DSUB_FRESH=1 / -O 24 | 76.20 / 76.26 | | no difference |
| 2^36 RAM, -Z 3 | 382.87 | 5.571 | |
| 2^36 disk (-M 2^26), -Z 3 | 412.45 | 6.001 | +29.6 s |
| same, DSUB_FRESH=1 / -O 24 | 407.56 / 405.39 | | within 2% |

- 2^36 disk, main thread: RAM subtrees 389.8 s; segment checks 11.5 s (5, 17.6 GB, 1.5 GB/s); disk adds 9.6 s
  (47 GB); loads + stores + buffers 3.7 s; manifest puts 0.03 s; waits for products and powers 0. So on 48 cores
  the extra time is the certificate's segment residues and the disk adds, plus ~5% slower RAM subtrees.
- On the run box at 2^38 those items were small (segment residues 1.9 s, adds 4.1 s at 46 GB/s), so its 81 s are
  inside the RAM subtrees: contention from the disk products (up to ~4 x (76 + 64) threads on 87-91 free cpus) or the
  per-subtree munmap's TLB shootdowns across 192 cpus. Neither shows on 48 cores; it needs the big box.
- test_cert.sh with the pipeline (OOC_FAULT=2 as first written): true runs 32/32, injected faults 6 caught 0 missed;
  the fault-before-kill case "not tested" at every w: the mode-2 flip also hit the power squarings, so the certificate
  stopped the faulty run before any node product existed. Now OOC_FAULT=2 hits node products only (cfg.nofault set by
  dlevel for squarings); whale, 3,333,333 steps, with and without the pipeline: a faulted node product in the
  manifest at the kill, the resume's low limb wrong, the certificate rejects it (exit 3). Box rerun pending.
- The in-RAM rate for the full run (lead's reading, agreed): the RAM part is B(r, K9), ~2^37.7 steps, so use the rate
  measured at 2^36-2^38 minus the fixed ~8 s: 1.12-1.27, ~1.22 at 2^37.7; plus the per-disk-depth cost: 0.074
  ns/step per depth measured at 2^38 (81 s / 4 / 2^38), 0.013 for the old engine. 8 disk depths: 1.81 now, 1.33 if
  the cost comes down to the old engine's.

## 2026-11-12: session 7, the 2^38 disk-mode cost found [M i8ge.48xlarge, 192 cores, 16 NVMe, THP always]
Box 05:36-06:17Z (41 min, ~$1.65). -b 1, B(r,512) c 16 with a team of 8 (-PK 512 -PC 16 -TF 1 8 -PI 1000), forced disk
-M 2^28 (4 disk depths) with -C. Results, logs, perf: `../engine-int/results/s7/`.

| run | wall s | ns/step | main sys s | main voluntary cs | stage spinning between nodes s | notes |
|---|---|---|---|---|---|---|
| (a) disk, -Z 3, default (76 threads per product) | 546.3 | 1.987 | 128.4 | 659 k | 12,258 | perf on main + a stage for 30 s; earlier run without perf: 438.3 |
| (b) disk, -Z 3, **-O 24** | **358.0** | **1.302** | 46.0 | 255 k | 6,465 | = the RAM run with -Z 3 (357.4 s); products 144.5 s (84 s at 76 threads), no waits |
| (c') disk, -Z 3, 76 threads, NUMA balancing off | 380.6 | 1.384 | 60.1 | 287 k | 7,441 | helps the 76-thread case; worse than (b) |
| (d) RAM, no -Z, 2^36 | 87.67 | 1.275 | 12.7 | 37 k | 1,556 | fixed ~5.8 s: 1.19 ns/step without it |
| (d) RAM, no -Z, 2^38 | 335.92 | 1.222 | 38.4 | 195 k | 6,163 | fixed ~5.1 s: 1.20 without it |

- Cause: contention from the out-of-core products. With 76 threads each and up to four at once (plus 64 I/O threads
  each) on the 87-91 cpus free of the pipeline's spinners, the chain's own threads (FLINT's in-RAM products, the
  chain pool) were crowded out: main's voluntary context switches 659 k vs 255 k, main waiting inside pipeline nodes
  31.5 vs 20.8 s, stage threads spinning between nodes 2x. 24 threads per product removes it entirely at 2^38.
  Fix: disk products default to an eighth of the cores (hydra.c, [DISK]).
- Evidence that ruled things out: IPI1 (function-call interrupts) 56-63 M and NUMA hint faults 1.1-1.4 M in both (a)
  and (b), so neither shootdowns nor NUMA balancing explain the difference; perf of main in (a): leaf 42%, sched_yield
  24% (main yields while waiting for workers). The stage-thread perf was not captured (thread id pick failed).
  arm64 invalidates TLBs by broadcast instructions, so /proc/interrupts has no TLB line there.
- Size: without the certificate, 2^36 and 2^38 run at the same 1.19-1.20 ns/step once the fixed ~5-6 s are removed:
  no growth with size. The certificate (-Z 3) costs 21.5 s at 2^38 (+6.4%, 0.078 ns/step).
- (c) DSUB_FRESH=1 dropped for the NUMA-off run (allowed: drop (c) before (d)). The pinning of product and I/O threads
  to a fixed subset of the free cpus did not fit: the next thing to try, though (b) already matches the RAM run.
- (e) test_cert.sh with the pipeline: exit 0. True runs 32/32; injected faults 6 caught, 0 missed; the disk-product
  fault before a kill caught after the resume at w = 0 and 20 (w = 5 not tested: no product had finished).
- Dead end: pkill -f with a pattern that is in the ssh command line kills the remote shell (again); sourcing a
  script's top half ran its cd "$(dirname "$0")/.." from the sourcing script's location.

## 2026-11-12 (later): new target, memory in the fast regime (model) [E, calibrated on M]
Lead's corrected brief: shortest wall on one 16-drive box, peak memory toward 250 GB; jobs: memory table (pipeline on,
full box) first, then disk-product processor time and the drive ceiling. Job B (60 TB box) cancelled.
- Full-size disk-product RAM from the engine's own plan (`hydra -n 114817814715809 -b 1 -M .. -C -Z 3 -U 40 -HK 3
  -TK 64|32 -O 24|12 -XB 0 -plan` on whale, 54 s each) [C]: need per product (threads x per-thread + a fixed part
  per product, "OH") at 24 / 12 threads: depth 2 83 / 57 GB (OH 31.5), depth 3 66 / 40 (OH 14.2), depth 4 40 / 27,
  depth 5 30 / 17, depths 6-11 13-17 / 7-10. -TK 32 halves the per-thread part at depths 3 and 5 but doubles OH.
- In-RAM levels: the RAM subtree is B(K) on a full K-limb input, heavier per K than a `hydra E` run from 10 (the
  REPORT's 335 GB scaled the latter). Walk of the recursion (one node per depth in flight): tmp + powers + products
  (q + P); RSS = tmp + powers + s x products + RAM-subtree buffers X+O (2.6 x K bytes) + precomp. s fitted on the
  RAM-only runs [M]: 6.5-6.9 (full output, 2^36-2^38), 6.0-7.9 (-b 1, 2^36-2^38): FLINT's scratch for the products
  in flight, ~7x their size. Check on the disk runs [M]: 2^38 -M 2^28 -O 24 gives 148 GB for the RAM side, 36 GB
  left for the products (183.6 measured, plan held 117); 2^36 -M 2^26: 40 + 15 of 54.2. Precomp 11.8 GB at every size
  from 2^34 up [M] (fixed). Full size, s = 7: -M 2e9 (10 disk depths) ~820 GB (780-900), -M 1e9 ~420, -M 5e8 ~215,
  -M 2.5e8 ~115.
- disk.py: per-depth product RAM from the plan (`ram_need=`) and a RAM budget (`ram_budget=`, the engine's -XB: a
  product waits until it fits; one forced at its deadline makes the main thread wait for RAM). Each extra disk depth:
  +41 TB of disk products, +0.23 days of drive-busy; the drives become the limit.
- Table at chain 1.27 ns/step (see message to the lead / REPORT): today ~1,100 GB (not 738: the in-RAM levels were
  under-counted) 1.74 d; 710 GB 1.82 d; 540 GB 1.89 d; 335 GB 2.04 d; 245 GB 2.21 d.
- Disk adds at full size (`model/adds.py`: the disk recursion walked, every add's T and B read and x' written,
  RAM-subtree loads/stores, segment checks). Check against the measured runs [M]:
  - 2^38: adds 185 vs 188 GB, load 28.3 vs 28.3, store 41.6 vs 45.0;
  - 2^36: 46.1 vs 47.0, 7.1 vs 7.1, 10.4 vs 11.2.

  Full size: products move 3,340 TB, adds 663 TB (16% of all drive bytes), loads+stores 37 TB, segment checks ~39 TB.
  The adds run on the main thread (42 GB/s measured): ~4.4 h; with the rest ~0.20 days on the chain. This was missing
  from the REPORT table (1.74 -> ~1.94 days).
- RAM-for-stores trade at chain 1.0 ns/step (`disk.py curve=1`, in-RAM levels 820 GB): -XR 150-200 GB at depth 9 takes
  1.56 -> 1.44-1.45 days (drive-busy 1.45 -> 1.28-1.30) for +250-310 GB of peak (two depth-9 products overlap).

## 2026-11-12 (later): drive switches, sums at the disk depths, session 8 (i8ge.6xlarge)
- Drive-ceiling switches (`ooc/ooc.c`, off by default):
  - `OOC_IOQ=n`: one I/O queue per drive, each with OOC_IOTH/n threads (a file request goes to the queue of the drive
    its first byte is on);
  - `OOC_POOL_GB=G`: freed temporary store files are kept and handed to the next store (cut or extended), so
    their extents are already written.

  Bit-exact against flint_mpn_mul in every combination; test_disk.sh 55/0 with both on.
- Carries are not needed for lazy sums: H^k(2^k q + r) = 3^k q + H^k(r) for every r >= 0 (20,000 random cases incl.
  r up to 2^(k+8)). So A(V, K) can take q'' = the sum of every addend's [K, top) and r'' = the sum of every
  addend's [0, K), each on its own. The lead adopted it for SUMS as well.
- Byte model of lazy sums at the disk depths (`/tmp` walk, same structure as model/adds.py): adds 634 TB + product
  q reads 110 + RAM loads 14 = 758 TB today; with sums: q reads 226 + loads 42 = 268 TB. Saved 490 TB (12% of all
  drive bytes), and the ~0.18 days of main-thread adds. Lists up to 9 addends at full size, 2.9 per product on
  average.
- Built: `-DSUM`.
  - The out-of-core product takes extra addends for A: each addend converted to residues and added mod every
    prime in pass 1. CRT headroom for k addends (`cfg.kmax`; the cached transform keeps the k it was built for).
    `cfg.a0n`.
  - dlevel.c: a value is up to 16 whole dnums. The RAM-subtree load sums the low ranges in RAM; the residue
    checks and certificate segments sum the addends' residues. The manifest holds a value as key, key+1, ...,
    set in one write; `-drop` takes the whole value; a resume must use the same mode. The root is added up once.
  - Off: byte-identical (one addend, the add).
  - Tests (whale):
    - test_disk.sh 55/0 with and without -DSUM;
    - test_cert.sh with -DSUM: true 32/32, faults 12 caught / 0 missed, kill/resume 3/3;
    - test_cert.sh new section 4 (kill while the manifest holds a sum, resume, -b 1 and whole output): 4/4, and a
      resume without -DSUM refused. A first version of the test killed after the run had finished (in its
      clean-up); it now checks the log's "done" line.
- Session 8 [M], i8ge.6xlarge (24 Graviton4, 2 drives), 07:38Z-:
  - product 2^30 x 2^30 limbs (17.2 GB out), cached transform:
    - from disk, 12 threads: 868 core-s (50 core-s/GB), of it 584 s kernel; 92 s;
    - from disk, 24 threads: 924 (sys 630);
    - all in RAM, 12 threads: 287 core-s (16.7 core-s/GB), sys 17; 25 s;
    - all in RAM, 24 threads: 334 (sys 36); 16 s.

    The disk products' extra processor time is kernel time in the I/O path, not the multiply: the four-step
    in RAM costs what FLINT does (16.2-16.6 core-s/GB).
  - Bhat build: 80 s from disk, 12.6 s in RAM.
  - Top-RAM-depth product (q = P = 0.79 K):
    - FLINT: scratch 11.4x the product (38.7 GB for 3.39 GB, 77.3 for 6.78), 16.2-16.6 core-s/GB, 7 / 14 s;
    - four-step all in RAM: stores 5.2x, RSS beyond operands ~5.1x, 20.8-21.5 core-s/GB at 8 threads
      (25.7-27.4 at 24); 8.9 / 18.4 s at 8 threads, 4.2 / 8.6 s at 24.
  - In-RAM peak, 2^35 forced disk (-M 2^25, -m 256), no pipeline, -Z 3: RSS 17.24 GB as is, 16.62 GB with the big
    RAM products one at a time (HYDRA_MULSER); the peak is the top product's own scratch, not several at once.
    The serialised run was also faster on 24 cores (357 s vs 662 s, sys 390 vs 1080): concurrent FLINT products
    oversubscribed the cores. Same output, certificate OK.
  - The flat perf profiles failed (perf_event_paranoid 4 on the box); the kernel profile in s8x runs with sudo.
- Session 8 extra [M], same product, 12 threads, two products per process (the second reuses pooled store
  files). Second product:

  | configuration | time | processor | kernel | pass 1 |
  |---|---|---|---|---|
  | base | 93.2 s | 827 core-s | 545 | 58.4 s |
  | OOC_POOL_GB=400 | **64.9 s** | **332 core-s** | **51** | 30.5 s |
  | OOC_IOQ=2 | 98.7 s | 651 | 374 | |
  | OOC_IOTH=16 | 96.9 s | 661 | 389 | |
  | pool + IOQ | 65.6 s | 327 | 52 | |

  - The kernel time was XFS converting the unwritten (preallocated) extents of every new store file on first write.
    Reused files are already written: 48 -> 19.3 core-s per GB of output.
  - The pool held 105 GB here (1 reused, 5 new: the cached transform's build makes its own stores).
  - The product issues 21.7 M requests for 307 GB (~14 KB each): pass 1 reads runs of M bits/64 limbs; larger
    pass-1 reads are the next kernel saving.
  - The kernel profile under sudo came out empty (the fifo control did not enable).
  - Box up 07:38-08:35Z (57 min, ~$0.7); lane total ~$6.1. The 12xlarge check was skipped (the 16-drive slot
    answers it).

## 2026-11-12: session 9 (i8ge.48xlarge, 16 drives, 09:07-10:04Z, ~$2.3; lane total ~$8.4) [M]
- 2^38 from disk, session 7 (b) options (-b 1 -Z 3, pipeline, -M 2^28 -C -O 24):

  | | control | -DSUM + OOC_POOL_GB=4000 |
  |---|---|---|
  | wall | 352.3 s (s7: 358.0) | 353.4 s |
  | processor | 121.2 cores on average | 121.6 |
  | peak RSS | 239 GB | 185 GB |
  | drives read + written | 1,909 GB | 1,878 GB |
  | main thread's disk-depth time | 8.2 s | 6.3 s (add 4.1 s gone; loads 0.5 -> 1.0, segment checks 1.9 -> 3.5) |

  Both: sha 9c161aa22eb3 (as in s7), certificate OK. At 2^38 only two disk depths have products and the run is
  chain-bound.
- Three 2^32 x 2^32 products at once (three processes), 24 threads each, cached transform, second product of each:

  | | base | pool | pool + OOC_IOQ=16 |
  |---|---|---|---|
  | product time | 207-248 s | 182-191 s | 226-238 s |
  | processor | 2,850-2,940 core-s | 2,295-2,531 | 1,580-1,750 |
  | kernel | 1,400-1,520 s | 660-710 | 330-390 |
  | per GB of output | ~42 core-s | ~36 | ~24 |
  | drives, aggregate over the run | 10.9 GB/s | 11.7 | 11.9 |

  - With the pool a product keeps ~13 of its 24 threads busy and moves 6.5-6.9 GB/s: the products are limited by
    their own threads (latency, kernel), not by the drives.
  - The engine shares one I/O pool (64 threads) between all its products; these were three processes, three
    pools.
- Model rerun (`model/disk.py` with binding limits and products in flight; driver `model/sweep9.py`) [E from these M]:
  - per-product rates: 0.30 GB/s (base) / 0.37 (pool) at 24 threads;
  - 42 / 36 / 24 core-s/GB;
  - cores for disk products = 91 cpus free of spinners - RAM products (41-50 core-ns/step / chain ns/step);
  - main thread's disk work +0.15 ns/step today, +0.03 with -DSUM.

  At chain 1.27:

  | | run | limits | in flight | disk products' processor |
  |---|---|---|---|---|
  | (a) today | 2.30-2.48 d | cores 50-95% of each quarter, else the products' own rate; drives never | mostly 5-7 at 24 threads | 2,540-2,690 core-h |
  | (b) pool + -DSUM | 2.03-2.23 d | cores | | |
  | (c) + queues at 24 core-s/GB, speed kept | 1.86 d | drive writes and own rate, not cores | | |

  Chain sweep (RAM products 45 core-ns/step), run days:

  | chain ns/step | 1.27 | 1.1 | 1.0 | 0.9 | 0.75 | 0.6 |
  |---|---|---|---|---|---|---|
  | (a) | 2.37 | 2.48 | 2.60 | 2.77 | 3.18 | 4.13 |
  | (b) | 2.11 | 2.24 | 2.41 | 2.63 | 3.30 | 5.57 |
  | (c) | 1.86 | 1.75 | 1.75 | 1.87 | 2.27 | 3.73 |
  | (c), 48 threads per product | 1.79 | 1.65 | 1.64 | 1.76 | 2.20 | 3.71 |

  A faster chain takes cores from the disk products: below 1.27 it lengthens the run for (a) and (b), and below
  ~1.0-1.1 for (c).
- **Flaw found in sessions 8-9:** oocbench without `-mem` uses its default shape, not the engine's memory-aware one
  (cfg.mem = OOCMEM, tiles >= 256 KB unpacked). Per-pass request histogram (`OOC_IOPASS=1`, new), 2^25 x 2^25,
  whale:

  | | default | -mem 4 |
  |---|---|---|
  | pass 1 writes / pass 3 reads | 12 KB | 176 KB |
  | pass 2 | 192 KB | 2.8 MB |
  | processor per product | 16.1 core-s (sys 7.9) | 12.0 (sys 3.3) |

  The s8/s9 core-s/GB and per-product rates (42/36/24, 0.30/0.37 GB/s) belong to the small-tile shape; the model's
  days built on them are provisional. The 2^38 engine runs and the pool's cause stand.
- Model with the chain side as inputs: `model/runpick.py chain=NAME:NS:FREE_CPUS:RAM_CORE_NS disk=NAME:CPU:RATE:MAIN_NS:IO[:AGG]`
  (every combination, the best per disk configuration).
  - Lead's case (queues at 24 core-s/GB, 114 free cpus, RAM products 35 core-ns/step): 1.73 d flat for any chain at
    or below 1.0 ns/step (the drive writes and the products' own rate bind).
  - 1.23 d at 0.85 needs twice the per-product rate and the drives at 0.7.
- Rehearsal sizing (disk.py now takes N): 2^41 -M 2^27 (8 disk depths) has 4-7 disk products in flight ~51-59% of the
  product time; 2^40 -M 2^27 ~30%; 2^40 -M 2^28 at most 4, 9%.

## Prediction for the 2^41 rehearsal, written 2026-11-12T10:32Z, before session 10 [E]
Configuration: hydra 41 -t 192 -b 1 -Z 3 -PK 512 -PC 16 -TF 1 8 -PI 1000 -M 2^27 -C, integration cb8f860 defaults
(sums, pool, -O 24); 8 disk depths, RAM subtrees of 2^34 steps (128 of them); disk products at depths 2-7, 240 in all,
~3.3 TB of output.

Model: `model/disk.py N=2^41 ooc_max=7`:
- chain 1.28 ns/step [M s9 2^38 from disk] + ~0.04 for 6 product depths of main-thread disk work [E] = 1.32 ns/step;
- disk products' cores 57 (91 free - 45 / 1.32);
- 24 threads per product;
- per-product inputs: provisional (s9, small-tile shape) 36 core-s/GB, 0.37 GB/s; engine-shape guess 24 core-s/GB,
  0.6 GB/s.

Predicted:
- **wall 48-49 min** (2^41 x 1.32 ns = 48.4 min), chain-bound;
- main thread waits for products < 1 min (provisional) / ~0 (engine guess);
- disk products in flight 4 or more for ~40-57% of the time products run (1-6 in flight);
- disk products keep 31-45 cores busy on average while they run, 19-34 core-h in all;
- total processor ~150-165 cores on average (the 2^38 runs' ~115-120 for the chain side + the products);
- drives: ~43 TB moved by the products (12.9 B/B), ~15-16 GB/s on average, never at the ceiling; limits while
  products run are their own rate, then cores (provisional) or drive writes (engine guess) in the busiest quarter;
- peak disk ~2 TB of numbers and stores (+ pool, <= 5% of the drives);
- peak RSS ~175-225 GB: in-RAM levels ~75 GB for a full-input 2^34-step subtree + products' buffers + precomp
  11.8 GB;
- certificate OK.

## Prediction for the second 2^41 rehearsal (branch next 9e17360), written 2026-11-12T10:58Z, before it runs [E]
Same disk options. Chain options: -PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1, -Z 3.
- Chain: SUMS's run-box table [M, 2^36, no -Z]: long-run 1.123 ns/step off and 1.045 with -SM 1 -SMF 1 (-7%). Applied to
  the first rehearsal's predicted 1.32: ~1.23 ns/step. The effect of -UW 1 -TK 4096 4 is not known to me.
- **Wall ~44-46 min** (range 42-47), chain-bound.
- Main's waits for products still < 1-2 min: the windows are ~7% shorter, the products the same.
- Disk products as in the first rehearsal (same disk code): 31-45 cores while they run, 4+ in flight ~40-57% of
  their time.
- Total processor a little lower on the chain side: SUMS measured -6.5% user, -23% kernel at 2^36.
- Peak RSS ~180-235 GB: -SM's extra product buffers, about +5% at 2^36 (123.7 vs 117.6 GB); +40-60 GB only at full
  size [E].
- Certificate OK, and the same output hash as the first rehearsal (the acceptance test).
- Note: in next, PIPE's `-TK K S` (team option) is parsed before DISK's `-TK KB` (disk tile floor), which is now
  unreachable there; harmless here (default floor 256 KB in both rehearsals), to be renamed.

## Refined prediction for the first 2^41 rehearsal, written 2026-11-12T11:09Z, after part (i), before (ii) [E]
Part (i) [M]: three 2^31 x 2^31 products at once, engine shape (-mem 4), second product of each:

| | time | per GB | kernel | drives |
|---|---|---|---|---|
| base | 42.6-43.4 s | ~22 core-s/GB | 83-87 s | 30.4 GB/s aggregate |
| pool | 43.4-44.1 s | 22.7 | 74-78 | |
| pool + OOC_IOQ=16 OOC_IOTH=128 | 34.7-36.4 s, 0.95-0.99 GB/s per product | 20.8 | 42-48 | 34.6 GB/s |
| 12 threads per drive | the same | | | |

- With the engine's tiles (200 KB, 3.2 MB in pass 2) the pool hardly matters; the per-drive queues are clearly
  better, so the rehearsal runs with OOC_IOQ=16 OOC_IOTH=128.
- Requests: pass 1 reads 729 k of 23 KB (17 GB), pass 3 writes half < 8 KB (edge pages, 0.7 GB) and half 184 KB.

The same model with these inputs:
- wall still ~48-49 min (chain-bound), waits ~0;
- disk products keep ~37 cores busy while they run, 20 core-h in all;
- 4+ in flight ~21% of their time (fewer overlap now that they are 2.6x faster);
- limits: the products' own rate 44-80%, drive writes 20-56%.

The first prediction's drive figure (~15-16 GB/s on average) stands; the products' busy cores fall toward the low end.

## 2026-11-12: session 10 (run box, 10:55Z-), part (i) and rehearsal 1 [M]
- Part (i), engine shape: see the refined prediction above. The "51 KB" case was mis-set: -mem 0.067 took oocbench
  to 8 KB tiles, below the engine's floor (the engine stops halving at TILE_MIN). 150-163 s per product, not the
  51 KB case; 12 min of box time lost.
- Rehearsal 1 (integration cb8f860, defaults + OOC_IOQ=16 OOC_IOTH=128), `hydra 41 -t 192 -b 1 -Z 3 -PK 512 -PC 16
  -TF 1 8 -PI 1000 -M 2^27 -C`:
  - wall 3,648.8 s = 60.8 min = 1.659 ns/step;
  - user 421,042 s + sys 21,980 s = 121.4 cores on average;
  - peak RSS 128.5 GB; peak disk 1.65 TB (sampled from minute 11);
  - certificate OK, sha 0b0f8fcfa1d13bd7.
- The per-minute sampler of s10.sh died at its first line (grep -c printed 0 and `|| echo 0` added another);
  a standalone sampler (bench/samp.sh) was attached from minute 11. Fixed in s10.sh/s10b.sh.
- Chain: 128 RAM subtrees of 2^34 steps, 27.8 s each = 1.620 ns/step inside them, 1.625 over the last half
  (2^38 from disk, 2^35-step subtrees: 1.25-1.28).
  - Main's waits for RAM products by depth (K): 2,048-65,536: 5.8, 37, 173, 120, 167, 206 s; 1,024: 191 s;
    512: 274 s. About 1,170 s in all (2^38: ~40 s).
  - Main's waits for disk products 0.01 s; disk-depth work: loads 16.4 s, stores 10.5, segment checks 43.7,
    manifest 9.4 s.
- Disk products: 240, 3.37 TB out, 49.4 TB moved.
  - Rate per product: depths 4-7 0.71-0.75 GB/s, depth 3 0.67, depth 2 (no cached transform) 0.37.
  - In flight, share of the run: 0: 33%, 1: 31%, 2: 17%, 3: 12%, 4: 5%, 5: 2%.
  - Cores by minute: pinned threads 50-73 + 2-3 kernel; others 15-51 + 1-7 kernel.
  - Drives 4-19 GB/s read, 2-15 GB/s write; RSS 41-101 GB.
- Against the prediction:
  - wall +25%, all of it the chain's rate: the RAM products slowed on the shared cpus while the disk products and
    their 128 I/O threads ran;
  - disk products' core-h on target (19.5 vs 20), but fewer in flight than modelled.
  - The model takes the chain rate as an input; it has no term for disk products slowing the RAM products.

## Prediction for rehearsal 3 (next b3078bf = rehearsal 2 + -DC 44), written 2026-11-12T12:30Z, before it runs [E]
- If rehearsal 1's 1,170 s of main waiting for RAM products came from the disk products sharing the RAM products'
  cpus, the split brings the chain toward its 2^38 rate (1.25-1.28 ns/step; ~1.18-1.2 with next's -SM -SMF).
  **Wall ~44-48 min**, with main's waits at K = 512-65,536 down from ~1,170 s to below ~200 s.
- Risk: the chain side keeps only the free cpus minus 44 (about 47 if next leaves ~91 free). The big RAM products
  needed ~50 cores, so they could be short of cpus themselves; then the gain is partial (50-58 min).
- Disk products: 44 cpus against ~29 used while they ran in rehearsal 1, so no main waits for them (as before,
  ~0 s), possibly a little slower each.
- Same output hash as rehearsals 1 and 2, certificate OK.

## 2026-11-12: rehearsals 2 and 3 (session 10, box 10:55-13:54Z, ~$7.2) [M]
- Rehearsal 2 (next 9e17360: -UW 1 -TK 4096 4 -SM 1 -SMF 1, same disk options):
  - test.sh on the box with those chain options first: 527 checks, 0 failures;
  - wall 3,254.3 s = 54.2 min = 1.479 ns/step; 137.0 cores on average (user 422,401 s, sys 23,372 s);
  - peak RSS 134.9 GB; peak disk 2.39 TB sampled;
  - certificate OK, sha 0b0f8fcfa1d13bd7 = rehearsal 1 (accepted).
  - RAM subtrees 24.8 s each, 1.441 ns/step inside them, 1.509 over the last half.
  - -SM: main's waits for products 1,189 s (rehearsal 1: 1,174 s at K 512-65,536), bottom sums 77 s, posting
    35 s, exit sums 260 s.
  - Processor by thread kind (cores on average): pipeline stages 40.7, FLINT pool 30.6, exited threads (disk
    products' teams) 32.4, team helpers 13.8, big-product workers 8.0, other (I/O) 5.9, team workers 4.0, main 1.0,
    OpenMP 0.4.
  - Disk products: in flight 0: 21%, 1: 24%, 2: 25%, 3: 16%, 4: 10%, 5: 4%, 6: 1% of the run; 0.53-0.63 GB/s each
    at depths 3-7 (rehearsal 1: 0.67-0.75); 5,938 product-s.
  - The free set was 108 cpus here (81 cores used by pinned threads, 12 workers without a core).
- Rehearsal 3 (next + -DC 44, b3078bf):
  - test.sh on the box: exit 0; split applied: "disk products and I/O on 44 cpus (145-188), the chain side on the
    other 64 free cpus".
  - **Lost at ~33 min** when the box's safety timer powered it off (SAFETY_HOURS=3 set at the 10:55 launch and not
    raised when the session was extended). Nothing could be copied.
  - Last sampled line: 62 of 128 RAM subtrees at 23.1 min = 22.4 s per subtree, against 24.4 s (rehearsal 2 at 26
    min) and 29.6 s (rehearsal 1). Projected ~48 min [E, partial] against 54.2 and 60.8.
  - Main's waits by depth, -SM statistics and processor by kind are not known for it.
- Lesson: set SAFETY_HOURS to the cap of the whole session, extensions included, and copy logs during long runs.

## 2026-11-12 (afternoon): rename, the chain's slow-down term
- The disk tile floor is now `-XT KB` in next (e9b5486) and integration (2f4b144): next's PIPE `-TK K S` (team
  option, in the recommended line) shadowed the old `-TK KB`. test_disk.sh has a `-XT 64` configuration; RUNBOOK has
  a row. Bit-exact at 1,000,037 steps in both.
- Missing model term [M fit]: per RAM subtree, ns/step against the time-averaged number of disk products in flight
  while it ran (`model/fitwait.py RUNLOG`).

  | products in flight | 0 | 1 | 2 | 3 | 4+ | fit |
  |---|---|---|---|---|---|---|
  | rehearsal 1 | 1.45 | 1.50 | 1.81 | 2.09 | 2.36 | 1.325 + 0.248 per product |
  | rehearsal 2 | 1.15 | 1.27 | 1.49 | 1.76 | 2.38 | 0.966 + 0.293 per product |

  Each disk product in flight (24 threads) slows the chain by ~0.25-0.29 ns/step.
- `model/runpick.py slow=b`: the chain runs at base + b x mean products in flight, a damped fixed point (a slower
  chain leaves the products more slack, so fewer overlap).
  - Check: rehearsal 2 modelled 1.41 ns/step, measured 1.44.
  - Full run, engine-shape disk products (20.8 core-s/GB, 0.97 GB/s, queues), next-like chain at 1.0-1.15 ns/step
    without products: **2.15-2.28 days with the term (b = 0.27), 1.61 without** [E]; ~1.9-2.1 products in flight on
    average.
  - So the split is worth up to ~0.5-0.7 days at full size if it removes the term; rehearsal 3 gives its b.

## Prediction for rehearsal 3 again (session 11, next e9b5486 + -DC 44), written 2026-11-12T14:41Z, before it runs [E]
- With the fitted term: chain = ~0.97 ns/step + b x products in flight.
  - If -DC 44 removes the interference (b ~ 0): ~1.0-1.05 ns/step, **wall ~38-42 min**.
  - If it does not (b = 0.29 as in rehearsal 2): 54 min, as rehearsal 2.
- The lost first attempt's first half (22.4 s per subtree against 24.4) suggests a partial effect, b ~ 0.15-0.2:
  **~46-49 min**.
- Main's waits for RAM products below rehearsal 2's 1,189 s in proportion. Certificate OK, sha 0b0f8fcfa1d13bd7.

## 2026-11-12: session 11, rehearsal 3 (next e9b5486 + -DC 44), box 14:40-15:38Z (~$2.3) [M]
- test.sh on the box with the chain options + -DC 44: 527/0. Split: disk products and I/O on cpus 145-188 (44), chain
  side on the other 64 free cpus. Logs copied off the box every 4 min.
- **Wall 3,037.3 s = 50.6 min = 1.381 ns/step** (rehearsal 2: 54.2 min, 1.479); 137.7 cores on average; peak RSS
  188.1 GB; peak disk 2.89 TB sampled; certificate OK, sha 0b0f8fcfa1d13bd7 (= rehearsals 1, 2).
- Chain:
  - RAM subtrees 22.1 s each, 1.288 ns/step inside them (rehearsal 2: 1.441);
  - last half 1.436 (main waited for disk products there).
  - Slow-down term: **+0.016 ns/step per disk product in flight** (rehearsal 2: +0.293). By products in flight:
    0: 1.21, 1: 1.27, 2: 1.31, 3: 1.27, 4+: 1.31 ns/step.
  - The base is higher than rehearsal 2's 1.15 at 0 products: the chain side had 64 cpus instead of 108.
- Main's waits:
  - for RAM products (-SM total) 968 s (rehearsal 2: 1,189 s); bottom sums 75 s, posting 31 s, exit sums 182 s;
  - **for disk products 117 s** (rehearsal 2: 0.02 s).
- Disk products:
  - 0.32-0.36 GB/s each at depths 4-7 (rehearsal 2: 0.58-0.63), 10,936 product-s (5,938);
  - in flight 3.60 on average (1.83); 4+ in flight 60% of the run.
- Processor by kind (cores on average):
  - disk side: products' teams (exited) 32.7 + I/O (other) 5.1 = **37.8 of 44**;
  - chain side: FLINT 33.3 + unpinned workers 8.7 + OpenMP 0.5 = **42.5 of 64**;
  - pinned: stages 38.5, team helpers 14.1, team workers 3.8, main 0.9.
- So 44 was slightly too few for the disk side: it ran near full, its products ran half as fast and main waited
  117 s for them, while ~20 chain-side cpus were idle on average.
- Disk products in the rehearsals cost ~34-37 core-s/GB (disk-side core-s / GB out; products of <= 0.25 TB,
  cached-transform builds included), against 20.8 in the engine-shape test of 2^31 x 2^31 products.
- Full run [E, runpick.py with the fitted term]:

  | | ~21 core-s/GB | ~35 core-s/GB |
  |---|---|---|
  | no split (chain 1.0 + 0.29 per product) | 2.18 d | 2.33-2.47 d |
  | -DC 44 (chain 1.21 + 0.016 per product) | 1.77 d | 2.41 d |
  | -DC 52 (chain 1.24 [E] + 0.016) | 1.78 d | 2.11 d |
  | -DC 60 (chain 1.28 [E] + 0.016) | 1.83 d | 1.95 d |

  The best disk set depends on what a full-size product costs per GB; that is the next number to measure.

## Predictions for session 12, written 2026-11-12T15:42Z, before it runs [E]
(a) One product of depth-6 shape (28.0 G x 44.4 G limbs, 0.58 TB out) with the cached transform:
- setup: engine shape (-mem 4), per-drive queues + pool, 24 threads on 52 cpus (taskset 140-191), alone on 16 drives;
- from the engine-shape test (2^31 x 2^31, three at once: 20.8 core-s/GB, 0.97 GB/s) and ~10% more for the longer
  transforms: **21-24 core-s/GB, 0.9-1.2 GB/s**, product ~8-11 min, cached-transform build ~5-8 min.
- If it comes out near the rehearsals' 34-37 core-s/GB, the small rehearsal products were not the reason, and the
  full run is the ~35 row (split ~1.95-2.1 d).

(b) Rehearsal 4, next2 + -DC 52 (the chain options from PIPE's report):
- -DC 52 against 44: the disk products get 8 more cpus, so main's waits for them fall from 117 s to <~50 s; the
  chain side has 56 cpus instead of 64, so its base rate rises slightly.
- next2's K = 512 team product (23.6 -> 13.1 us in situ) cuts main's waits for RAM products at the small K: from
  968 s to ~500-800 s.
- **Wall ~44-48 min** (rehearsal 3: 50.6); slow-down per disk product <= ~0.03 ns/step; same hash, certificate OK;
  peak RSS ~180-200 GB.

## 2026-11-12: session 12 (run box 16:09-17:22Z, ~$2.9) [M]
- (a) One product of full-size shape, depth 6 (28.0 G x 44.4 G limbs, 0.58 TB out), cached transform:
  - setup: engine shape (-mem 4), per-drive queues + pool, 24 threads on cpus 140-191 (52), alone;
  - **20.6 core-s/GB** (11,955 core-s, kernel 1,251), **1.11 GB/s**: product 522 s (pass 1 141, pass 2 205,
    pass 3 176 s); cached-transform build 319 s; residues OK;
  - 7.74 TB moved (13.4x out) at 14.8 GB/s; ~23 cores busy;
  - requests: pass 1 reads 10.0 M of 22 KB; pass 3 writes 25.7 M, half under 8 KB (edge pages, 53 GB), half 41 KB;
  - prediction: 21-24 core-s/GB, 0.9-1.2 GB/s. So full-size products cost ~21 core-s/GB; the rehearsals' ~35 is
    their small products.
- PIPE's confined test (2^36 on cpus 0-139): **b (B(r,512), team 6) 91.7 s, c (B(r,256), teams of 6) 80.8 s**; c wins.
  - Main's waits per K: b 31.1 s, c 16.8 s in all.
  - REHEARSE: `-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1`.
- (b) Rehearsal 4: next2 e0ed91d, arm c + -DC 52, -v, per-drive queues.
  - test.sh with that line on the box: 527/0. Split: disk on cpus 137-188 (52), chain side on 77 free cpus.
  - **Wall 2,737.7 s = 45.6 min = 1.244 ns/step**; 133.7 cores on average; peak RSS 183.8 GB; peak disk 2.87 TB;
    certificate OK, sha 0b0f8fcfa1d13bd7 (= rehearsals 1-3).
  - Chain: RAM subtrees 20.5 s, 1.193 ns/step inside them; last half 1.268. Slow-down per disk product +0.015
    ns/step; by products in flight 0: 1.13, 1: 1.16, 2-4+: 1.22.
  - Main's waits for RAM products: 595 s in all (rehearsal 3: 968). By K:
    - 16,384: 257 s, 8,192: 124, 32,768: 70;
    - 1M / 512K / 256K: 27 / 27 / 25; 65,536: 22; 131,072: 11; 4,096: 13; 2M: 6;
    - the rest < 4 s.

    Workers wait on late inputs mostly from depths 15-17 (K = 1M-256K).
  - Main's waits for disk products 24.7 s (rehearsal 3: 117 s). Bottom sums 90 s, posting 36 s, exit sums 231 s.
  - Disk products: 0.45-0.48 GB/s each at depths 4-7; in flight 2.91 on average, 4+ 41% of the run.
  - Processor (cores on average):
    - disk side: teams 34.2 + I/O 5.4 = 39.6 of 52;
    - chain side: FLINT 37.7 + big workers 10.0 + OpenMP 0.5 = 48.2 of 77;
    - pinned: stages 20.2, team helpers 18.6, team workers 6.0, main 1.0.
  - Against the prediction (written for arm b): wall 44-48 -> 45.6 min; RAM waits 500-800 -> 595 s; disk waits
    < 50 -> 25 s; slow-down <= 0.03 -> 0.015; RSS 180-200 -> 184 GB.
- Full run [E, runpick.py, products at 20.6 core-s/GB and 1.11 GB/s, chain at rehearsal 4's 1.13 + 0.015 per
  product]:
  - **1.64 days with -DC 52** (1.68 with -DC 60); the drive writes bind 71% of the products' time;
  - **2.15 days without the split** (chain 1.0 + 0.29 per product).
  - Open: the full run's RAM subtrees are 2^37.7 steps against the rehearsals' 2^34, so its chain base under the
    split is not measured.

## 2026-11-12 (evening, whale only): RUNBOOK draft, the open chain rate, REPORT top
- `RUNBOOK-candidate-draft.md` (for the lead's review, not in the engine tree):
  - option line: rehearsal 4's + `-DC 52`, env `OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0`;
  - the safety-timer lesson; tests with the run's own line; the per-minute sampler, logs copied off;
  - resume rules; open items.
  - The pool goes off for the run: its default cap (~5.5 TB) sits on a modelled 91-95 TB peak, and with the
    engine's tiles it gained nothing measurable.
- The chain's base rate at full-size RAM subtrees under the split. Walk of the recursion:
  - `hydra 39 -M 2^30` has 4 RAM subtrees of 2^37 steps; input/K 0.00, 0.58, 1.00, 1.00 (the last two on full-size
    inputs, as the run's);
  - 2^40 -M 2^30 has 8, 6 full-input;
  - a RAM-only 2^38 from x = 10 has no full-input subtree above 2^36 steps.

  Model [E]: 1.12-1.20 ns/step with no disk product in flight. Basis:
  - rehearsal 4's 1.13 at 2^34-step subtrees;
  - PIPE's arm c confined to 140 cpus at 2^36 RAM-only: 80.8 s - 6.2 s fixed = 1.086 ns/step;
  - next2's long-run rate flat from 2^34 to 2^36 unconfined;
  - up to +6% for the larger top RAM products' demand on the chain side's FLINT pool.

  Run: 1.63-1.72 days.
- REPORT's top section rewritten: the current estimate (1.64 d with -DC 52, 2.15 without) and the superseded
  figures (1.74/1.82, 1.94, 2.3-2.5), each with why. "What is open" updated.

## Session 13 staged (not run), and predictions, written 2026-11-12T17:56Z [E]
Staged:
- bench/s13push.sh (whale side: integration tree to ~/engine, PIPE's layout to ~/w with engine-cores 14d7652);
- bench/s13.sh (box side), in order:
  1. PIPE's s27: build, test.sh x 2, the seven confined 2^36 runs;
  2. rehearsal 5 = rehearsal 4's line on the cores build with the variant s27 supports + -DC 52, -v;
  3. the base-rate run hydra 39 -M 2^30 with the same options.
- The variant: the fastest c variant, unless the fastest b is more than 2% faster (PIPE's rule). Checked on a made-up
  s27 file.
- The environment: OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0. Per-minute sampler and run logs for every run.

Rehearsal 5 (2^41, cores build, likely `-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 5 -SM 1 -SMF 1
-TQ 1 -TC 1 -WS 1 -WA 1.05 cores_table.txt -DC 52`):
- PIPE's prediction: ~38-39 min, main's waits for RAM products 595 -> ~120-170 s.
- Mine, a little higher:
  - **wall 39-42 min**;
  - main's waits for RAM products **150-300 s**;
  - main's waits for disk products **50-200 s** (rehearsal 4: 25 s);
  - slow-down per disk product <= 0.03 ns/step; certificate OK, sha 0b0f8fcfa1d13bd7.
- Why the disk waits rise: a chain ~16% faster shortens every disk product's window. In rehearsal 4 the disk side
  already ran 39.6 of its 52 cpus at ~2.9 products in flight; with shorter windows more of them overlap (~3.3-4), so
  the 52-cpu set saturates.
- If those waits come out above ~200 s, the next lever is a larger disk set (-DC 56-60).

Base-rate run (2^39, -M 2^30, same options; four RAM subtrees of 2^37 steps, inputs 0 / 0.58 / 1.00 / 1.00 of K):
- the two full-input subtrees **1.00-1.12 ns/step** each: rehearsal 5's no-disk-product base, expected ~1.00-1.05
  at 2^34, plus up to ~7% for the larger top products (the top two RAM depths have no cached transform and keep 8
  threads);
- the first two 0.95-1.05;
- **wall ~10-11 min**, certificate OK.
- The full run at those bases [E, runpick.py, disk products as session 12]: base 1.00 -> **1.50 days**, base 1.10 ->
  **1.61 days**; the drive writes bind 73-80% of the products' time.
- Session 13 restaged for cores 29e37cf and the eight-arm s27.
  - Picker: arm 5 (c, -WA 1.05 table, -TK 4096 5) unless arm 6 (-TB 16384 16777216 -TBQ 1) or 7 (-TBQ 0) is more
    than 2% faster; the pool on a tie. Checked on made-up results (both cases).
  - The predictions above stand: rehearsal 5 is arm 5's line unless 6 or 7 wins.
  - Box time now ~90-100 min (s27 ~18-20 min instead of ~13), ~$3.6-4.0.
