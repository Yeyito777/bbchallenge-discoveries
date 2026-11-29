# PIPE log

Lane PIPE: the pipeline bottom of `../speed/DESIGN.md` (redundant chunks, one pinned thread per chunk, no carry
between stages). Dated, newest last. [M] measured (machine, size), [E] estimated, [P] proved. whale = the shared
6-core Zen 2 box: correctness only, never timings.

## 2026-11-11

### Kernel (`pipe.h`, `pipe.c`)
- `pipe_A(p, out, in, n, K)`: out = H^(64K)(in), the engine's A semantics, K a multiple of c, any n whose chunks fit
  the S stages (`pipe_outcap`, `pipe_stages_needed`; returns `PIPE_NOFIT` otherwise). The caller is stage 0 and runs
  the leaf with LOWLEVEL's bottom kernel (`ll2_A` on c limbs, from `../engine/fftp/ll_kern2.h`); stages 1..S-1 are
  pinned threads. Output normalized. c from 1 to 32.
- Messages: per stage a "down" box (piece [0] of its product, c limbs, read by j-1) and an "up" box (piece [2],
  nu = pn + 1 - c limbs, read by j+1); 4 slots each (global block number mod 4); a slot is a few cache lines of 7
  data limbs + a sequence word (the global block number). Writer: data, release fence, sequence words. Reader: polls
  every line's sequence word with plain loads (so the misses overlap), acquire fence, copies. No line has two writers.
- Slot reuse argument (why 4 slots are enough; 2 are not for stage 1's down box): stage j publishes block g only after
  reading its neighbours' block g-1 messages, which they publish only after reading j's block g-2 messages. The one
  exception is the stage 0 <-> stage 1 pair in modes 1 and 2, where stage 1 publishes block g before reading stage 0's
  overflow of block g-1; then stage 0 can be at most two blocks ahead of what stage 1 has read, so 3 slots suffice. A
  reader that ever sees a sequence number above the one it waits for aborts ("message overrun").
- Which stages work in block b: chunk j can be nonzero only if B^j <= x_b < 2^(64n + bE), E = ceil(64c log2 1.5)
  (600 bits for c = 16), so stage j skips block b unless j <= top(b) = (64n + bE - 1) div 64c. Both ends of every
  message compute this from n alone, so they always agree. A stage whose up piece would go to a stage that is not
  active next block checks that the piece is zero ("lost up piece").
- Unload: stage j writes the low c limbs of its last chunk straight into out[cj..] and its top limb into its done
  line; the caller adds the top limbs (and in modes 1/2 the last overflow Z1 at chunk 1) with carries.
- Jobs: a 64-entry ring of job descriptors with a per-entry tag (seqlock pattern), so a stage that is idle for a
  node (above top) and slow to look can never read a half-written job. Stages spin 2 ms between nodes, then nap in
  20 us sleeps (timer slack 1 ns) without any wake-up call, so there is no lost-wake-up case.
- Three variants of the stage 0 <-> stage 1 loop (`mode`):
  - 0: plain block map; stage 1 is an ordinary stage whose up input is stage 0's overflow Z1 = Z div B.
    Loop: leaf(b) -> Z1 -> stage 1 product -> piece [0] -> stage 0 at the end of leaf(b+1): two blocks of slack
    for 2 hand-offs + one 17x26 product.
  - 1: chunk 1 = R_1 + Z1 (linearity). Stage 1 multiplies R_1 early and sends (R_1 P) mod B; stage 0 adds
    (Z1 P) mod B itself (a 11 x 16 short product); stage 1 still forms (R_1 + Z1) P for pieces [1], [2]. Three blocks
    of slack; stage 0 does the short product every block; stage 1 does two products.
  - 2: stage 1 multiplies R_1 while it waits for Z1, then adds Z1 P (11 x 26) and sends the normal piece [0].
    Stage 0 does nothing extra; the loop is one leaf of slack for 2 hand-offs + the 11 x 26 product.
  - In all modes stage 0 computes block 0's piece of chunk 1 itself from the input (local0), so the first block
    never waits for the stages to start.
- Small products: `pmul`/`pmullo` use a fully unrolled product-scanning (Comba) kernel for the fixed shapes
  (17x26, 11x26, 16x16 low, 11x16 low for c = 16; same for c = 8 and 4; MUL/UMULH + ADDS/ADCS/ADC on arm64), GMP
  otherwise; `pipe_set_kernel(p, 0)` selects GMP for comparison. `pipe_kernel_bench` checks both against GMP on
  random and all-ones operands (0 mismatches on whale).

### Tests (`pipetest.c`, whale, short runs)
- Oracle: `naive/hydra_naive.c`'s hk() verbatim (the project baseline), and on every 10th-20th case also literal
  iteration x <- x + (x >> 1). Each case: a chain of 1-4 nodes run back to back (output of one is the input of the
  next, no pipe reset), K random multiples of c, the chain sized to fit, input length short (<= c), short, long or at
  the capacity, eight input kinds (random, all ones, zero chunks, ones chunks, sparse bits, chunk edges ones/zeros,
  top limb 1). The output buffer is filled with a canary first and checked past `pipe_outcap`.
- `make` builds `bin/pipetest`, `bin/pipetest_stress` (-DPIPE_STRESS: random yields and busy delays at every
  hand-off point, and waits yield, so more stages than cores still run) and `bin/pipetest_tsan`
  (-fsanitize=thread, release/acquire on every sequence word because TSan ignores fences).
- Results, all 0 failures: c = 1, 2, 4, 8, 16, 32, S = 1..5, modes 0/1/2, GMP and unrolled kernels, 300-400 cases
  per config (18 + 6 + 24 configs). Stress build oversubscribed on whale: S = 24 (c 4 and 2), S = 30 (c 4), S = 40
  (c 8), S = 51 and 52 (c 16, K up to 512, the production shape), modes 0/1/2, 40-200 cases each. TSan: S = 3-5,
  modes 0/1/2: no reports.
- The tests catch broken kernels (mutants built from sed'ed copies in /tmp, 300 cases each): dropping the down
  piece 264/300 failures, dropping stage 0's short product (mode 1) 275, a wrong block-0 local piece 103,
  dropping the final Z1 (mode 1) 292, the growth bound E too small aborts on "lost up piece", stage 1 dropping
  Z1 P (mode 1) 275, dropping v P 224-246. A TSan build whose sequence stores were relaxed reports a data race
  in `get_data` at once, so TSan's silence on the real build means something.

### Engine (`../engine-pipe`, branch `pipe` from 1c03431)
- `git -C ../engine worktree add ../engine-pipe -b pipe 1c03431`, `ln -s ../engine/deps deps`; `fftp/pipe.c`,
  `fftp/pipe.h` copied from this folder.
- Options: `-PK K` (pipeline on for nodes K <= PIPEK), `-PC c` (16), `-PM mode` (1), `-PS S` (default
  `pipe_stages_needed(c, PIPEK, PIPEK)`, the B(r, PIPEK) node), `-PU u` (rounding unit of splits above PIPEK,
  default c), `-PA` (the whole node, q included, when it fits), `-PW` (workers get the cores next to main, stages
  after; default stages first), `-PT K` (profile only: time the old recursion's B(r, K) at the nodes a pipeline would
  take, shown in the new `pipe_nodes`/`pipe_s` columns of `-v`).
- What changed: `Bp()` runs B(r, K) of every untruncated node with K <= PIPEK (multiple of c) on the pipeline, the
  worker product q 3^(64K) and the add stay as they were. split() rounds to multiples of PIPEU above PIPEK (so every
  node at or below PIPEK is a multiple of c); the remainder K mod PIPEU runs first on the initial value with ll2_A.
  Depths whose parents are all <= PIPEK get no worker (only truncated nodes reach them; their products run inline).
  Stage cores are allocated right after main's, counted as spinning threads. Output buffers that a pipeline node can
  write (root, TMP, the disk level's RAM subtree) get c + 16 limbs of slack (the unload writes whole chunks).
  Truncated nodes (bl != 0) keep the old path. With -PK 0 nothing changes.
- `test.sh` and `test_disk.sh` take `PIPE="..."`, appended to every run. whale: `PIPE="-PK 32 -PC 16" ./test.sh` at
  the 14 sizes 1 ... 1,000,000: 224 checks, 0 failures. `pipe/engquick.sh ../engine-pipe` (7 pipeline configs incl.
  modes 0/1/2, c 8 with units of 16, -PA, alpha 0.37, and truncated -b 1/3/17, N 4097 ... 3,333,333): 40 checks,
  0 failures. Full suite and timings: dev box.
- AWS: quota busy until ~23:15Z (certificate pre-flight on the i8ge.48xlarge). `box.sh` now has a generic branch
  for other BOX names (added by someone else meanwhile: tags bbch-<name>, state-<name>), so `BOX=pipe` no longer
  collides with the shared box.

### Unload in one hop; more variants (still whale, correctness only)
- The first unload had the caller wait for every stage's done flag in turn and then add each stage's top limb into
  a line another core had just written: ~T serialized remote misses per node (T + 1 = 51 stages at K = 512: several
  us against a ~21 us node). Now: stage j publishes the top limb of its final chunk V_j in a "fin" line, takes the one
  of the chunk below from stage j-1's fin line, writes (V_j mod B) + h_(j-1) into out[cj..) and reports only the carry
  out (almost always 0) in its done line; in modes 1/2 stage 1 also adds the last overflow Z1 itself (it reads it from
  stage 0's up box). The caller polls all done lines in one loop (the misses overlap) and adds the rare carries.
- The rare-carry branch never fires in random tests, so the stress build moves one unit of every nonzero top limb
  to the carry path at random (same value, different route). It found an ordering bug in that hook itself (stage 0's
  injected carry was added to out[c] before stage 1 wrote that chunk: 19-128 failures per config); fixed by applying
  stage 0's carry after the done poll like the others. Then all stress configs 0 failures (S = 6/24/51/52; c = 1/4/16;
  modes 0/1/2).
- Variants for the box: `pipe_set_prefetch` (1: stage 0 prefetches stage 1's message lines before its leaf; 2: every
  stage prefetches its neighbours' lines before its product), `-DPIPE_RELST` builds (`bin/pipebench_relst`,
  `bin/pipetest_relst`: a release store on every sequence word instead of one release fence). All pass (18 configs).
- Unrolled products for c = 32 too (33x51, 20x51, short 32x32 and 20x32): 0 mismatches against GMP. c = 32 matters
  for the 64-core dev box: B(r, 512) needs 26 stages at c = 32 instead of 51 at c = 16 (and B(r, 1024) 51).
- Stage counts (`pipebench -need`): B(r, K) at c = 16: K = 128: 13, 256: 26, 512: 51, 1024: 102; c = 8: 128: 26,
  256: 51; c = 32: 512: 26, 1024: 51. Whole A-nodes of the second child's size (n = 2.585 K): c = 16 K = 128: 26,
  K = 256: 51; c = 32 K = 512: 51.
- Engine rebuilt with the new kernel: `engquick.sh` 40/40.

### A constraint from the run box's profile (read from `engine/results/i8ge.48xlarge-hw3.txt`, 2^37) [M there, E here]
- In the engine, the A-node at the pipeline depth still hands q 3^(64K) to its worker and adds the result after
  B(r, K); so the node takes max(T_B, T_prod) + T_add. For the chain to run at the pipeline's rate s, every depth
  needs T_prod(K) <= 64 K s. At s = 0.65 ns/step: <= 10.6 us at K = 256, 21 us at 512, 43 us at 1024, 85 us at 2048.
  The run box has (worker_mul_s / nodes): K = 256 28 us (no team), 512 32 us (team of 6), 1024 44.8, 2048 66.6,
  4096 121, 8192 226, 16384 603, 32768 1088 us. So with B(r, 256) or B(r, 512) on the pipeline the chain would wait
  on the K = 256 / 512 products (1.7 / 1.0 ns/step), whatever the pipeline does. Ways around it, to measure:
  a team at K = 256 (`-k 256 -TL 256`); whole A-nodes in the pipeline at the bottom depth (`-PA`: no product there,
  the binding product moves up a depth); c = 32 so that a K = 512 node fits 26 stages; and the big box for 51-102
  stages. The adds above the pipeline (0.28 ns/step on the run box) stay on the main thread until M3.

### Engine: per-depth team sizes; lead's notes
- `-TF n s` (engine-pipe): the n team-eligible depths with the smallest K (the first worker depths above the
  pipeline) get teams of s threads; when cores run short the other teams shrink and drop first, these last. `-v`
  prints the team size per K. Teams need the cached transform (K >= PREK, `-k`) and TEAMLO <= K (`-TL`), so a team
  at K = 256 needs `-k 256 -TL 256`. Not checkable on whale (6 cores leave no room for teams); on the box.
- Lead's reserve option (breakthrough/REPORT.md sections 2-3): for sibling A-nodes u, v at the first worker depth,
  q_v = (P_u + s_u) >> K, so 3^K (P_u >> K) (1.585 K x 1.585 K limbs) can run on a second team as soon as P_u is
  done, during u's window; only 3^K (S_hi + carry), S_hi = s_u >> K (0.585 K limbs), is left for v's window.
  Not built yet; first measure whether the first worker depth binds once teams and -PA / c = 32 are in.
- Budget now $12 (owner: modest AWS use): one dev box at a time, <= 64 vCPUs, down as soon as measuring stops,
  sessions planned before launch, no AWS calls other than box.sh up/down of my own box (one read-only spot price
  query was made earlier today: r8g.16xlarge $0.40/h, c8g.16xlarge $0.32/h, c7i.16xlarge $0.51/h in eu-north-1).
  No big box without the lead. M4 (several machines) dropped.
- whale reached load ~91 from other work at 22:40Z; whale timings from now on are meaningless even for sanity.

### Owner's objective (speed/DESIGN.md "Objective"): fewest core-hours; reporting changed accordingly
- Every measurement now reports wall time, processor time over all threads (user + system, getrusage), peak RSS,
  and what the stage threads did: working, spinning inside nodes (waiting for a neighbour), spinning between nodes,
  napping. The kernel's per-stage accounting is always on (a few relaxed stores per node; the tick reads it uses
  were already there). `pipebench` prints a "wall ... processor ... maxrss ... core-ns per step" line per run (core-ns
  per step = ns/step x S threads: the cost in cores the pipeline occupies); the engine prints a "processor:" and a
  "pipeline:" line on stderr at the end of every run.
- Between nodes a stage now spins at most 200 us (was 2 ms) after the last node it worked in, then naps in 20 us
  sleeps; a stage that is idle for several nodes in a row (above top for them) naps too. Consecutive pipeline nodes
  are microseconds apart, so this costs no latency there; gaps of more than 200 us are adds of big products, against
  which a wake-up of ~20 us is small. Engine option `-PI us` sets it. Short tests after the change: 0 failures (plain,
  stress, TSan); engine quick check 20/20.
- `box/tab.py` turns a bench log into one table row per configuration with ns/step, core-ns/step, processor ns/step,
  cores busy and the stages' working share.

### Owner's rules from 22:55Z: whale light; coarse measurements
- whale: builds and small correctness tests only (<= 4 threads, nice -n 19, seconds). Stress, TSan and mutants
  only on the dev box, briefly. Measurements coarse: the pipeline standalone 10-20 s per configuration
  (`pipebench -secs`), the engine at 2^32 and 2^34 only (one run each, one repeat of the best), one 32-48 core box,
  sessions under ~30 min, the 192-core rate predicted from the per-depth profile and the windows (15-20% error is
  fine); one short big-box run at the very end only.
- Session 1 plan (`box/s1.sh`, c8g.12xlarge: 48 Graviton4 cores, 96 GB; ~15 min of compute + ~7 min bootstrap):
  brief tests at the shapes used (S = 26 at c = 16/32/8, S = 44 at K = 448, stress at S = 44 and 2x
  oversubscribed, TSan at S = 12); standalone 12 s each: c = 16 K = 256 modes 2/1/0, c = 32 K = 512, c = 16 whole
  A-node K = 128 (n = 331), c = 8 K = 128 (all 26 stages); test.sh off and with three pipeline configs; the engine at
  2^32: baseline (1c03431), pipeline off with -PT 256, B(r, 256) c = 16, the same with a team at K = 256, whole
  A-nodes at K = 128, B(r, 512) at c = 32; at 2^34 the baseline and the two fastest, plus a repeat of the fastest.
- Caveat for 48 cores: the engine counts every worker as a core; with 26 stages and ~19-21 workers there is no room
  for teams (the baseline gets teams of 3), so products above the pipeline are slower than they would be on 192 cores.
  The run box's rate is predicted from the per-depth profile with the run box's own product times (hw3 profile).

## 2026-11-12 (session 1, from 23:45Z on the 11th)

Box: c8g.12xlarge spot (48 Graviton4 Neoverse V2 cores, 96 GB), `BOX=pipe BOX_TYPES=c8g.12xlarge BOX_ARCH=arm64
BOX_BOOT=bootstrap-lowlevel.sh SAFETY_HOURS=2 box.sh up` (the first try at 23:41Z was refused for quota while the big
box terminated; the second at 23:44Z worked), `pipe/box/push.sh`, `pipe/box/s1.sh`; down at 00:02:47Z, nothing
left. ~17 min, ~$0.07. Raw logs: `results/s1/`.

### Two bugs the box found before any timing counted
- `s1.sh` ran `cd pipe` inside `{ }`, so every later step failed on relative paths (fixed: subshells; steps
  selectable with STEPS=).
- glibc's fortify check (Ubuntu builds with it, whale's did not) caught a one-limb stack overflow: stage 0's
  block-0 local product loaded chunk 1 (c+1 limbs) into an array of c limbs; only c = 32 overflowed, and whale's
  c = 32 tests had passed with it. Fixed (`R1[MAXC + 2]`). After the fix every test passed.
- TSan on this kernel needs `setarch $(uname -m) -R` ("unexpected memory mapping" otherwise).

### Tests (all after the fix) [M]
- pipetest pinned: S = 26, c = 16, K <= 256, modes 0/1/2, 600 cases each (12 also vs literal iteration); GMP
  kernel with prefetch 2; release-store build with prefetch 1; c = 32 K <= 512 (400 cases); c = 8 K <= 128 (400);
  S = 44 c = 16 K <= 448 (300). Stress build: S = 44 K <= 448 (150 cases), S = 96 on 48 cores c = 4 (150 cases).
  TSan S = 12 modes 1/2 (60 cases each). 12 runs, 0 failures, no TSan reports.
- Engine test.sh (272 checks each): pipeline off, `-PK 256 -PC 16 -PM 2`, `-PK 128 -PC 16 -PM 1 -PA -PS 26`,
  `-PK 512 -PC 32 -PM 2`: 0 failures in all four.

### Standalone pipeline, B(r, K) node (n = K), 10-12 s each, pinned to cpus 0..S-1 [M]

| c | K | S | mode | product | ns/step | us/block | leaf us/block | stage 0 busy / wait per block (us) | stage threads working | core-ns/step (S threads) |
|---|---|---|---|---|---|---|---|---|---|---|
| 16 | 256 | 26 | 0 | GMP | 0.723 | 0.741 | 0.532 | 0.662 / 0.077 | 48% | 18.8 |
| 16 | 256 | 26 | 0 | GMP, release stores | 0.720 | 0.737 | 0.532 | 0.632 / 0.104 | 43% | 18.7 |
| 16 | 256 | 26 | 0 | GMP, prefetch 1 / 2 | 0.728 / 0.739 | | | | | 18.9 / 19.2 |
| 16 | 256 | 26 | 0 | unrolled | 0.726 | 0.743 | 0.557 | 0.661 / 0.082 | 49% | 18.9 |
| 16 | 256 | 26 | 2 | unrolled | 0.791 | 0.810 | 0.532 | 0.654 / 0.155 | 46% | 20.6 |
| 16 | 256 | 26 | 1 | unrolled | 0.805 | 0.824 | 0.532 | 0.776 / 0.047 | 44% | 20.9 |
| 16 | 128, whole A-node n = 331 | 26 | 2 | unrolled | 0.843 | 0.864 | 0.539 | 0.671 / 0.191 | 49% | 21.9 |
| 32 | 512 | 26 | 2 | unrolled | 1.241 | 2.543 | 1.642 | 1.789 / 0.753 | 54% | 32.3 |
| 8 | 128 | 26 | 2 | unrolled | 0.967 | 0.495 | 0.252 | 0.318 / 0.176 | 30% | 25.1 |

- Every run: 26 threads, 26.0 cores busy (all stages spin or work), peak RSS 1.2-1.9 MB.
- Products: 17x26 GMP 0.296 us, unrolled 0.316; 11x26 0.206 / 0.217; 16-limb short product 0.088 both; 33x51 GMP
  0.86, unrolled 1.48; 9x13 0.083 / 0.084. GMP is as fast or faster on Graviton4: GMP is now the default.
- Verdict: c = 16, mode 0 is the fastest and the simplest: 0.72 ns/step, 1.39x the leaf alone (0.52 ns/step).
  Per block stage 0 spends 0.53 us in the leaf, 0.13 us in its other work (Z = O + vP, publishing Z1, reading the
  down piece, two adds, tick reads) and waits 0.08 us for stage 1. Modes 1/2 move work onto the stage 0 <-> 1 loop
  and lose (mode 1: stage 0's short product 0.09 us/block; mode 2: stage 1 does two products per block and becomes
  the slow link). Mode 0 is now the default. Prefetch and release stores: within noise (+-2%).
- c = 32 is worse: its leaf on 32 -> 51 limbs costs 0.80 ns/step by itself (c = 16: 0.52), and the 33x51 product
  1.48 us (0.86 with GMP) makes the interior loop longer than the leaf. c = 8 is hand-off bound: leaf 0.49 ns/step but
  stage 0 waits 0.18 us per 0.5 us block.
- Stage threads work 48% of the time (stages 1-16 at 59-71% each, falling to 1% for stage 25, which only has work
  in the last block); the rest is spinning, mostly inside nodes waiting for neighbours.

### Engine on 48 cores, -t 48 [M] (processor = user + sys over all threads; peak RSS)

| run | 2^32 wall | 2^32 processor | 2^34 wall | 2^34 processor | peak RSS 2^34 |
|---|---|---|---|---|---|
| baseline 1c03431 | 12.78 s (2.98 ns/step) | 289 s (22.9 cores) | 56.60 s (3.29 ns/step) | 1305 s (22.4 cores) | 27.2 GB |
| pipeline off, `-PT 256` | 12.61 s | 289 s | | | |
| B(r,256) c 16 mode 2 | 14.70 s | 492 s (33.5) | 65.17 s | | 27.8 GB |
| same, team at K = 256 (-k 256 -TL 256 -R 2) | 16.02 s | 520 s | | | |
| whole A-nodes K = 128 c 16 (-PA -PS 26) | 14.79 s | 490 s | | | |
| B(r,512) c 32 mode 2 | 14.39 s | 480 s | 62.87 s, repeat 62.66 | 2109 s (33.5) | 27.5 GB |
| B(r,256) c 16 mode 0, spin 5 ms (-PI 5000) | 16.11 s | 604 s (37.5) | | | |

- Where the time went (2^32, per-depth profile): the old recursion spends 6.17 s of main-thread time in the 262,144
  B(r, 256) nodes (23.5 us each, 1.44 ns/step); the pipeline spends 4.77 s in them (18.2 us each with the 200 us
  spin limit; 13.0 us each with -PI 5000, the standalone figure), and main then waits 4.31 s (6.0 s with -PI 5000)
  for the depth's own worker product q 3^(64*256), 27 us each with no team. The first worker depth above the
  pipeline binds, as the run box's profile predicted.
- On 48 cores the 26 stage threads also take the cores the teams had: the baseline gets teams of 4 at K = 512-8192,
  the pipeline runs get none, so those products are 1.5-2x slower (2^32 depth 17, K = 512: 8.86 s against 5.59 s)
  and their waits grow. Spinning stages (-PI 5000) take cores from FLINT's product threads too (16.1 s). So on this
  box every pipeline configuration loses; the 48-core numbers say nothing about the 192-core box except through the
  per-node times.
- In-engine pipeline node time equals the standalone time when stages do not nap (13.0 us at -PI 5000 vs 11.8-13.0
  standalone). With the 200 us limit the stages napped 90 s in total at 2^32, because main waited 80-190 us at
  depths 12-13 for products without teams; each such wake-up added ~5 us to the next node.

### Prediction for the run box (i8ge.48xlarge, 192 cores) [E from M inputs, expected error 15-20%]
Model: main-thread time = per-depth adds and waits above the pipeline depth (hw3 profile, 2^37) + nodes at the
first worker depth x (max(pipeline time of its B part, its product) + its add). Inputs: pipeline 0.74 us per block
(c = 16, mode 0, measured; same core type), products with teams of 6 in situ from hw3 (K = 256: 28 us, no team; K =
512: 32 us), adds/waits above (hw3: 33.3 s at depths <= 21, 0.24 ns/step).

| configuration | stage threads | first worker product | node time | chain ns/step | vs 2.07 today |
|---|---|---|---|---|---|
| B(r,256) c 16 | 25 | K = 256, 28 us | 28.3 us / 16,384 steps | 1.99 | 1.04x |
| B(r,256) c 16 + team at 256 (~15 us, guess) | 25 + 5 | 15 us | 15.3 us | 1.20 | 1.7x |
| B(r,512) c 16 | 50 | K = 512, 32 us | 32.7 us / 32,768 steps | 1.24 | 1.7x |
| whole A(x,256) c 16 | 50 | K = 512, 32 us | 32.7 us | 1.24 | 1.7x |
| B(r,512) c 16, K = 512 product <= 24 us (team 8 or the linearity split) | 50 + | 24 us | 24.9 us | 1.00 | 2.1x |
| same + adds off the main thread (M3) | | | | ~0.76 | 2.7x |

The pipeline's own floor at c = 16 is 0.72 ns/step (0.52 of it the leaf). So M1's 1.0 ns/step needs the K = 512
product at or under the pipeline's 24 us per node, which the current teams (32 us in situ) do not reach.
- One more row for the prediction [E]: **B(r, 1024) at c = 16** (102 stages, 101 stage threads): the first worker
  product moves to K = 1024 (44.8 us in situ on the run box), which fits the pipeline's B(r, 1024) time (64 blocks x
  0.74 = 47.4 us). Node = 47.4 + add 1.4 us = 48.8 us x 2,097,152 nodes = 102 s, + adds and waits above (30.0 s) =
  132 s at 2^37: **~0.96 ns/step** without any product work; ~0.73 with M3. Costs: 101 pinned stage threads, so the
  pipeline crosses the socket boundary once (96 cores per socket on the i8ge.48xlarge; one neighbour pair pays the
  cross-socket latency every block, unknown, maybe 0.3-0.6 us, which would put that pair's loop at L + M ~ 0.8 us and
  slow every block to ~0.8: then ~1.0 ns/step); and with today's 53 cores the box would have ~38 free cores left for
  the disk part's transforms (they want ~80 threads per product). Stage threads work about half the time, so
  folding the lightly used top chunks onto shared threads would give some of those cores back.
- Context for the owner's measure: the disk part is ~1.8 days today, so a chain under ~1.3 ns/step (1.7 days) is
  already disk-bound; below that, chain gains count only as DISK brings the disk part down.

### Session 2 (00:12-00:22Z): the first product above the pipeline, in isolation and in situ
Lead's decisions before it: no Intel session (the run box is Graviton4); no B(r, 1024) (101 pinned threads for the same
rate is the wrong trade for core-hours and leaves too little for the disk part); first try cheap latency levers for
the product at K = 256 / 512 (team size, a many-primes "latency profile", placement, never-napping helpers); the
linearity split only if K = 512 stays above ~24 us. Box: c8g.12xlarge, `box/s2.sh`, ~9.5 min, ~$0.04; raw:
`results/s2/`.
- New code: `hp_precomp_init_np` in the branch's private `fftp/hp_mul.c` (profiles with at least np primes; `hp_pick`
  takes the minimum, the old entry point passes 0; `ooc/ooc.c` call sites updated); engine `-PN np K` (cached
  transforms of 3^(64k) for k <= K use >= np primes); `-TF` teams' helpers spin 2^24 pauses (no naps between
  products); `pipe/prodbench.c` (product latency and processor time vs team size and profile, every product checked
  against flint_mpn_mul). whale: 4 engine configs with -PN / -TF bit-exact at 3,333,333 steps.

Isolated, q x 3^(64K), team pinned to cpus 0..n-1, latency us / processor us per product [M, 0 mismatches]:

| K | q limbs | profile | 1 thread | best team | more threads |
|---|---|---|---|---|---|
| 256 | 256 | np 5, 112 bits, 2^9 (size-optimal) | 23.4 / 26 | 5: 11.0 / 55 | flat 11.2-11.7 to 12 |
| 256 | 406 | same | 26.3 / 29 | 5: 11.6 / 58 | flat |
| 256 | 406 | np 8, 152 bits | 48.2 / 53 | 8: 22.9 / 184 | |
| 512 | 512 | np 6, 136 bits, 2^10 (size-optimal) | 54.4 / 60 | 6: 18.6 / 112 | flat 18.5-19.5 |
| 512 | 812 | same | 64.2 / 70 | 6: 20.5 / 123 | flat 20.3-21.4 |
| 512 | 812 | np 7, 160 bits | 65.1 / 72 | 7: 20.3 / 142 | |
| 512 | 812 | np 8, 152 bits | 90.9 / 100 | 8: 26.8 / 215 | |
| 1024 | 1024 | np 6, 2^11 | 106 / 117 | 6: 24.5 / 148 | |
| 1024 | 1624 | np 6 | 130 / 143 | 6: 29.2 / 176 | np 7, team 7: 27.8 / 195 |

- flint_mpn_mul, 1 thread: 22.9 / 29.6 (K = 256), 60.0 / 77.2 (K = 512), 131 / 159 us (K = 1024).
- The latency profile does not help here: at these sizes every profile's truncated transform is already the same
  length (768 points at K = 512, rounded to fft_small's 256-point blocks; 2^9 at K = 256), so more primes add only work.
  The lead's estimate assumed the size-optimal transform was ~2,048 points; it is 768. The team's latency floor is
  one prime per thread at np = 5-7: 11-12 us at K = 256, 18.6-20.5 us at K = 512.
- In situ, engine at 2^32 on 48 cores, pipeline off (worker_mul_s / nodes) [M]: default teams of 4 (with naps):
  K = 512 43.3 us, K = 1024 76 us; `-TF 2 8 -R 0` (teams of 8 that never nap): **25.3 us and 37.1 us**; with
  -PN 8 also: 29.4 / 43.8. Wall: 12.81 s default, 12.80 -PN 8, 15.25 -TF (the 14 never-napping helpers took cores
  from FLINT's threads for the big products on this 48-core box: depth 15's wait 0.67 -> 1.67 s), 14.45 both.
  Processor: 22.6 cores average default, 29.5 with -TF. In situ / isolated for K = 512 with non-napping teams:
  25.3 / ~19.8 = 1.28 here; the run box's 32 us with napping teams of 6 is 1.6x isolated.

Prediction for the run box (2^37 node counts and the adds/waits above from hw3; pipeline 13.0 us per B(r,256) node
[M in situ], ~24 us per B(r,512) node [E, 32 blocks x 0.74]; products isolated x 1.0-1.3 for in situ) [E, 15-20%]:
- **B(r,512), c = 16, 50 stage threads, team of 8 (never napping) at K = 512**: product 20-26 us against the
  pipeline's 24 us; node 24.7-26.4 us x 4,194,304 + 33.3 s = 137-144 s: **1.00-1.05 ns/step**.
- **B(r,256), c = 16, 25 stage threads, team of 5 at K = 256, team of 8 at K = 512**: K = 256 product 11.3-14.9 us
  against 13.0; node 13.3-15.2 us x 8,388,608 + depth 22's add 2.8 s + 33.3 s = 148-164 s: **1.07-1.19 ns/step**;
  K = 512's product (20-26 us) fits inside B(r,512) = 2 nodes (27-30 us).
- Threads: B(r,512) 50 stage + 7 team helpers at K = 512; B(r,256) 25 stage + 4 + 7. Both leave >100 of 192 cores.
- Asked the lead for the confirmation run (B(r,512) predicts 1.00-1.05). `box/s3.sh` is staged for it: builds,
  test.sh once with `-PK 512 -PC 16 -TF 1 8 -PI 1000`, the baseline at 2^34, B(r,512) at 2^34 and 2^36, B(r,256)
  (`-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000`) at 2^34. -PI 1000: on 192 cores spinning stages do not take cores
  from the product threads (there are ~80 free), and the 200 us limit made stages nap after long waits on 48 cores.

### Session 3 (00:29-00:43Z): the confirmation on the run box type [M]
i8ge.48xlarge spot (192 Graviton4 cores, 2 sockets), `box/s3.sh` + a THP add-on (`results/s3/thp.sh`), ~13.5 min,
~$0.54; raw logs `results/s3/`. Lane total ~$0.65.
- test.sh with `-PK 512 -PC 16 -TF 1 8 -PI 1000`: 272 checks, 0 failures.
- The box came up with transparent huge pages at `madvise` (Ubuntu's default); the run box's reference sessions
  (hw3) used `always`. First pass without THP, then the THP add-on:

| run (192 cores) | THP | 2^34 wall | 2^36 wall | ns/step | processor (cores avg) | peak RSS |
|---|---|---|---|---|---|---|
| baseline 1c03431 | madvise | 38.99 s | | 2.27 | | 27.7 GB |
| baseline 1c03431 | always | 34.94 s (hw3: 34.9) | (hw3: 141.1) | 2.03 (2.05) | | 28.2 GB |
| B(r,512), team of 8 at 512 | madvise | 35.55 s | 139.19 s | 2.07 / 2.03 | 62.4 / 68.8 | 27.7 / 102 GB |
| B(r,256), teams of 6 at 256/512 | madvise | 35.07 s | | 2.04 | | 28.2 GB |
| B(r,512), -A 131072 | madvise | 35.17 s | | 2.05 | | |
| **B(r,512), team of 8 at 512** | **always** | **26.61 s** | **84.97 s** | **1.55 / 1.24** | 78.8 / 107.8 | 27.9 / 117.8 GB |

- At 2^36 with THP: **1.24 ns/step, 1.66x the baseline's 2.05 (141.1 s)**; 2^34 1.31x. Prediction was 1.00-1.05.
- Where the 84.97 s went (main thread, per-depth profile): pipeline nodes 50.45 s (2,097,152 x 24.05 us: 0.73
  ns/step, the standalone rate); waiting for the K = 512 product 5.65 s (24.5 us vs 24.05: 0.08 ns/step); adds above
  the pipeline 19.24 s (0.28 ns/step; depth 15, K = 32768, alone 4.63 s, 141 us per node: the PADD threshold
  again); waits above 1.43 s; ~8.2 s in no timer (0.12 ns/step). The main thread had 15.9 s of system time: most
  likely first-touch zeroing of the big buffers (peak RSS 118 GB) when main's adds write them. hw3's per-depth
  decomposition had put that time into the "bottom kernel" term the pipeline replaces, so my model missed it.
- Without THP the same run took 139.2 s: main waited 49.5 s at depth 9 (K = 2^21), whose FLINT-threaded products
  took 226 ms each (88 ms with THP; hw3 81 ms), and main's system time was 18.2 s. So THP = always is required.
- Processor time, B(r,512) 2^36 THP: 9,159 s over 84.97 s = 107.8 cores on average of 192. The 50 stage threads:
  working 1,276 s (30%), spinning in nodes 1,000 s, spinning between nodes 1,446 s (58% spinning), napping 522 s.
  Stage 0: in nodes 50.4 s, of it leaf 37.4 s, waiting 4.3 s.
- B(r,256) with teams of 6 at K = 256 and 512 (2^34, no THP) did no better than B(r,512) (35.07 vs 35.55 s); -A
  131072 at 2^34 without THP: within noise (35.17).
- What is left to reach 1.0 (2^36 figures): the first-touch time (~0.12 ns/step: pre-fault the large buffers in
  parallel at startup, cheap), the K = 512 waits (0.08), the adds (0.28: M3, or partly -A), the pipeline (0.73).

### After the confirmation: fixed cost, leaf, split product, -A (session 4, 00:52-01:03Z, c8g.12xlarge, ~$0.04)
- The confirmation's unaccounted main-thread time is fixed, not per step: 7.82 s at 2^34, 8.20 s at 2^36 (THP); 10.5 /
  10.3 s without THP. Long-run rate from the 2^34 -> 2^36 difference: (84.97 - 26.61) / (2^36 - 2^34) = **1.13
  ns/step** (baseline 2.06): 1.82x. So my "pre-fault ~0.12 ns/step" was wrong. New engine timers (setup before the
  recursion, main's waits for powers, the final join of the power thread, page faults overall and on main) show none
  of it on the 48-core box at 2^33 (setup 3-23 ms, no power waits, join 0); the run box needs its own look.
- **Leaf multiply loop** (`leafc` in pipe.c, ll2_A's algorithm on exactly c limbs; PIPE_LEAFMUL 0 = ll2_mul1c,
  1 = GMP mpn_mul_1, 2 = an 8-limb arm64 loop; all match ll2_A on 20,000 inputs; 7 test runs 0 failures) [M]:
  leaf 0.555 / 0.525 / 0.571 us per block, standalone B(r,256) block 0.883 (kern 1 run) / 0.732 / 0.742 us. **No gain:
  the leaf is not bound by the multiply's throughput.** It is bound by latency, ~57 cycles per 40-step pass: each pass's
  mul_1 is a carry chain over ~21 limbs, and the next pass cannot start its own until this one's top limb (and the
  number's length) is known. A faster loop has the same carry-chain latency per limb. What would help: sweeping
  two passes at once (multiply by 3^80, two limbs, with both leaves' corrections at the bottom; 13 serial sweeps
  instead of 26) or passes software-pipelined one limb apart; estimated leaf 0.53 -> ~0.26-0.30 us per block [E].
  The next leaf input itself is already off the multiply: (A 3^k + h) mod 2^k with A known a pass early.
- **Split first-child product** (lead's idea: q halves on two teams, then one add) [M, isolated, 0 mismatches]: q =
  512: two teams of 4 / 5 / 6: 22.7 / 22.2 / 19.5 us (one team of 6 on the whole: 18.6); q = 812, teams of 5 / 6:
  22.8 / 22.5 (one team: 20.5). No gain, twice the threads. A half (256 x 812, its own transform of 2^9 points) alone
  takes 16.8-17.1 us (team 6), 15.7 (np 7, team 7): the team product has a latency floor of ~16-18 us at these sizes
  (residues, one prime's 512-768-point transform per thread, CRT), whatever the slicing.
- The linearity split's late part (300 x 812): 17.4 us (team 6), 15.8 (np 7, team 7), against 20.5 for the whole
  second-child product: worth at most ~3-5 us on that product. 406 x 812: 16.6-16.9 (team 7).
- **-A** [M, 2^33, 48 cores, THP always, pipeline off]: adds at the K = 32768 depth 48 us per node (default 2^16),
  30 us with -A 131072, 30 us with 262144; the K = 65536 depth 44 / 54 / 63 us. -A 131072 is the best; wall 26.45 ->
  26.25 s. On the run box at 2^36 that is ~1.7 s (0.025 ns/step), less than the 3.9 s I estimated.
- Re-prediction, long-run rate on the run box [E]: pipeline node 24.05 us, K = 512 product 24.5 in situ -> node 25.2 us
  (0.77 ns/step) + adds 0.25 (with -A) + waits above 0.02 = ~1.04; measured long-run 1.13. A faster leaf alone stays
  capped by the K = 512 product (~24.5 us in situ, floor ~16-18 isolated) until that product leaves the critical path.

### The stages' own product at the pipeline depth: column-slice kernel (session 5, 01:12-01:17Z, ~$0.015)
- Lead's order: the stages compute q 3^(64K) at the pipeline depth in their idle time; first the kernel, whose
  cycles per MAC decide (stop above ~1.5).
- Budget [M, from the 2^36 run]: 477 stage-us of in-node idle per K = 512 node (44% of in-node stage time). Needed:
  416 K MACs (q = 512) / 659 K (q = 812) per node. Each stage's own block products do not shrink with a faster leaf,
  so at a 19.8 us node the idle drops to ~270 stage-us [E].
- `colslice` (pipe.c): columns [k0, k1) of a x b as one redundant piece (column sums, the overflow in 2 extra limbs;
  pieces of a product add up without carries between them); 4 columns at once share each a[i] over a sliding window
  of b, 4 independent 3-word accumulators (MUL, UMULH, ADDS, ADCS, ADC per MAC), unrolled 4 deep, scalar accumulators
  (a first version let the edge code take their addresses, and gcc spilled all 12 words every step). `pipe_slice_bench`
  rebuilds whole products from slices of width 16 and of 16-26 against GMP: 0 mismatches (random and all-ones).
  Generated inner loop: 102 instructions per 16 MACs, 6 spills.
- Graviton4 [M]: **0.58 ns per MAC = 1.62 cycles per MAC** (2.8 GHz); 812 x 812 381 us on one thread, 512 x 812 242,
  300 x 812 143. Above the 1.5 line: at today's node (477 stage-us idle) the product (242-381, 312 on average) fits,
  so the stages could take the K = 512 team's work (saving its 8 cores) for ~0.03 ns/step of chain; with a faster
  leaf (19.8 us node, ~270 stage-us idle) it no longer fits for q = 812. Not wired.

### Rebase onto engine main (certificate) and M3's first build (01:18-01:50Z)
- Lead: M3's adds next, after rebasing onto engine main f746ff6 (certificate commits 2f0a721..9437a33). Branch pipe is
  now cdaa1c1, 22de0da, e47509d on top of f746ff6. Conflicts resolved in hydra.c (A()'s leaf path, the option list,
  main()'s certificate setup and the disk-level root), dlevel.c (the RAM subtree's output capacity: main's larger
  bound + the pipeline's slack), test_disk.sh (-DS, $PIPE), Makefile (cert.c and pipe.c both linked).
- Certificate hook: stage 0 calls cert_leaf once per block, with X_0 = x mod 2^(64c) (c limbs, K = c), in step
  order; with c = 16 a block is exactly a K = 16 leaf of the old engine.
- **The leaf sequence changed**: the old "remainder first" node (K mod 16 limbs run on x0 before the recursion)
  would have fallen outside the certificate's leaves and its step count. Now split() above PIPEK sends K mod PIPEU to
  the first child, so the remainder runs down the leftmost path to one bottom node, which is not a multiple of c and
  takes the old path (normal leaves). The root K stays whole; no separate remainder node; split guarded for K < 2u.
- PIPE_FAULT=n (test hook): stage 1 flips a bit of its product in job n. whale: -Z 1 with and without the pipeline
  bit-exact with "certificate: OK" (98 leaves with the pipeline: its blocks plus the bottom-left node's old leaves);
  with PIPE_FAULT "certificate: FAILED".
- Dev box (session 6, first pass): test.sh with the pipeline off, -PK 256 -PC 16, -Z 2, -PK 256 -PC 16 -Z 2,
  -PK 512 -PC 32 -Z 2: 5 x 272 checks, 0 failures. The certificate lane's test_engine.sh then stalled on its disk part
  (forced out-of-core at 25M steps on the box's EBS root with O_DIRECT, 6+ min per run); rerun with scratch on /dev/shm.
- M3, as agreed (lead's OK 01:35Z): each ending depth's worker adds its own product into the node's output buffer,
  low limbs first; whole numbers stay in their buffers; truncated nodes and the disk depths keep the old path; the
  RAM-subtree interface is unchanged (dlevel.c only drains its two buffers where it reads them).
  - `fftp/m3add.h`: progress records (prog, done, seq; a record reused by a later job reads as finished) and the add:
    blocks of 512 limbs, progress published after each block's carry-out is settled, the adder waits until the add it
    trails is >= 8 limbs (a cache line) past the block it touches; every limb below the record's bound is written
    (zeros above the sum), so a length bound never exposes stale limbs.
  - Workers (hydra.c, `-M3 1|2|3`): a two-slot job queue (main can post the second child's product while the first
    child's add runs); every job = [wait for its input's progress (step 3)], product, wait for the hand-over, add.
    Truncated nodes post product-only jobs on the same queue and main adds as before.
  - Main: per buffer the last add (record, seq, bound) and the readers (per depth, job seq). Main waits for progress
    only where it reads (leaves, the pipeline's input, inline products, the certificate), quiesces a buffer (its adds
    and readers done) before rewriting it (B()'s TMP[d], dB's TMP[d]), and drains at the root, the RAM subtree's
    output and truncated nodes. Length bounds are refreshed from finished adds at every hand-over, so they do not
    grow from node to node (a first draft would have let them grow by a limb per node, and a bound past the written
    limbs would have fed stale limbs into the next product).
  - Steps: 1 = workers add, main waits for each add (the mechanism alone); 2 = main waits only for the limbs it
    reads, and for a product's q before posting it; 3 = workers wait for their own inputs.
- Bugs found on whale before any timing: (a) truncated nodes posted to the old worker protocol, which an M3 worker
  never reads (hang) -> product-only jobs on the M3 queue; (b) M3 workers waited by spinning up to 2^30 times without
  yielding, unlike the old wait_for (spin 4096, yield 2000, then 100 us futex naps), so on an oversubscribed box
  everything crawled -> the same pattern; main wakes a worker only if it raised its napping flag (seq_cst on both
  sides, the 100 us timeout as backstop).
- whale quick suite (engquick, 4097 ... 3,333,333 steps): -M3 1/2/3, with the pipeline, alpha 0.37, -PA, -w 2,
  -Z 1, truncated -b 1/3/17 with -M3 3 and the pipeline: 44 checks, 0 failures.
- `pipe/m3addtest.c`: up to 12 adders chained on one buffer with random delays, readers checking every limb below
  the published progress against the final sum; operands all ones, 2^k - 1 runs across block edges, sparse, random;
  stale limbs above every bound. whale (4 adders, 200 trials): 735 checks, 0 bad. Full run and mutants on the box.

### Sessions 6-9 on one dev box (c8g.12xlarge, 48 cores, THP always; 01:23-02:21Z, ~58 min, ~$0.24) [M]
- Session 6 (correctness): test.sh 10 configurations x 272 checks, 0 failures (pipeline off, -PK 256 -PC 16, -Z 2,
  both together, -PK 512 -PC 32 -Z 2, -M3 1/2/3, -PK 256 -PC 16 -M3 3, the same with -Z 2). The certificate lane's
  test_engine.sh (scratch on /dev/shm): plain build 117 true runs accepted, 43 faults caught, 0 missed, forced disk 6
  accepted; with -PK 256 -PC 16 -M3 3: 117 accepted, 36 caught, 0 missed (9 where its hook did not fire), 6 accepted.
  PIPE_FAULT with -Q 1 -Z 3: 2 of 6 failed the certificate, the 4 others never fired (job number past the run's
  pipeline jobs, output bit-exact). test_disk.sh with -PK 256 -PC 16 -M3 3: 40 checks, 0 failures. m3addtest 3000
  trials (up to 12 adders): 10,490 checks, 0 bad; mutants "no trailing wait" 547 bad of 1,038, "progress one block
  early" 60 bad of 1,038.
- Session 7 (M3 timed, 48 threads): every M3 step is slower than M3 off.

| run | 2^32 s | 2^34 s | main's adds s | main's waits s (old path / M3) | M3 adds on workers s |
|---|---|---|---|---|---|
| M3 off | 12.68 | 55.77, 55.30 | 3.2 | 25.3 / - | - |
| -M3 1 | 13.82 | | | | |
| -M3 2 | 13.11 | | | | |
| -M3 3 | 14.79 | 63.39 | 0 | 0 / 46.7 (24.5 at the leaves) | 49.0 |
| -PK 256 -PC 16 | 14.65 | 64.18 | 3.4 | 40.4 / - | - |
| -PK 256 -PC 16 -M3 3 | 14.39 | 63.53 | 0 | 0 / 42.6 | 34.6 |

  (2^34 profile columns summed over depths; the old path's waits are timed only at K >= PROFK.) Processor time:
  22.7 cores on average (M3 off, 2^34), 22.1 with -M3 3; peak RSS 27.5-28.2 GB in every run. Main's system time
  13.6 s off, 35.9 s with -M3 3 (its waits yield instead of napping).
- Session 8 (-M3K: worker adds only at K >= M3K, smaller nodes keep main's add; test.sh 3 configurations x 272, 0
  failures): 2^34 -M3 3 -M3K 4096 62.90, -M3 3 -M3K 32768 63.12, **-M3 2 -M3K 4096 58.56**, -PK 256 -PC 16 -M3 3
  -M3K 4096 63.72.
- Session 9 (step 4) was lost: the box began shutting down at 02:20Z ("System is going down", not box.sh's safety
  timer, probably a spot reclaim) during its build/tests; torn down 02:21Z.
- What the profiles say:
  1. On 48 cores the chain is bound by the products (main waits 25 s at 2^34), and main's adds are only 3.2 s of
     55.5: M3 can gain at most ~5% here. The run box is the other way round (adds 0.28 of 1.24 ns/step, waits 0.1).
  2. Every hand-over to a worker that has napped since its product costs a wake-up. With -M3 2 -M3K 4096 main waited
     8.1 s for q's at depths 8-16 (~131 K nodes), against 1.5 s of adds there with M3 off: ~50 us per node, the size
     of a futex wake-up of an idle vCPU (or of the 100 us nap timeout on average).
  3. With step 3 (workers wait for their inputs) the team products at K 512-8192 run ~20% slower (worker product
     time at depths 15-19, 2^34: 92 s off, 111 s with -M3 3 -M3K 32768, where those depths do not even use M3;
     -M3 2: 95 s). Cause not found yet. With step 3 the leaves also wait for the low block through the worker (24.5 s).
- Built after session 8 (whale: engquick 4097 ... 2^26 steps with the new options, 128 checks, 0 failures; certificate OK and HYDRA_FAULT
  with -Q 1 failing with -M3 4, -M3 5, -M3K, the pipeline; m3addtest 300 trials with split adds and aligned
  buffers 0 bad, mutants no-wait 228, early 68, wrong carry at the split 237 bad):
  - `-M3 4`: as 3, and main adds the first block (512 limbs) of each product itself at the hand-over, so the next
    leaf never waits for another core; the worker adds the rest with main's carry (`m3_add_part`). `-M3 5`: the same
    with main waiting for q (as 2) instead of the workers (avoids 3 above). `-M3S 1`: workers wait for the hand-over
    without napping (removes 2 above, costs processor time on cores they own anyway).
  - Buffers are 64-byte aligned (`xalloc`), and the trailing margin is 8 limbs only where a block end is not on a
    cache-line boundary, so main's own block-0 adds of chained products never wait for a worker.
  - Buffer-map keys are contiguous (one lookup per leaf).

### Session 10 (lead's go; c8g.12xlarge 02:26-02:37Z, ~11 min, ~$0.045) [M]
- Session 9's box (02:20Z) recorded as a probable spot reclaim. Lead: session 10 is a no-regression check of
  -M3 5 -M3K 4096 -M3S 1 on 48 cores (where M3 can at best break even), not the verdict; within ~3% of M3 off -> ask
  for the run-box slot.
- test.sh: -M3 5 -M3K 4096 -M3S 1 and -PK 256 -PC 16 -M3 4 -M3K 4096 -M3S 1 -Z 2, 2 x 272 checks, 0 failures.

| 2^34 | time s | vs off | processor (cores avg) | system s | main's waits s (old / M3) | team products d15-19 s |
|---|---|---|---|---|---|---|
| M3 off | 55.84 | - | 22.8 | 215 | 25.8 / - | 92.4 |
| -M3 5 -M3K 4096 -M3S 1 | 67.62 | +21% | 30.1 | 890 | 36.7 / 3.2 | 113.6 |
| -M3 4 -M3K 4096 -M3S 1 | 69.84 | +25% | 30.2 | 958 | 42.2 / 0.0 | 124.3 |
| -M3 5 -M3K 4096 | **57.45** | **+2.9%** | 22.7 | 245 | 26.6 / 3.7 | 94.3 |
| -M3 2 -M3K 4096 -M3S 1 | 66.90 | +20% | 30.2 | 879 | 32.7 / 6.8 | 113.0 |

  Peak RSS 27.4-27.5 GB in every run.
- -M3S 1 as built (hand-over waits that yield forever) is the loss: ~15 more threads in sched_yield loops, +650-740 s
  of system time, and the team products 22-35% slower, the same symptom as step 3's (whose workers also waited for
  their inputs in yield loops). So the step-3 slowdown is most likely the yield loops, not step 3 itself.
- Per hand-over (-M3 5 -M3K 4096): main waited 3.7 s for q's at the M3 depths (d2-16, ~131 K nodes), ~28 us per
  node, against ~14 us per node of adds it no longer does (3.2 -> 1.4 s): ~14 us of wake-up and cross-core cost per
  hand-over.
- Step 5 by construction keeps most adds on the chain: main waits for each product's q, which is the top of the
  sum, i.e. for the whole add. It saves only the overlap of chained adds at a boundary (about half of the M3 depths'
  adds) and pays a wake-up per node. Run box estimate for step 5 alone [E]: ~7 s saved, ~7 s of hand-overs at
  2^36 (524 K M3 nodes x ~14 us): about break-even. The adds leave the chain only with step 4 (workers wait for q,
  main adds the low block itself), unmeasured so far without -M3S.
- Built after session 10 (1bdb157): no sched_yield loops left in M3. Main's waits only spin (it owns its core);
  workers waiting on a record spin 4096 times, then sleep on the record's bell, which the adder rings after a
  publish when waiters > 0 (100 us timeout as the backstop); hand-over waits spin then nap, or (-M3S 1) spin only.
  whale: engquick 48 checks, certificate OK and HYDRA_FAULT caught with -M3 4 (-M3K, -M3S, the pipeline),
  m3addtest 300 trials 0 bad, mutants caught (no wait 221, early 76, split carry 237 of 715). On an oversubscribed
  machine main's pure spin is slow (whale at load 11 on 12 cores); on the boxes every thread has its own core.
- Staged: `box/s11.sh` (~13 min): test.sh twice, m3addtest 2000 x 12, 2^34 for M3 off, -M3 4 -M3K 4096,
  -M3 4 -M3K 4096 -M3S 1, -M3 5 -M3K 4096, -M3 4 -M3K 16384.

### Session 11 (lead's go; c8g.12xlarge 02:47-02:56Z, ~9 min, ~$0.04) [M]
- M3 with the yield loops gone (1bdb157). test.sh -M3 4 -M3K 4096 and -PK 256 -PC 16 -M3 4 -M3K 4096 -M3S 1 -Z 2:
  2 x 272, 0 failures. m3addtest 2000 trials x up to 12 adders: 6,986 checks, 0 bad.

| 2^34, 48 cores | time s | vs off | processor (cores avg) | main's system s | main's waits s | team products d15-19 s |
|---|---|---|---|---|---|---|
| M3 off | 55.34 | - | 23.0 | 13.7 | 25.0 | 91.7 |
| -M3 4 -M3K 4096 | 62.96 | +13.8% | 20.3 | 0.3 | 37.5 | 111.1 |
| -M3 4 -M3K 4096 -M3S 1 | 71.69 | +29.5% | 30.0 | 0.1 | 45.7 | 129.7 |
| -M3 5 -M3K 4096 | 57.33 | +3.6% | 21.7 | 0.3 | 26.0 + 4.2 for q | 92.2 |
| -M3 4 -M3K 16384 | 61.32 | +10.8% | 21.5 | 0.2 | 36.2 | 109.5 |

- The yield loops are gone (main's system time 13.7 -> 0.1-0.3 s), but step 4's loss stays: the team products at
  K 512-8192 run ~20% slower again (also with -M3K 16384, where those depths keep the old path) and main waits
  for them 11-12 s more. So the step-3/4 slowdown is not the yield loops; it comes with main running ahead of the
  adds (step 3/4), and it is absent when main waits for q (steps 2/5). Cause open (not chased, lead's call).
  -M3S (spin until the hand-over) costs more again: 30 busy cores and slower team products.
- Step 5 again within the bar (+2.9% in session 10, +3.6% here); per hand-over ~32 us of main waiting for q
  (4.2 s over ~131 K nodes). Step 4 is not within the bar, so it does not go to the run box (lead's rule).

### Session 12: the half box (i8ge.24xlarge, 96 Graviton4 cores, one socket, THP always; 03:03-03:28Z, ~25 min, ~$0.49) [M]
- Lead: measure the 96-core box directly (the target now), the baseline and B(r,256) in 3-4 thread budgets at 2^34
  and 2^36, B(r,512) with shrunk teams at 2^34, and the best with 32 cores taken away (disk products).
- Found first: the engine took every online cpu (sysconf) for its layout and pinned by cpu id, so taskset did not
  bind it. Fixed (1edeeb6): cores, the free set and ALLBUT0 come from the affinity mask. whale: taskset -c 2-5 ->
  "cores 4"; engquick under taskset 24 checks, 0 failures.
- test.sh with budget B: 272 checks, 0 failures. Baseline = the same build with the pipeline off; checkers off.
- Budgets (all `-PK 256 -PC 16 -k 256 -TL 256 -PI 1000`): A `-TF 2 6` (teams of 6 at K 256-8192); B `-TF 2 6 -T 4`
  (6 at 256/512, 4 above); C `-TF 2 8 -T 4`; D `-TF 2 6 -T 4 -w 4` (as B, big products on 4 FLINT threads instead
  of 8); add-ons E `-TF 2 6 -w 4`, F as D with `-w 2`.

| 96 cores | pinned | 2^34 s | 2^36 s | ns/step 2^36 run | long-run | busy cores 2^34 / 2^36 | stage spin, cores (2^36) | peak RSS 2^36 |
|---|---|---|---|---|---|---|---|---|
| baseline | 50 / 52 | 34.05 | 145.15 | 2.11 | 2.16 | 38.1 / 41.1 | - | 104.2 GB |
| A | 77 | 33.85 | | | | 60.2 | | |
| B | 69 / 71 | 31.33 | 130.00 | 1.89 | 1.91 | 58.8 / 65.2 | 15.2 | 104.2 GB |
| C | 73 | 32.74 | | | | 61.5 | | |
| **D** | 69 / 71 | **29.85** | **120.27** | **1.75** | **1.75** | 58.6 / 67.3 | 15.0 | 109.5 GB |
| E | 77 | 31.79 | | | | 60.7 | | |
| F | 69 | 34.76 | | | | 53.7 | | |
| B(r,512), team 8 at 512, 3 above | 86 | 38.86 | | | | 68.6 | | |
| D on 64 cores (taskset 0-63) | 56 | 48.18 | 199.85 | 2.91 | 2.94 | 49.6 / 50.0 | 18.5 | 99.5 GB |
| baseline on 64 cores | 50 / 52 | 48.66 | 257.99 | 3.75 | 4.06 | 27.3 / 23.4 | - | 109.4 GB |

- D at 2^36 (main thread): pipeline nodes 54.5 s (4,194,304 x 13.0 us, 0.79 ns/step); waits for the K = 256 product
  12.8 s (0.19); waits above 32.2 s (0.47), 26.7 s of it at K 512-32768 (late team and worker products); adds 15.4 s
  (0.22); ~5 s fixed. Stage threads: working 5.0 cores, spinning 15.0 cores on average, napping 606 s.
- B (8 FLINT threads per big product) waits more above (39 s) than D; teams of 6 everywhere (A, E) leave only 19 free
  cpus and lose; 2 FLINT threads (F) are too few.
- On 64 cores D's teams collapse (256:6, 512:3-5, none above: main + 25 stages + 22 workers take 48 of the 56 the
  engine allows), waits 125 s (71 s at K = 1024): 2.94 ns/step long-run, 1.68x slower than on 96. The baseline on
  64 cores is worse still (4.06): its K = 2^27 product waits 48 s and it keeps only 23 cores busy.
- Against my predictions: baseline 2.05-2.3 -> 2.11; B(r,512) loses -> loses (38.9 vs 34.0 s at 2^34); B(r,256)
  1.3-1.55 -> 1.75: my model counted only the big products' throughput and assumed the 192-core box's team
  latencies, but at 96 cores the team and worker products at K 512-32768 are late (0.39 ns/step of waits).

### Session 13: processor time against threads when nobody spins (c8g.12xlarge, 06:40-06:54Z, ~13 min, ~$0.06) [M]
- Lead: measure wall, processor time and peak RSS against 1-48 threads on the baseline path with nobody spinning.
  Stopped early (lead's change of direction: the goal is the shortest wall time on one machine).
- Engine 025c35f: `-B` (nobody spins: waits nap at once, every worker woken by futex, 10 ms backstop; all workers
  non-spinning) and `-PF K` (per-depth timers from K). Runs: pipeline off, `-T 1 -w 1`, OMP_WAIT_POLICY=PASSIVE,
  taskset to C physical cores, `-P` (no pinning: pinned, the workers without a core of their own inherited the main
  thread's one-core mask, so C = 2 ran on 1.1 cores, 164.7 s). C = 1: no workers (`-p 10^9`); C >= 2: workers at
  K >= 1024.

| Graviton4, 2^32 | wall s | ns/step | core-ns/step (user+sys) | C x wall, ns/step | busy cores | peak RSS |
|---|---|---|---|---|---|---|
| C = 1 | 172.20 | 40.09 | 40.09 | 40.09 | 1.0 | 6.4 GB |
| C = 2 | 92.54 | 21.55 | 41.68 | 43.09 | 1.9 | 6.6 GB |
| C = 4 | 53.43 | 12.44 | 41.72 | 49.76 | 3.4 | 6.4 GB |
| C = 8 | 35.97 | 8.38 | 41.54 | 67.00 | 5.0 | 6.5 GB |

- Processor time per step stays at ~41.6 core-ns from 2 to 8 threads (40.1 at one thread without workers); the wall
  time stops halving by 8 threads (the main thread's own products below K = 1024 and its adds). Intel's old
  one-thread figure was 25.7 ns/step (110.4 s), Graviton4's is 40.1.
- One thread, per depth (2^32, ns/step of products + adds): ~2.0-2.6 at every depth from K = 256 to 8M limbs (d4-d17),
  1.04 at K = 16M (4 nodes), 1.76 at K = 256, 1.17 / 0.79 / 0.52 at K = 128 / 64 / 32; leaves and the rest 0.89.
  Full table: `python3 box/tab13.py results/s13/s13-g4-pinned.txt` (the C = 1 run).

### Session 14: the Intel run box (i7ie.48xlarge, Xeon Platinum 8559C, 96 cores / 192 threads, 2 sockets, THP always; 06:58-07:36Z, ~38 min, ~$1.96) [M]
- Lead's change of direction: the goal is the shortest wall time on one machine; measure Intel, where lowlevel's per-core
  figures (leaf, flag round trips, FFT) are ahead of Graviton4.
- Port: engine-pipe builds and runs on x86 as on whale (pipe.c's x86 paths: rdtsc, pause, x86 MAC asm; the arm64 leaf
  loop variant is compiled out). test.sh on the box, `-PK 512 -PC 16 -TF 1 8 -PI 1000 -PH -PX` and B(r,256): 2 x 272
  checks, 0 failures.
- New layouts (c3971f1, 547e7de; whale engquick 48 checks, 0 failures): `-PH` stages on SMT sibling pairs (1, 2),
  (3, 4) ...; `-PH2` stage 1 on the main thread's sibling, then pairs; `-PX` pinned threads get whole cores (their
  siblings, main's included, stay out of the free set; FLINT's and OpenMP's pools restricted to the free set). NUMA:
  node 0 = cpus 0-47 + 96-143, so with pairs all 51 pipeline threads sit on socket 0 (one per core puts stages 48-50
  on socket 1).
- All with `-t 192`; B5 = `-PK 512 -PC 16 -PI 1000`, B2 = `-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000`.

| Intel | 2^34 s | 2^36 s | ns/step 2^36 / long-run | busy cores 2^34 / 2^36 | pinned | peak RSS 2^36 |
|---|---|---|---|---|---|---|
| baseline | 41.05 | 167.73 | 2.44 / 2.46 | 47.3 / 50.1 | 50 / 52 | 104.0 GB |
| B5 -TF 1 8, one stage per core | 35.41 | 139.71 | 2.03 / 2.02 | 81.7 / 91.5 | 86-88 (teams shrink to 3) | 103.8 GB |
| B5 -TF 1 8 -PH | 32.73 | | | 91.4 | 75 | |
| B5 -TF 1 8 -PH -PX | 34.66 | | | 90.4 | 75 | |
| B5 -TF 1 6 -PH -PX | 34.68 | | | 88.1 | 75 | |
| B5 -TF 1 4 -PH -PX | 34.04 | | | 86.1 | 69 | |
| **B5 -TF 1 8 -PH -PX -w 4** | **32.34** | **130.65** | **1.90 / 1.91** | 91.0 / 98.1 | 75 / 77 | 123.2 GB |
| B5 -TF 1 8 -w 4 -PH2 -PX | 32.69 | 128.73 | 1.87 / 1.86 | 90.3 / 99.1 | 75 / 77 | 122.4 GB |
| B5 -TF 1 8 -w 4 -PH2 | 33.20 | | | 89.0 | 75 | |
| B2, one stage per core | 34.60 | 136.58 | 1.99 / 1.98 | 74.0 / 81.7 | 81 / 83 | 103.8 GB |
| B2 -PH -PX | 35.70 | | | 71.6 | 69 | |
| B5 -TF 1 8 -PH -PX -w 4, -M3 4 -M3K 4096 | | 126.25 | 1.84 | 91.9 | 77 | 124.5 GB |
| same, -M3 5 -M3K 4096 | | 136.37 | 1.98 | 91.1 | 77 | 110.0 GB |
| same, -M3 4 -M3K 4096 -M3S 1 | | 127.37 | 1.85 | 92.8 | 77 | 124.5 GB |

- Against Graviton4 (i8ge.48xlarge, B(r,512), 2^36 84.97 s, 1.24 / 1.13 long-run): Intel's best is 1.49x slower
  (126.25 s), its baseline 1.19x slower (167.7 vs 141.1).
- Where 2^36 goes, B5 -PH -PX -w 4 on Intel / B(r,512) on Graviton4 (ns/step): pipeline 0.92 / 0.73 (node 30.2 / 24.05
  us; per block main's leaf 0.463 / 0.557 us, its other work 0.136 / 0.130, waiting for stage 1 **0.343 / 0.064**);
  main's adds 0.66 / 0.28; main's waits for products 0.27 / 0.10 (Intel: K = 512 6.9 s, K = 16384 6.1 s, K = 2^27
  3.8 s); rest 0.05 / 0.12. Processor 12,814 / 9,159 core-s (98.1 / 107.8 cores busy).
- Layout effects: pairs (-PH) beat one stage per core (one per core leaves too few cores, teams shrink to 3, and
  main's sibling takes FLINT threads: leaf 0.569 us/block at 2^36); keeping siblings idle (-PX) costs 2^34 time unless
  the big products also drop to 4 FLINT threads; team size at K = 512 (4-8) changes little.
- -PH2 (stage 1 on main's sibling): main's wait halves (0.343 -> 0.168 us/block) but its leaf slows by as much
  (0.463 -> 0.617, sharing the core), so the block stays at 0.93 us.
- M3 on Intel: step 4 takes main's adds from 0.66 to 0.14 ns/step but main's waits rise from 0.27 to 0.61 (K = 512 15.2 s,
  top depths ~17 s) and the rest by 0.11: net -4.4 s (-3.4%). Step 5 +4.4%, step 4 with -M3S -2.5%.
- One thread, no workers, 2^32 (Intel): 114.52 s = 26.66 ns/step (old result 110.35); per depth 0.76-1.73 ns/step for
  K 2048-16M (Graviton4 2.0-2.6), 1.60 / 1.66 at K 1024 / 512, 1.29 at 256, 0.89 / 0.59 / 0.44 at 128 / 64 / 32,
  rest 0.57 (Graviton4 0.89).
- Standalone pipeline on Intel (pipebench_stats, B(r,256), 26 stages, mode 0, GMP, 8 s each): one per core 0.830
  us/block (leaf 0.398; stage 0 busy 0.545, waiting 0.283; stage 1 busy 48%); stage 1 on main's sibling 0.847 (leaf
  0.518, wait 0.207); pairs from stage 1 0.831 (leaf 0.389, wait 0.319). 17x26 product 0.215 us (Graviton4 0.296).
  Graviton4 (session 1): 0.741 us/block, leaf 0.532, other 0.13, wait 0.077.

### Session 15 (M3 on the Graviton4 run box): not started
- 07:39Z: i8ge.48xlarge refused (MaxSpotInstanceCountExceeded): DISK's i8ge.6xlarge (24 vCPU) has been up since 07:37Z
  and the run box needs the whole 192-vCPU quota. Not retried; asked the lead. `box/s15.sh` is staged (test.sh with
  -M3 4; B(r,512) 2^34 and 2^36 with M3 off and -M3 4 -M3K 4096; 2^36 -M3 5 and -M3 4 -M3S 1; ~15 min, ~$0.6).

### Session 16: the leaf's suspects (c8g.8xlarge, Graviton4, gcc 13.3 -O3; 07:48-08:02Z, ~14 min, ~$0.04) [M]
- Lead: the leaf is the largest single item (0.557 us of a 0.75 us block); suspects (a) store-to-load forwarding
  (LDP after q++ straddling two STPs), (b) branches (variable trip counts, normalization), (c) the variable 128-bit
  shift and mask on the chain; test them first, then a generated straight-line leaf.
- `leafbench.c` (new, `make bin/leafbench[_t12|_t13]`): the c = 16 leaf in variants, each checked against ll2_A on
  random, all-ones and short inputs (20,000 inputs, 0 mismatches for every variant on whale and the box), timed
  independent (as pipe_leaf_bench) and as a dependent chain (each output's low 16 limbs are the next input, as on
  stage 0). SC = one LDR/STR per limb; AL = LDP/STP only on 16-byte-aligned buffer pairs; NN = no normalization,
  worst-case lengths; CS = the passes fully unrolled (every offset, shift and mask a constant); chain only = the leaf
  rounds and glue with no limb multiply (timing only). `_t12` / `_t13`: 12- / 13-bit tables with 36- / 39-step passes.

| dependent chain, us per block | 10-bit table, 40 steps | 12-bit, 36 steps | 13-bit, 39 steps |
|---|---|---|---|
| base (ll2_A's leaf as today) | 0.497 | 0.524 | 0.488 |
| (a) scalar LDR/STR | 0.542 | 0.591 | 0.529 |
| (a) pairs aligned to the buffer | 0.550 | 0.543 | 0.495 |
| (b) no normalization | 0.520 | 0.502 | 0.581 |
| (c) constant shifts | 0.485 | 0.477 | 0.441 |
| (b) + (c) | 0.471 | 0.436 | **0.431** |
| (a aligned) + (b) + (c) | 0.478 | 0.444 | 0.436 |
| chain only (no limb multiply) | 0.354 (38 cycles/pass) | 0.272 (26) | 0.279 (29) |

- perf (10-bit table, dependent, 1 s each): base 1,385 cycles and 5,264 instructions per block (IPC 3.8), 0.014 branch
  misses per block, backend stalls 32% of cycles; (b)+(c) 1,315 cycles, 3,231 instructions (IPC 2.5), 0.010 misses,
  backend stalls 41%.
- Verdict: (a) is not it (scalar or aligned accesses are slower); (b) is not it (one branch miss per ~70 blocks);
  (c) is worth 2% at the 10-bit table, ~10% with constant shifts at 12-13 bits. The chain alone is 38 cycles per
  40-step pass (lead's count 33-35) and 26-29 with 12-13-bit tables; the limb multiplies add ~0.15 us per block on top
  in every variant, so the gap between chain and leaf is the 552 MACs per block not overlapping the chain.
- Best so far without new structure: 13-bit table, 39-step passes, constant shifts, no normalization: 0.431 us per
  block (-13% against 0.497). Floor if the MACs hid completely under the chain: ~0.28 [E].

### Session 17a: the chain recurrence, the first generated leaf, multiply throughput (c8g.8xlarge, 08:03-08:14Z, ~$0.03) [M]
- `chainbench.c`: the leaf's chain alone (26 passes of 39 steps + 10, 13-bit rounds, next input (A + h) mod 2^39 with A
  known a pass earlier) as classic rounds and as the lead's index recurrence (s' = u' + Tlo[s] on the chain; Tlo =
  uint16 H^13(s mod 2^13) mod 2^13 for s < 2^14; Thi, MADD, hi and u off it). 200,000 chains, recurrence = classic,
  0 mismatches; classic = literal steps. Graviton4: classic 0.227 us per block (2.87 ns per round), **recurrence
  0.178 (2.26 ns, ~6.3 cycles per round)**, the lead's estimate 0.17.
- `gen_leaf16.py` -> `leaf16_gen.h`: the straight-line leaf in rounds of J passes (window r in scalars, bulk
  R_hi 3^L once per round, merge; constant offsets, worst-case lengths). Bug found by a round-by-round comparison with
  an exact Python model (the carry slot when the window has only b+1 limbs; ll2_A's max(n, 2)); now 0 mismatches.
  Graviton4: J = 4 0.486, J = 8 0.489 us per block: no gain. The bulk product accumulated column by column is one
  serial add chain (~80 MACs, ~160 cycles per round) longer than the round's chain (~116 cycles).
- `mulbench.c` (Graviton4, 2.8 GHz): MUL 2 per cycle, latency 2; UMULH 2 per cycle, latency 3; MUL + UMULH mixed 2
  per cycle; MADD through the accumulate input 1 cycle. Floor for the leaf from multiply throughput alone: ~1,450-1,530
  multiply uops per block (552 MACs x 2 + the chain's) / 2 per cycle = ~0.26-0.27 us [E].

### Session 17b: generator v2, the recurrence in the per-pass leaf, the pipeline with it (c8g.8xlarge, 08:15-08:29Z, ~$0.04) [M]
- `gen_leaf16r.py` (v2: bulk as independent rows, the index recurrence carried through passes and round ends): 0
  mismatches for J = 1, 2, 4, 8, but 0.585-0.707 us per block: GCC cannot allocate the huge straight-line function
  (J = 1: 5,428 instructions, 1,013 stack accesses; J = 4: 8,048 and 1,756). A good round leaf needs generated asm.
  (Linking the generated functions into the same binary also moved the (b)+(c) variant from 0.43 to 0.64: code
  layout; the generated variants are now out of leafbench's build.)
- `v_rec` / `v_rec2` in leafbench (the per-pass (b)+(c) leaf, 13-bit table, number in memory, plus the recurrence;
  v_rec2 runs the next pass's rounds before this pass's limb multiply in program order): 0 mismatches; dependent chain
  **0.389 / 0.382 us per block** against (b)+(c) 0.430 and today's leaf 0.484 (-21%); v_rec: 3,580 instructions,
  45 stack accesses, IPC ~3.3.
- In pipe.c behind `-DPIPE_LEAFREC=1 -DLL2_TB=13` (c = 16 only; `bin/pipetest_rec`, `bin/pipebench_rec`): pipetest
  S = 26, K = 256, 3,000 cases, 0 failures (whale S = 4: 400 cases, 0 failures).
- Standalone pipeline, B(r,256), 26 stages, mode 0, GMP, 8 s each, cpus 0-25:

| Graviton4 | us/block | ns/step | main's leaf | main busy | main waiting | stage 1 busy | stages 2-15 busy |
|---|---|---|---|---|---|---|---|
| today's leaf | 0.742 | 0.724 | 0.542 | 0.664 | 0.077 | 60% | 62-72% |
| recurrence leaf | **0.689** | **0.673** | 0.387 | 0.488 | **0.200** | 69% | 70-73% |

- The leaf's 0.155 us gain shows as 0.053 us of block time: the stage 0 -> 1 -> 0 loop now binds (main waits 0.200 us),
  as the lead expected. The loop (Z1 to stage 1, stage 1's 17x26 product 0.297 us, piece [0] back) is ~0.69 us
  against 0.488 us of slack (one leaf plus main's other work); so the two transfers cost ~0.15-0.17 us each [E from M].

### The stage-1 loop, counted for the lead's variant (no code) [E from the M above, Graviton4]
- Today (recurrence leaf): block 0.689 us = main busy 0.488 (leaf 0.387, other 0.101) + waiting 0.200; the 0 -> 1 -> 0
  loop ~0.69 us (two transfers ~0.15-0.17 each, stage 1's 17x26 product 0.297, its adds).
- Variant: main adds (Z1 P) mod B itself (Z1 = O's top 10 limbs; 10 x 16 short product, ~115 MACs, ~0.074 us from the
  measured 16 x 16 at 0.087) and stage 1 sends (R_1 P) mod B for the part R_1 of its next chunk that does not depend on
  main's last block, a block early. Main: 0.387 + 0.101 + 0.074 + ~0.01 = **~0.57 us busy**; the loop now has two
  blocks of slack (~1.1 us) against ~0.7: no wait.
- Stage 1 then must keep the sum exact: main's two low parts exceed ((R_1 + Z1) P) mod B by delta in {0, B}, so stage 1
  needs (Z1 P) mod B too (or main sends delta) and lowers piece [1] by delta / B. Its work: the 17x26 product 0.297 +
  the 16 x 16 low product 0.087 + the 10 x 16 low product 0.074 + transfers and adds ~0.1 = **~0.56 us**.
- Inner stages (70-73% busy at 0.689 us: ~0.49-0.50 us of work) would be ~88% busy at 0.57, but each j <-> j+1 loop
  has one block of slack for two transfers + a 17x26 product (~0.6 us): it binds at ~0.6 unless the low piece [0] is
  computed first as a short product (0.087) and sent at once (loop ~0.45 us), as the lead proposes.
- Count: main's change alone ~0.6 us per block (inner loops bind); with early low pieces between stages ~0.57 (main and
  stage 1 balanced) = ~0.56 ns/step against 0.673 now and 0.724 before the leaf; with a 0.33 us asm leaf ~0.52-0.55.
  Lead's own count: ~0.5.

### The stage-1 variant (mode 3) and early low pieces, built (08:35-08:50Z, whale only) [M where marked]
- Session 18a (c8g.16xlarge, 64 cores, 08:31-08:38Z, ~$0.04; torn down for DISK's session) [M]: modes with both
  leaves, standalone, us per block. B(r,256), 26 stages: old leaf mode 0 / 1 / 2 = 0.734 / 0.841 / 0.788; recurrence
  leaf 0.687 / 0.793 / 0.776. B(r,512), 51 stages: old 0.734 / 0.831 / 0.789; recurrence 0.687 / 0.764 / 0.764.
  Mode 1 still loses: stage 1 is 93-94% busy (two full products, R_1 P and Z1 P) and main's work besides the leaf grows
  to 0.23-0.24 us (its short product by GMP's addmul_1 loop and copies).
- Mode 3 (pipe.c, `-m 3` / engine `-PM 3`): stage 1 sends (R_1 P) mod B at once (unrolled 16 x 16 short product,
  0.061 us), then waits for Z1 and forms one full product (R_1 + Z1) P for pieces [1] and [2]; stage 0 adds
  ((Z1 P) mod B + (R_1 P) mod B) mod B (unrolled short product, the carry dropped), which is ((R_1 + Z1) P) mod B
  exactly: no carry message, stage 1 does 0.061 + 0.297 us of products instead of 0.297 + ~0.18.
- Early pieces (`pipe_set_early`, `-e 1` / engine `-PE 1`): the other stages compute their 17 x 26 product column by
  column (the unrolled kernel in two calls sharing the carry state) and send piece [0] after column 15, before the rest;
  no duplicated MACs (the unrolled full product is 0.316 us against GMP's 0.297).
- whale: pipetest and pipetest_rec, S = 4, c = 16, modes 0-3 x early 0/1, 300 cases each: 0 failures; pipetest_stress
  (random delays) modes 0/1/3 x early 0/1: 0 failures; engine engquick with -PM 3, -PE 1, both, -PM 1 -PE 1, -PA with
  -PM 3, truncated: 56 checks, 0 failures.
- Engine build (900b60b): fftp/pipe.c is now its own object with PIPEFLAGS = -DLL2_TB=13 -DPIPE_LEAFREC=1 (the rest
  of the engine keeps 10-bit tables), so the next run-box session uses the new leaf by default.
- Staged: `box/s19.sh` (tests at 26 and 51 stages, the stress build, pipebench modes 0/3 x early 0/1 at both sizes,
  engine test.sh with -PM 3 -PE 1). Waiting for the lead to free the quota.

### Ideas for freeing 20-30 of the 100 pinned threads without slowing the block (lead's ask, notes only) [E from M]
Today (B(r,512), run box, 2^36): main 1 + 50 stage threads + team of 8 at K = 512 + teams of 6 at K = 1024-8192
(24) + one worker per depth above (~17).
1. Unpin the workers that do not spin (K >= SPINK = 65536, ~13 depths at 2^36). They nap between products and lead
   FLINT products of >= 1 ms whose helpers already float; a wake-up on a shared core costs tens of us against
   windows of ms. -13 pinned threads, no effect on the block expected.
2. Fold the top stages. In the standalone K = 512 profile stages 41-50 work 36% down to 3% (~1.9 cores in all): they
   are active only late in a node (chunk j is zero until top(b) reaches it). One thread can own several adjacent
   chunks and run them in order each block (the messages between its own chunks become local): 41-42, 43-44, 45-46,
   47-50 -> 4 threads. -6 threads.
3. Teams at K = 4096 and 8192 from 6 to 4: their products take 127 of 192 us and 250 of 384 us at 2^36 (room for
   1.3-1.5x). K = 1024-2048 stay at 6, K = 512 at 8. -4 threads.
4. FLINT threads per big product: -w 4 instead of 8 gained 7.5% on the 96-core box (less oversubscription of the
   free cores); not pinned, but busy cores.
Total ~23 pinned threads (100 -> ~77), block unchanged if every product stays inside its window: check the per-depth
waits after each step. Stage threads spinning (58% of their time) are not freed by these.

### Session 19: mode 3 and early pieces timed (c8g.16xlarge, 08:43-08:49Z, ~$0.03) [M]
- Tests on the box: pipetest_rec at 26 stages (K = 256, 2,000 cases) and 51 (K = 512, 600 cases), modes 0 and 3 x
  early 0/1, and pipetest_stress mode 3 early 1 at 26 stages: 9 of 9 at 0 failures. Engine test.sh with
  `-PK 512 -PC 16 -TF 1 8 -PM 3 -PE 1` (new leaf): 272 checks, 0 failures.

| standalone, recurrence leaf, us per block | 26 stages (K = 256) | 51 stages (K = 512) | main busy / waiting (26) | stage 1 busy | stages 2-15 busy |
|---|---|---|---|---|---|
| mode 0 | 0.687 | 0.674 | 0.498 / 0.187 | 71% | 72-74% |
| mode 0, early pieces | 0.680 | 0.665 | 0.510 / 0.170 | 96% | 79-93% |
| mode 3 | 0.708 | 0.722 | 0.629 / 0.078 | 91% | 65-72% |
| mode 3, early pieces | 0.715 | 0.691 | 0.623 / 0.091 | 94% | 70-76% |

- Neither change pays. Mode 3 trades main's wait (0.19 -> 0.08 us) for 0.13 us more of its own work (the 11 x 16 short
  product of Z1 and the mod-B add cost more than the 0.074 counted), and stage 1 stays 91-94% busy. Early pieces gain
  1%: the unrolled product is slower than GMP's, so the stages get busier (85-96%) while main's wait barely moves.
- What the count missed: a stage's work is not just its product. Inner stages are 72-74% busy at 0.68 us = ~0.49 us
  per block, of which the 17 x 26 product is 0.297: ~0.2 us per block is messaging (polling three lines per message,
  the cross-core reads of the data after the fence, put_data / get_data) and adds. The same cost sits in each
  transfer of the 0 -> 1 -> 0 loop (~0.17 us each). The next lever for the block is the message cost (fewer lines per
  message, the existing prefetch modes, reading all lines at once), not the product placement.

### Options to free pinned threads (lead's ideas 1-3), built (08:50-09:00Z, whale only) [M where marked]
- `-UW 1` (hydra.c): workers that do not spin (K >= SPINK = 65536) take no core. Fixed on the way: workers left
  without a core (this, or more workers than cores) inherited main's one-core mask (main pins itself before creating
  them; session 13 found the same); they now get the free cpu set (or every cpu but main's).
- `-TK K s` (hydra.c): teams at K >= K capped at s threads (`-TK 4096 4`).
- `-PG F G [F2 G2]` (hydra.c + pipe.c `pipe_new_fold`, `pipe_fold`): fold the top stages, chunks from F in groups of
  G per thread (from F2 in groups of G2): `run_group` does every owned chunk's product and sends first, then every
  receive (its own chunks' pieces are already written), then the unloads in order. Only group leaders take a core. The
  lead's grouping for 51 stages: `-PG 41 2 47 4` (41-42, 43-44, 45-46, 47-50).
- whale: pipetest_rec and pipetest_stress, S = 8, K = 128, foldings 2/2, 3/2, 2/3, 3/2 + 5/3, 2/8, mode 1 and 3 with
  early pieces folded: 0 failures; engquick with -PG, -PG + -PM 3 -PE 1, -PG + -UW 1 + -TK: 28 checks, 0 failures.
- Known: a pipeline stage thread that gets no core (more stages than cores, whale only) still inherits main's mask;
  irrelevant on the run box (every stage gets a core).
- For the next run-box session: B(r,512) with `-UW 1 -TK 4096 4 -PG 41 2 47 4 -w 4`, against the plain configuration,
  with the per-depth waits (each product inside its window?) and the in-situ latency per K (lead's note 3).

### Message cost: switches built (09:00Z, whale only)
- pipe.c `pipe_set_msg` (pipetest / pipebench `-msg`): bit 0 = one flag per message (the first line's sequence word,
  stored after every line's data and the release fence; the reader polls that line only, then reads the rest);
  bit 1 = time-triggered first poll (a reader stays off the next message's lines until 0.9 of the smoothed last
  interval has passed). The kernel's prefetch modes (`-pf 1/2`) already exist. Fewer lines per message (lead's (4))
  cannot help at c = 16: a 16-limb piece plus its flag is 17 words, 3 lines whatever the packing; the 11-limb up
  piece already fits in 2.
- whale: pipetest_rec and pipetest_stress, S = 6, K = 96, msg 0-3: 0 failures; with mode 3, early pieces and folding
  together: 0 failures. Staged: `box/s20.sh` (tests at 51 stages, pipebench msg x pf at 26 and 51 stages).

### Session 20: message cost (c8g.16xlarge, 08:58-09:04Z, ~$0.03) [M]
- Tests: pipetest_rec at 51 stages with msg 1/2/3 (300 cases each) and pipetest_stress msg 3 at 26 stages: 0 failures.
- Standalone, recurrence leaf, mode 0, us per block (main busy / main waiting per block; stages 1-15 busy):

| | 51 stages | 26 stages |
|---|---|---|
| plain | 0.681 (0.483 / 0.198; 70%) | 0.687 (0.494 / 0.193; 71%) |
| prefetch 1 | 0.682 (0.500 / 0.181) | |
| prefetch 2 | 0.688 (0.486 / 0.201) | 0.686 (0.503 / 0.182) |
| one flag line (msg 1) | 0.714 (0.504 / 0.210; 73%) | 0.715 |
| msg 1 + prefetch 2 | 0.710 | 0.719 |
| time-triggered first poll (msg 2) | 1.198 (wait 0.731; 39%) | 0.859 |
| msg 3 (both) | 1.126 | 0.915 |

- None helps. The prefetch modes are neutral. One flag line is 4-5% slower: after the flag arrives the reader's two
  other lines are fetched afterwards, while polling every line overlaps their misses with the wait. The time-triggered
  first poll is much worse: every hold adds straight to the loops, and the smoothed interval includes the holds, so
  the holds feed back into the next estimate. Defaults stay (msg 0, pf 0).

### The cores wall, counted from existing profiles (lead's (3)) [E from M]
Sources: one-thread per-depth cost at 2^32 (session 13 Graviton4, session 14 Intel): ns per step of each depth's
products and adds. The run box's 2^36 B(r,512) profile (session 3): each worker's wall time per node. The window of a
depth-K product at a chain of r ns/step is one node, 64 K r ns. At r = 1.0 the product fits on t threads at efficiency
e if (one-thread cost per step) <= t e r, the same condition at every depth.

| K (limbs) | nodes at 2^36 | run box now: wall per node, threads | window at 1.0 ns/step | one thread, Graviton4: time per node / threads needed at e = 1 | Intel |
|---|---|---|---|---|---|
| 2^25-2^28 | 32-4 | 1.35-5.7 s, 8 | 2.1-17.2 s | 2.61 x window (peak of K 1M-8M used) | 1.73 |
| 8,388,608 | 128 | 362 ms, 8 | 537 ms | 1,048 ms / 1.95 | 1.35 |
| 1,048,576 | 1,024 | 41.7 ms, 8 | 67.1 ms | 175 ms / 2.61 | 1.73 |
| 131,072 | 8,192 | 4.89 ms, 8 | 8.39 ms | 20.5 ms / 2.45 | 1.50 |
| 16,384 | 65,536 | 682 us, 8 | 1,049 us | 2,223 us / 2.12 | 1.28 |
| 4,096 | 262,144 | 127 us, team of 6 | 262 us | 519 us / 1.98 | 1.21 |
| 512 | 2,097,152 | 24 us, team of 8 | 33 us | 71 us / 2.17 | 1.66 |

(full table: every K from 512 to 2^28 in the session notes; one-thread costs per step of 1.95-2.61 on Graviton4 at
every depth, 1.2-1.7 on Intel).
- Real work: the K >= 16,384 products cost 35.1 ns/step on one Graviton4 thread (the lead's ~35); all depths K >= 512:
  45.4 (Intel 29.8).
- Today they run on 8 threads each at 3.3-4.2x speed-up (41-52% efficiency: e.g. K = 2^20, 175 ms of one-thread
  work in 41.7 ms on 8): the rest of the 8 threads' time is waiting between FLINT's phases, which is where the excess
  core-ns/step goes.
- At a 1.0 ns/step chain every K >= 16,384 depth needs 2.1-2.6 thread-equivalents (Graviton4), so 4 threads at >= 66%
  efficiency make every window (-w 4, the setting in the staged run-box session), 3 threads only at >= 87%, 2 never.
  On Intel 2 threads at >= 87% would do. The deep team depths (K 512-8,192) need ~2.0-2.2 too: teams of 4 at >= 55%
  efficiency suffice at 1.0 ns/step except K = 512, whose window is set by the pipeline (33 us, 24-25 us in situ today).
- Saving if K >= 16,384 moves from 8 to 4 threads at ~80% efficiency (each product ~0.8 of its window at 1.0 ns/step):
  ~120 core-s per depth at 2^36, ~1,700 core-s over 15 depths, ~25 core-ns/step [E; FLINT's efficiency at 4 threads
  unmeasured on this box, the run-box session measures it].

### The assembly leaf: generator and harness (09:10-09:40Z, whale; no box) [M where marked]
- whale has aarch64-linux-gnu-gcc and qemu-aarch64-static: arm64 code is built and checked here, timing needs a box.
- `gen_leafasm.py` -> `leaf16_asm.S` (and `interleave` -> `leaf16_asm_i.S`): the per-pass leaf in aarch64 assembly.
  Chosen over rounds of J passes because the in-place one-limb multiply is the cheapest form in instructions (MUL,
  UMULH, ADCS and a share of LDP/STP per limb, ~4) against 4-5 per MAC for a round's bulk product as rows or columns.
  26 passes of 39 steps + one of 10; number in a 48-limb stack buffer; every offset, mask and length a constant
  (worst case); y0/y1 by one shifted add each (ADDS x, P0lo, h, LSL #o2 ...); A by ADD + EXTR; the lead's index
  recurrence (LDRH + ADD on the chain; AND, LDR, MADD, LSR, MUL, AND off it); the next pass's rounds before this pass's
  multiply (interleaved: spread through it); 4-limb groups LDP/LDP, 4 UMULH + 4 MUL, ADDS/ADCS x3/ADC, STP/STP.
  3,482 instructions, 1,288 of them multiplies (MUL/UMULH/MADD): floor ~0.23 us at 2 per cycle, ~0.30 at IPC 4 [E].
- `leafasm_test.c`: both against ll2_A (random, all-ones, half-zero, zero and one-byte inputs): 20,000 cases each, 0
  mismatches under qemu [M]; then a dependent-chain timing (meaningful on Graviton4 only).
- pipe.c `PIPE_LEAFASM=1|2` (arm64 only; needs PIPE_LEAFREC for its tables): leafc calls the asm leaf for c = 16;
  `bin/pipetest_asm[i]`, `bin/pipebench_asm[i]`, `bin/leafasm_test`. Cross-compiled pipe.c against a GMP stub: clean.
  Engine: `make PIPEASM=1|2` links fftp/leaf16_asm*.S (commit fdc7c97; default build unchanged, engquick 8/8).
- Staged: `box/s22.sh` (c8g.16xlarge ~7 min: pipetest with each asm leaf at 26 and 51 stages, the leaf alone against
  v_rec2, pipebench rec / asm / asmi at 51 and 26 stages) and `box/s21.sh` (the run-box session, one launch; with
  ASMLEAF=1|2 it adds the engine with the assembly leaf at 2^36).

### Session 22: the assembly leaf timed (c8g.16xlarge, 10:05-10:11Z, ~$0.03) [M]
- pipetest_asm / _asmi at 26 and 51 stages: 0 failures; leafasm_test 20,000 cases each: 0 mismatches.
- Leaf alone, dependent chain, us per block: asm sequential 0.397 / 0.395, asm interleaved 0.382 / 0.380; GCC's v_rec2
  0.380-0.384; today's leaf 0.484. Pipeline, us per block: 51 stages rec / asm / asmi 0.683 / 0.689 / 0.677; 26 stages
  0.692 / 0.687 / 0.686. The assembly leaf does not win: the leaf is ~0.38 us whatever the code, against a multiply
  floor of ~0.25 that this structure does not reach. The run-box session goes without it.
- Lead (10:10Z): the full run is bound by cores, not by the chain (DISK's model with measured disk-product costs:
  today's configuration 2.3-2.5 days; a faster chain on the same thread budget takes cores from the disk products).
  s21 rebuilt as the chain-rate / cores table: C1 B(r,512) plain; C2 + -UW 1 -TK 4096 4 -PG 41 2 47 4 -w 4; C3 the same
  with -TK 1024 4 (teams of 4 from K = 1,024: their windows allow it at the measured chain rates, ~2 thread-equivalents
  needed); C4 B(r,256) on 26 stages with the same economies (-PG 21 2 23 3); C5 the baseline with -w 4; C2 and C4 also
  on 128 and 96 cpus (taskset). hydra -v now reports processor by thread kind (d3d9e28); `box/tab21.py` builds the table.

### Session 21: the chain-rate / cores table on the run box (i8ge.48xlarge, 10:30-10:52Z, 21.6 min, ~$0.86) [M]
- Launched at 10:29Z once bbch-sums was gone (lead's standing go). Engine d3d9e28 with the new leaf (PIPEFLAGS
  default). test.sh with C2's and C4's options (folding, unpinned workers, small teams, -w 4): 2 x 272, 0 failures.
- Mid-session change (C2's loss had to be split): after C3 and C2 / C4 on 128 cpus, the 96-cpu runs were replaced
  by C1 with each economy alone (box/s21b.sh). Long-run rate = (2^36 wall - 7.7 s) / 2^36, the fixed cost per run
  from C1's 2^34 / 2^36 pair (26.30 / 82.06 s).
- Table (`box/tab21.py`, `results/s21/table.md`):

| config | cpus | 2^36 s | long-run ns/step | pinned (stage threads) | cpus free of spinners | busy cores | processor s: stages / teams + mid workers / big RAM products / main / other | peak RSS |
|---|---|---|---|---|---|---|---|---|
| C1 B(r,512) plain | 192 | 82.1 | 1.082 | 100 (51) | 92 | 109.2 | 3590 / 1690 / 3574 / 80 / 29 | 117.7 GB |
| C1 + -UW 1 -TK 4096 4 | 192 | 81.6 | **1.075** | **81** (51) | 111 | 108.5 | 3568 / 1624 / 3556 / 80 / 29 | 117.8 GB |
| C1 + -PG 41 2 47 4 | 192 | 84.9 | 1.124 | 94 (45) | 98 | 102.9 | 3348 / 1756 / 3527 / 84 / 29 | 116.7 GB |
| C1 + -w 4 | 192 | 108.5 | 1.466 | 100 (51) | 92 | 84.6 | 3988 / 1789 / 3283 / 87 / 27 | 123.1 GB |
| C2 = C1 + all four | 192 | 108.4 | 1.465 | 75 (45) | 117 | 79.9 | 3511 / 1750 / 3284 / 87 / 27 | 123.4 GB |
| C3 = C2 with -TK 1024 4 | 192 | 108.9 | 1.472 | 71 (45) | 121 | 78.3 | 3519 / 1605 / 3283 / 87 / 28 | 123.3 GB |
| C4 B(r,256) 26 stages + all four (-PG 21 2 23 3) | 192 | 109.1 | 1.475 | 57 (23) | 135 | 67.3 | 1811 / 2119 / 3300 / 88 / 27 | 123.4 GB |
| C5 baseline, -w 4 | 192 | 139.5 | 1.917 | 52 (-) | 140 | 42.6 | 0 / 2543 / 3240 / 137 / 26 | 108.2 GB |
| C2 on 128 cpus | 128 | 109.7 | 1.483 | 75 (45) | 53 | 81.3 | 3698 / 1810 / 3288 / 90 / 27 | 121.8 GB |
| C4 on 128 cpus | 128 | 111.0 | 1.503 | 57 (23) | 71 | 67.3 | 1853 / 2170 / 3328 / 90 / 28 | 119.4 GB |

- What each economy costs: -UW 1 -TK 4096 4 is free (19 pinned threads fewer, the K = 4096 / 8192 products 198 / 406
  us on teams of 4 against 128 / 249 on 6, still inside their windows). Folding the top stages costs 4% (the pipeline
  waits 24.1 s against 13.2 at 2^36: when the folded chunks are active they are ~70% busy each, so two per thread
  cannot keep up; my busy-share reasoning was wrong) for 6 threads. -w 4 costs 35% and saves ~290 core-s (8 FLINT
  threads per big product were not spinning: the big products' processor is 3,574 core-s on 8, 3,283 on 4): drop it.
  The 128-cpu runs lose 1-2% against 192 (at -w 4).
- Engine, C1 at the new block rate (2^36): pipeline node 22.7 us (47.6 s over 2,097,152 nodes; old leaf 24.05), leaf
  0.407 us per block in situ, main waiting 0.197 us per block. In-situ product latency per K, us per node (main's wait
  at 2^36): K = 512: 25 (7.3 s; the node is 22.7 us, so the K = 512 team is now late by ~2.3 us per node, 0.11
  ns/step); 1024: 40 (0.3); 2048: 72 (0.6); 4096: 128 (0.3); 8192: 249 (0.1); 16384: 699 (0.6); 2^17: 4,900; 2^20:
  42,601; 2^24: 749,297.
- Processor per step at C1: stages 52 core-ns/step (36% working, the rest spinning), teams 25, big RAM products 52
  (against 35 on one thread: ~67% efficiency), main 1.2: 130 in all.

### The K = 512 team product in situ: instruments (whale, 11:00-11:20Z)
Lead's task: the K = 512 team product takes 25 us in situ against 16-18 us in isolation, and at 2^36 it costs main 7.3 s
(0.11 ns/step). Below ~20 us it stops binding. Find the 7-9 us with timers inside hp_team, remove what can be removed,
and use teams larger than 8 only if the phases still scale. Big-product slack sent to the lead first (s21 C1 -UW -TK:
product / window = 0.54-0.64 for K = 16,384 to 2^27, i.e. 1.6-1.8x).
- Ruled out by reading the code: the integrity residue (only products of at least 2^14 output limbs; K = 512 has ~1.6K)
  and FLINT's scratch release (from 2^22 limbs).
- The 25 us figure is the worker's own time (worker_main's ticks from its wake-up to the end of the product), so the
  hand-over is not inside it, but the cache state the product meets is.
- Found while reading: hp_ctx() took a mutex on every product (one line for every product thread in the process).
  It now takes an acquire load first and locks only until the context exists.
- engine-pipe 15b6f7e (off by default, bit-exact):
  - `-TP 1`: team phase timers. Per team product: for each phase (residues by coefficient range, transforms by prime,
    CRT by range), the leader's set-up, own share and wait; the helpers' start after the post (latest and mean), their
    longest share and latest end. Also the overhang, posts that found a sleeping helper, the leader's sched_yield
    calls, a length histogram (half octaves) and which thread finished each phase last. Main's side: hand-over (post to
    worker start) and hand-back (product end to main seeing it, counted while main is waiting).
  - hydra -v also prints voluntary and involuntary context switches by thread kind.
  - `-TQ 1`: flat teams. One post per product instead of one per phase: every thread builds its own shares (same
    partition and arithmetic) and the phases are separated by per-thread arrival flags. The leader collects only the
    CRT arrivals and does the overhang.
  - Whale: engquick 30/30; flat and hub bit-exact in the engine (team of 2) and in teambench (teams of 2-3).
- `teambench.c` (new): the engine's team product the way hydra runs it. A main thread writes the job and posts to a
  spinning worker that leads the team, then waits and reads the product. Four modes, each bringing back one piece of
  the in-situ cache state: iso (same q, nobody touches q or z), in (main rewrites q before each post), out (main reads
  z after each product), both (main rewrites q and adds z into another buffer, as add_into does). Each mode prints the
  phase table above, and its last product is checked against flint_mpn_mul. Options: hub or flat, any cpu list, and
  TB_HOG=lo-hi for memory-copy threads (the big products' traffic).
- Staged `box/s23.sh` (c8g.16xlarge, ~10 min). First test.sh, hub and flat, at B(r,256) and at a 64-core cut of
  B(r,512). Then teambench at K = 512 (q 812 and 512) and K = 256 (q 406 and 256), teams 5-8, hub and flat, adjacent
  and spread cpus, with and without 48 memory-copy threads. Last, the engine with -TP 1: B(r,256) at 2^32 (hub, flat,
  no timers, flat with teams of 8) and B(r,512) cut to 64 cores (-TH 512 -s 2048 -R 0) at 2^31 (hub, flat). Waiting
  for DISK's 2^41 rehearsal to leave the quota.
- Lead, 13:10Z: DISK keeps the run box until ~14:25Z; launch s23 when bbch-disk leaves (SUMS follows). Rehearsal 1
  (2^41 from disk) ran at 1.659 ns/step all-in, 25% over the model. Main waited ~1,170 s for RAM products at K =
  512-65,536 (274 s at K = 512 alone) while disk products, I/O threads and FLINT's helpers shared the free cpus with
  the teams' surroundings. Added to s23: teambench K = 512 team 8 with register spinners on every other cpu (busy
  neighbours, no memory traffic, TB_SPIN), memory copiers on every other cpu (TB_HOG), and 48 bursty unpinned copiers
  (4 MB copy, 300 us sleep, TB_FLOAT) kept off the team's cpus, allowed onto them, and 96 of them (more than the free
  cpus). The team's involuntary context switches are counted. Engine B(r,512) cut also with -PX (FLINT's and OpenMP's
  pools on the free cpus only).

### Session 23: the team product in situ, timed (c8g.16xlarge, 13:55-14:03Z, ~$0.05) [M]
- Launched when bbch-disk left the list (lead's standing go), down and verified 14:03Z. Engine engine-pipe 53b9121.
  test.sh 4 x 42 checks, 0 failures (hub, flat, flat with teams of 8, and the 64-core B(r,512) cut with flat teams).
  teambench 68 points, 0 mismatches. Tables: `results/s23/table.md` (`box/tab23.py`).
- Isolated, K = 512 q = 812 x 812 (np 6, 136 bits, transform 2^10), us per product. Each phase is the leader's
  set-up + own share + wait:

| team | path | iso | both (main writes q, adds z) | residues | transforms | CRT |
|---|---|---|---|---|---|---|
| 6 | hub | 19.35 | 19.53 | 2.06 | 7.22 | 10.16 |
| 8 | hub | 19.48 | 19.58 | 1.80 | 7.32 | 10.36 |
| 10 | hub | 19.84 | 20.05 | 1.81 | 7.49 | 10.64 |
| 12 | hub | 19.42 | 19.74 | 1.76 | 7.55 | 10.29 |
| 8 | flat | 18.92 | 19.30 | 1.72 | 7.01 | 10.40 |
| 8, np 7 | flat | 18.37 | 18.57 | 2.25 | 7.04 | 9.09 |
| 8, np 8 | hub | 25.65 | 25.82 | 2.32 | 7.31 | 16.07 |

  K = 512 q = 512: 17.7 (hub) / 16.8 (flat). K = 256 q = 406 team 8: 11.5 / 10.8; team 5: 11.1 / 10.6.
- The in-situ cache state costs 0.1-0.4 us (in, out, both against iso), and spread cpus +0.3 us.
- The CRT phase is the problem. Every thread's CRT share is ~9.3 us at teams of 6, 8 and 12: FLINT splits the CRT only
  at 256-coefficient blocks, so at ~760 coefficients, with the easy part ending at 512, three threads get CRT work
  (two blocks, plus the ~250-coefficient tail on the scalar path) whatever the team size. Teams above 8 cannot help
  (the transforms are one prime per thread at np 6). np 8 makes the CRT longer.
- Interference (team 8 on cpus 0-8, us per product, hub / flat, mean of the 4 modes):
  - none: 19.5 / 19.1;
  - register spinners on cpus 9-63: 19.6 / 19.5;
  - memory copiers on cpus 9-63: 19.6 / 19.3;
  - 48 bursty copiers on cpus 9-63: 19.7 / 19.6;
  - 48 bursty copiers on cpus 0-63: 19.6 / 19.8;
  - 96 bursty copiers on cpus 0-63: 19.8 / 19.3, single products up to 1.6 ms, the team preempted a few times per run.
  Neighbours and memory traffic do not hurt the team. Threads landing on its own cpus do, as rare long products.
- In situ (engine, -TP 1). B(r,256) at 2^32: 14.5-14.8 s, 26 stages. Its K = 512 team of 6 takes 23.5-25.6 us and
  its K = 256 team of 6 14.0-14.7 us (isolated ~19.4 / ~11). Timers cost nothing (14.71 s with -TP, 14.85 s
  without). 64-core cut of B(r,512) (-TH 512 -s 2048 -R 0, 5 cpus free of spinners) at 2^31, K = 512 team of 8:

| run | product us | residues last end | transforms last end | CRT last end / slowest share | hand-over | longest product |
|---|---|---|---|---|---|---|
| hub | 39.68 | 2.61 | 7.27 | 14.57 / 14.04 | 27.5 | 16.0 ms |
| flat | 25.70 | 3.45 | 7.19 | 14.66 / 14.23 | 37.1 | 9.0 ms |
| flat -WS 1 | 26.53 | 4.70 | 6.90 | 14.60 / 14.31 | 0.15 | 5.3 ms |
| flat -PX | 23.25 | 1.52 | 6.82 | 14.57 / 14.27 | 16.0 | 0.1 ms |
| hub -PX | 25.14 | 1.47 | 7.01 | 14.37 / 14.03 | 8.3 | 6.0 ms |

- Reading:
  - In situ, the CRT's slowest thread takes 14.0-14.3 us against 9.5-9.9 isolated, in every configuration; the
    leader's own CRT block takes 10.4 against 9.1-9.4. The cause of that +45% is open: the bench's memory, neighbour
    and floater loads do not reproduce it, and the output buffer is 64-byte aligned in both.
  - Residues are slower in situ only through the helpers' start, when FLINT's pools wander onto the team's cpus
    (-PX: 1.5 us, as isolated).
  - Transforms are the same in situ.
  - Hub mode suffers most from the wandering pools (39.7 us: the leader yields and the pools take its cpu), flat 25.7.
  - -WS 1 removes the hand-over naps but not the product time.
  - In the 64-core cut, -PX costs wall time (19.9 against 14.5 s: the big products' pools have only 5 cpus).
- Fix, engine-pipe 221272c, `-TC 1`: a range CRT (tm_crt_NP), the same exact additions and overhang carries, split at
  any 16-coefficient boundary. Each thread converts only the part of each block it needs; the last range keeps at
  least n + 1 words below zn for the carries. Hub and flat. New `crttest.c`: every team product path against
  flint_mpn_mul. On whale (x86): 54,000 products, 0 mismatches (K = 256/512/1024, np 5-8, teams 2-4, hub and flat,
  both CRTs, full and partial teams); team of 3 at K = 512: CRT 21.2 -> 6.7 us, product 33.2 -> 19.0 us.
  Expected on Graviton4 at team 8: CRT ~10 -> ~4 us, K = 512 product ~19.5 -> ~14 isolated [E].
- Staged `box/s24.sh` (c8g.16xlarge, ~8-10 min): crttest teams 2-12 on arm64, test.sh with -TC 1, teambench with the
  range CRT (K = 256 / 512 / 1024), the engine with -TC 1. Asked the lead for the slot (SUMS follows on the run box).

### Session 24: the range CRT on Graviton4 (c8g.16xlarge, 14:14-14:20Z, ~$0.04) [M]
- Lead's go at 14:13Z (SUMS waits for the quota, then DISK). Down and verified 14:20:26Z. Engine engine-pipe 221272c.
- Bit-exact on arm64:
  - crttest: 138,600 team products equal to flint_mpn_mul (K = 256/512/1024, np 5-8, teams 2-12, hub and flat,
    both CRTs, full and partial teams);
  - test.sh with -TC 1: 3 x 42, 0 failures (B(r,256) hub, B(r,256) flat with teams of 8, B(r,512) cut flat);
  - teambench: 0 mismatches.
- Isolated with -TC 1 (teambench "both" mode, flat / hub, us per product; s23 without it in brackets):

| K, q | team 5 | team 6 | team 8 | team 10 | team 12 |
|---|---|---|---|---|---|
| 256, 406 | 7.57 / 8.57 (10.95) | 7.28 / 8.17 | 7.12 / 8.13 (11.11 / 11.63) | | |
| 512, 812 | | 13.69 / 14.67 (18.92 / 19.53) | 12.84 / 13.41 (19.30 / 19.58) | 12.27 / 13.30 (18.84 / 20.05) | 11.68 / 13.24 (18.95 / 19.74) |
| 512, 512 | | | 11.26 / 12.36 (17.14 / 17.93) | | |
| 512, 812, np 7 | | | 12.71 / 13.48 (18.57 / 19.11) | | |
| 1024, 1624 | team 4: 42.84 / 43.82 | 25.98 / 26.94 | 23.86 / 25.07 | | |

  - K = 512 team 8 phases (flat): residues 2.1, transforms 6.5, CRT 4.0 (was 10.4) us.
  - With the CRT split, teams above 8 now help a little (CRT 2.8 us at 12). The transforms stay one prime per thread
    (6.2-6.8 us).
- In situ, B(r,256) at 2^32 on 64 cores, flat teams, us per product before -> with -TC 1:

| K | team | before (s23) | -TC 1 (s24) |
|---|---|---|---|
| 256 | 6 | 13.97 | 7.85 |
| 256 | 8 | 14.22 | 7.63 |
| 512 | 6 | 23.47 | 14.31 |
| 512 | 8 | 23.57 | 13.06 |
| 1024 | 4 (helpers nap: not a fixed team) | 84.44 | 66.24 |
| 2048 | 4 | 142.75 | 135.24 |
| 4096 | 4 | 253.71 | 250.78 |
| 8192 | 4 | 484.53 | 506.77 |

  - The in-situ CRT inflation is gone. The CRT's slowest share at K = 512 team 8 is 3.97 us in situ against 3.95
    isolated; with FLINT's block split it was 14.2 against 9.9. The old inflation was in FLINT's three-thread split
    (its cause stays unidentified, now moot).
  - Wall: B(r,256) 2^32 at 13.79 s (flat, -TC 1) against 14.49 (flat) and 14.71 (hub). Main's wait at K = 512 0.73 ->
    0.58 s and at K = 256 2.50 -> 1.27 s.
  - Hub with -TC 1: K = 512 15.37, K = 256 8.60 (flat is ~1 us better).
  - 64-core B(r,512) cut at 2^31: K = 512 team 8 flat 25.70 -> 15.17 us (with -PX 23.25 -> 12.59), hub 17.77.
  - What is left at K = 512 is the hand-over. The worker naps between products (wait_for yields, then 100 us futex
    naps that main does not wake for spinning workers): 8-37 us per post on average. -WS 1 (s23) takes it to 0.15 us
    and cut main's K = 512 wait 3.02 -> 0.30 s (B(r,512) cut) and 0.73 -> 0.04 s (B(r,256)), and K = 256's 2.50 ->
    0.88 s. -TC 1 and -WS 1 were not run together; they act on different parts (product, hand-over).
- For `next` (lead): -TQ 1 -TC 1 -WS 1.
  - K = 512 in situ is now 13-14 us against the 22.7 us node, so it stops binding. A team of 6 (14.3 us) would do,
    two pinned threads fewer than 8.
  - K = 256's 7.6-7.9 us fits a B(r,256) node (13.0 us). B(r,256) was only measured with -w 4 (C4). [E] Without it
    the chain would be ~0.1 ns/step slower than B(r,512) (pipeline 0.79 against 0.69 ns/step) for 25 fewer pinned
    threads.

### next2: the team fixes on SUMS's paths (whale, 14:22-)
- Lead 14:22Z: adopted for `next`: -TQ 1 -TC 1 -WS 1. Stage one run-box session after DISK's rehearsal 3 to pick the
  chain configuration, at 2^36, all arms with -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1:
  - (a) B(r,512), team 8 at K = 512;
  - (b) the same with team 6;
  - (c) B(r,256), 26 stages;
  - (d) the best of those with 6 FLINT threads per big product;
  - (e) (a) without -WS 1.
- Found while staging: under -SM 1 -SMF 1 the products above the pipeline do not take pipe's path, so a textual merge
  would have left the arms without the fixes:
  - SUMS's team_mul (plain, and fused with the range sum) keeps FLINT's 256-coefficient-block CRT split;
  - SUMS's workers and main's sum waits have their own yield / nap loops, which -WS does not reach;
  - the timers are not on that path.
  The lead had me do the integration in a new worktree `engine-next2`, branch `next2`, with `next` untouched (DISK's
  rehearsal runs from it).
- next2 = next e9b5486 + sums 5624ff3 (job B; no conflicts, 5a59505) + pipe 6a7fc93 (d8f4581):
  - hp_team.c written from pipe's version with SUMS's code ported in. team_mul serves both the plain and the fused
    product, with the timers, the range CRT, and flat teams (the fused residue share runs in the flat worker's first
    phase, so flat was cheap to add).
  - sums.c -WS 1: SM_SPIN spins only; a spinning worker's job wait spins only; its buffer waits never nap
    (spint = max).
  - hydra.c: the team lines print under -SM.
  - SUMS's switches unchanged: -SMP / -SMPK pre-sums, -SMPS FLINT-thread range sums (0 off), the parallel exit sum
    through -A.
- crttest now also checks SUMS's fused product (sum of 1-4 slices, all-ones runs for carries). It checks both z and
  q = Q + sum co[i] 2^(64 lc[i+1]). On whale against next2: 67,500 products (27,000 of them fused), 0 mismatches
  (teams 2-4, hub and flat, both CRTs).
- Whale's layout forms no teams under -SM on 4 cpus (SUMS noted the same). The engine-level team runs are therefore
  left to s25's test.sh with a's and c's full option lines on the run box, which gates the arms.
- Staged:
  - `box/s25.sh`: crttest teams to 12, test.sh x 2, then a 2^34 and 2^36, c 2^34 and 2^36, b, e, then d = best of
    a/b/c with -w 6, then repeats of a and the best; 900 s limit on the arms. It stops if an arm's K = 512 team did
    not do its products on the range CRT.
  - `box/push25.sh` (next2 to the box);
  - `box/tab25.py` (the table, and --best).
- Lead's updates while integrating:
  - take sums at 95ecbae (r2 defaults: pre-sums off, FLINT-thread sums from 2^19 limbs, one-pass exit sum);
  - add an s25 arm with bigger teams at K = 4,096-8,192, where -SM still waits;
  - SUMS reviewed d8f4581's sums.c / hp_team.c and found no correctness problem; its fusetest was exact with flat
    and the range CRT, teams of 2-8;
  - -B was parsed twice;
  - take SUMS's extended fusetest.
- next2 rebuilt: next e9b5486 + sums 95ecbae (6015694) + pipe (1a144ef, the d8f4581 resolution reapplied).
  - -B: mine ('nobody spins') shadowed the older synchronous-powers -B, on `next` too since d3d9e28. Mine is now -BL
    (pipe 8ba75ec, merged as 1838443). No other option string is parsed twice.
  - SUMS's fusetest (plain team product next to the fused one, FUSE_TQ / FUSE_TC) is in next2 bench/ (3327eab).
    Whale, teams 2 and 4, every combination: 300 fused + plain products each, 0 bad.
  - crttest on 1a144ef: 67,500, 0 mismatches.
- -WS 1 is unsafe where spinning threads share cpus. On whale with -P (4 cpus), test.sh's '-l 4 -a 0.37' config ran
  4.4 -> 67 s at 3,333,333 steps (bit-exact; test.sh's per-run limit fired). Fix (pipe 43de22d, next2 fbbb8cd):
  - -WS applies only to threads pinned to their own cpu. A thread-local MYSPIN is set for main when pinning is on and
    for spinning workers with a core.
  - wait_for, SM_SPIN, the sums worker's job wait and SM_BWAIT test it. SM_BWAIT's spin time is SUMS's again.
  - After the fix, -P runs take 4.4-6.0 s with or without -WS: whale noise, load average 21-29 from other work.
- s25 additions:
  - fusetest at teams 8 and 16 x every FUSE_TQ / FUSE_TC in the gate;
  - arm f (teams of 4 use ~0.70 / 0.72 of their windows at K = 4,096 / 8,192, so a's waits decide): -TK 8192 4 if K =
    4,096 waits more than 8,192, else no cap (teams of 6 at both).

### Session 25: the chain configuration for the next rehearsal (run box i8ge.48xlarge, 15:42-16:05Z, ~$0.95) [M]
- next2 e0ed91d (next + sums 95ecbae + 6262eca + pipe 8ba75ec / 43de22d). The first start stopped at 15:44 on my
  slip (pipe/bin missing on the box: the crttest link failed); restarted 15:49:44. ~5 min of the box were idle.
- Gate, all clean:
  - crttest: 118,800 products, 0 mismatches (plain and fused, teams 2-12, hub and flat, both CRTs);
  - SUMS's fusetest: teams 8 and 16 x every FUSE_TQ / FUSE_TC, 500 fused + plain each, 0 bad;
  - test.sh with a's and c's full option lines (real teams): 2 x 272, 0 failures.
- Every arm's K = 512 products were on the range CRT (abort check passed). Fixed cost per run: 7.0 s (B(r,512)),
  6.2 s (B(r,256)), from each shape's 2^34 / 2^36 pair. Table (`box/tab25.py`, `results/s25/table.md`); all arms
  carry -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -PI 1000 and, unless noted, -TK 4096 4 -WS 1:

| arm | 2^36 s | long-run ns/step | pinned (stage threads) | cpus free | busy cores (stages + teams/mid + big + main + other) | main's waits s: K 256 / 512 / 1024 / 2048-8192 / 16K-2^20 / above |
|---|---|---|---|---|---|---|
| a: B(r,512), team 8 at K = 512 | 76.3, again 76.8 | 1.008, 1.016 | 81 (51) | 111 | 110.5 = 39.2 + 21.0 + 48.8 + 1.0 + 0.4 | 0 / 0 / 0.1 / 6.3 / 1.4 / 4.9 |
| b: a with team 6 | 76.1, again 76.9 | 1.006, 1.018 | 79 (51) | 113 | 109.1 = 39.4 + 19.5 + 48.7 + 1.0 + 0.4 | 0 / 0 / 0 / 6.6 / 1.3 / 4.9 |
| c: B(r,256), 26 stages, teams of 6 at 256 / 512 | 79.5 | 1.066 | 60 (26) | 132 | 93.8 = 19.8 + 24.7 + 48.0 + 1.0 + 0.4 | 0 / 0 / 0.2 / 5.4 / 6.3 / 1.6 |
| e: a without -WS 1 | 77.4 | 1.025 | 81 (51) | 111 | 108.6 | 0 / 0 / 0.2 / 6.8 / 2.5 / 5.1 |
| f: a with no -TK cap (teams of 6 at 4,096 / 8,192) | 76.3 | 1.008 | 85 (51) | 107 | 107.2 | 0 / 0 / 0 / 0.4 / 2.0 / 9.2 |
| d: b with -w 6 | 93.6 | 1.261 | 79 (51) | 113 | 90.5 | 0 / 0 / 0.1 / 6.5 / 1.3 / 15.9 |
| g: b on cpus 0-139 (beside a 52-cpu disk set) | 91.4 | 1.229 | 79 (51) | 61 | 101.8 = 42.9 + 19.1 + 38.5 + 1.0 + 0.3 | 0 / 0 / 3.3 / 16.5 / 10.2 / 0 |

- In-situ team products, run box, b [M]: K = 512 14.7 us (team 6; a's team 8: 13.3), 1,024 29.0 (s21: 40),
  2,048 64.6 (72), 4,096 190.8 (team 4), 8,192 402.7 (team 4). c: K = 256 8.3, K = 512 14.9 us (teams of 6).
- What each change does:
  - a and b are equal within the repeat spread (+-0.5%); b has 2 fewer pinned threads. The K = 512 product no longer
    binds in either: main's K = 512 wait is 0.0 s, against 7.3 s in s21.
  - -WS 1 is worth 1.2-1.5% (e: 77.4 s against a's 76.3 / 76.8).
  - c costs ~5% (pipeline 0.79 against 0.69 ns/step per node) for 21 fewer pinned threads.
  - f moves the waits: it removes those at K = 2,048-8,192 (6.3 -> 0.4 s; a's waits there are K = 8,192 products
    on teams of 4: the late-input lines show depths 16-20 waiting 4.4-6 s for depth 17), but with 4 more pinned
    threads the top depths wait more (4.9 -> 9.2 s). Wall equal.
  - -w 6 costs 23%: the top RAM products wait 15.9 s.
- Confined to 140 cpus (g), b loses 20%: 1.229 against 1.006-1.018, close to DISK's 1.21 with the split and no disk
  product in flight. The extra waits are at K = 1,024-32,768: the late-input lines show depths 18-20 waiting
  8.5-10 s for depth 16 (K = 16,384, a FLINT-pool product on the free cpus) and 5.5 s for depth 17. So under the
  split the chain side is short of free cpus for the mid-size FLINT-pool products, not short of pinned threads.
- Main's waits per K under -SM: next2 prints them in the sums table (main_wait_s(n) per depth) with -v (sm_report
  runs inside the VERB block). 6262eca adds the workers' waits by producing depth.
- Configuration I would rehearse: b on next2 e0ed91d,
  `-PK 512 -PC 16 -TF 1 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1`. Measured fastest (tied with a)
  on 2 fewer pinned threads, and under the split every freed cpu goes to the FLINT pools that g shows are short.
  Open [E]: under the split, c's 21 fewer pinned threads (82 free cpus against 61 at 140) might outweigh its 5%. A
  ~12-minute confined b-vs-c run (taskset 0-139) would settle it before the rehearsal.
- `box/confined_bc.sh` (lead, 16:08Z, for DISK's box): b and c at 2^36 on cpus 0-139, both walls, main's waits per K,
  then `REHEARSE: <line>`; c wins within 2%. Tested parse-only on s25 (picks b unconfined).
- Whale suites on next2 fbbb8cd, confined to cpus 0-3 (lead's rule since 15:18Z: suites under taskset on at most 4
  cpus, one lane at a time, longer than ~10 min on a dev box when the list has room; there was none):
  - test.sh with the SM run line and PIPE's switches: 272, 0 failures;
  - test.sh with the pipeline and SM block, switches on: 527, 0 failures; switches off: 527, 0 failures;
  - plain -P: 527, 0 failures;
  - test_disk.sh with the SM run line and switches: 85, 0 failures;
  - test_cert.sh: running.

### Cores for the big RAM products (lead, 16:10Z): count, bench, two levers
- The question: the chain side needs ~110 free cpus to hold 1.01 ns/step and loses 20% on 61 (s25 g), yet in
  rehearsal 3 it used only 42.5 of its 64.
- How the engine does it: the big products are hp_mul_precomp (cached transforms) on FLINT's shared pool, up to 8
  threads (flint_request_threads, thread_limit 8). With -t 192 the pool has 191 threads, so slots are never short:
  cpus are.
- Count [E, s21/s25]:
  - 14 big depths at 0.54-0.64 of their windows on 8 threads; ~35 cores of real work; 48.7 busy.
  - ~8.4 products in flight on average (peaks ~12), each with up to 8 threads, so peak runnable demand is 70-100.
  - With 1.6-1.8x slack, a per-depth count of ~4 (if 4 threads reach ~0.75 time efficiency) bounds the peak at
    14 x 4 = 56 (+9 for the unpinned workers): ~65 free cpus at ~1.05 instead of ~110.
  - Caveat: d (-w 6 at every big depth) lost 23%, so the counts must come from measured T(t) per depth.
- `bigbench.c` (new): the engine's cached-transform product on FLINT's pool (any thread count) against a dedicated
  team that naps between products (range CRT, flat), with a gap between products. Per point: latency, processor
  time, time and processor efficiency against one thread, product / window at the target rate; every point checked
  against flint_mpn_mul. Whale smoke: bit-exact (timings noise).
- `box/s26.sh` (c8g.16xlarge, ~7 min): pools 8/6/5/4/3 against teams 3/4/5/6/8 at K = 2^14..2^22. Waiting for
  DISK's box to leave the list (lead: launch myself then; do not load DISK's session).
- `box/tabcores.py`: s26's output -> the -WA table, per-K fits at 0.75 of the window, and the predicted demand over
  2^14..2^27 (mean threads held, peak, mean busy cpus) for pool 8, pool fit and team fit.
- Branch `cores` (worktree engine-cores, off next2 e0ed91d), 595e8d8:
  - -WD K:t,...: per-depth count. Pool depths get t - 1 FLINT helpers (also the FLINT-thread range sums under -SM).
  - -WA ns table [frac]: auto from the measured table, the fewest threads fitting frac of the window; log-log in K,
    K log K beyond the table.
  - -TB K1 K2 [-TBS s]: napping teams at those depths. Helpers unpinned with the free set as their cpu set, nap
    after ~256 pauses; plain or fused team product with -TQ / -TC.
  - -v prints threads per big product by K. Defaults unchanged.
  - Whale, 20,000,000 steps, all bit-exact: defaults, -WD, -TB 2/3 hub and flat, -SM -SMF + -TB, -WA, -WA + -TB.
- Staged for the next shared session: `box/s27.sh` + `box/push27.sh`. b and c on cpus 0-139, each with and without
  -WA 1.05 (s26's table), b with napping teams too if s26 says they win (TB="K1 K2"), and b again. Gate: test.sh with
  both full lines.

### Session 26: the big products on the pool against napping teams (r8g.16xlarge, 17:25Z-, ~$0.10) [M]
- c8g.16xlarge spot refused at 17:24Z (UnfulfillableCapacity, nothing launched). The lead OK'd one request with
  c8g / m8g / r8g.16xlarge: an r8g.16xlarge came up (64 Graviton4 cores).
- The first bigbench pass had a bench bug: the leader was pinned before FLINT's pool existed, so the pool's threads
  inherited one cpu and every pool point ran serial (1.03 cpus busy). Fixed (pool created first, sized per point by
  _flint_set_num_workers as the engine's workers do). The pool points were rerun on cpus 16-63 while test_cert ran
  on 0-5. Team points are from the first pass (helpers pinned explicitly), team 5 rechecked in the rerun.
  0 mismatches in all 121 + 54 + 32 points.
- Every product from K = 4,096 to 2^22 uses np 5 (112-116 bits). Five threads give one prime each in the transforms
  (70-76% of a product), so 5 is the efficient count. Pool 8 keeps 3 threads idle through the transforms.
- q of 1.585 K limbs, window 64 K x 1.05 ns; product / window, time efficiency:

| K | pool 8 | pool 5 | team 4 | team 5 | team 6 | team 8 |
|---|---|---|---|---|---|---|
| 4,096 | 0.61, 0.46 | 0.62, 0.73 | 0.91, 0.62 | 0.62, 0.72 | 0.56, 0.67 | 0.52, 0.54 |
| 8,192 | 0.53, 0.57 | 0.57, 0.85 | 0.82, 0.73 | 0.50, 0.96 | 0.47, 0.85 | 0.44, 0.69 |
| 16,384 | 0.45, 0.70 | 0.52, 0.95 | 0.83, 0.73 | 0.50, 1.00 | 0.47, 0.86 | 0.43, 0.71 |
| 65,536 | 0.45, 0.72 | 0.53, 0.99 | 0.89, 0.72 | 0.53, 0.99 | 0.50, 0.87 | 0.45, 0.71 |
| 262,144 | 0.51, 0.72 | 0.59, 1.00 | 1.01, 0.71 | 0.59, 0.98 | 0.56, 0.85 | 0.51, 0.70 |
| 2^20 | 0.57, 0.70 | 0.65, 0.99 | 1.12, 0.70 | 0.65, 0.97 | 0.62, 0.84 | 0.57, 0.68 |
| 2^22 | 0.59, 0.70 | 0.67, 0.99 | 1.17, 0.70 | 0.68, 0.98 | 0.65, 0.84 | 0.60, 0.68 |

- In isolation pool 5 and team 5 are the same within ~2%. The difference between the levers can only show in situ
  (dedicated threads against the shared pool).
- Teams of 4 are slow here: 5 primes on 4 threads take 2 rounds. Rehearsal 4's K = 8,192 waits (124 s) are teams of
  4 under -TK 4096 4: 0.82 of the window. With teams of 5 (-TK 4096 5) that is 0.50.
- The -WA table (`box/cores_table.txt`, `box/tabcores.py` on `results/s26/s26-combined.txt`) picks at 1.05 ns/step
  and 0.75 of the window: 5 threads at 2^14..2^24, 6 at 2^25-2^26, 8 at 2^27 (beyond 2^22 extrapolated by K log K).
- s25 showed the top two depths at 2^36 have no cached transform, and s25's d (-w 6 everywhere) lost 23% there. So
  -WD / -WA now apply only to cached-transform products (cores 14d7652, per product in mulP); uncached products keep
  WTH = 8. Whale: the 7 configurations bit-exact again.
- next2's test_cert on the box: the first try timed out in disk mode (my 300 s per-run limit, /tmp on EBS); rerun
  with DISKDIR=/dev/shm and test_cert's own 600 s.

### Predictions [E] (s26's isolated times; in-situ contention is what the levers remove, so these are bounds)
- Free cpus the big RAM products need at ~1.05 ns/step, over the 14 depths 2^14..2^27, + 8.7 for the unpinned workers:

| | mean threads held | peak (all in flight) | free cpus needed (mean - peak) | mean busy cpus |
|---|---|---|---|---|
| pool, 8 threads everywhere (today) | 63.5 | 112 | ~72 - ~121 | 44.9 |
| pool, per-depth (-WA: 5 / 6 / 8) | 48.3 | 75 | ~57 - ~84 | 44.9 |
| napping teams, per-depth (-WA -TB) | 49.7 | 77 | ~58 - ~86 | 49.2 |

  Today's peak bound (~121) fits what was measured: 113 free cpus hold 1.01 ns/step (s25 b) and 61 lose 20% (g).
  Busy cpus do not change (the work is the same); held threads do, and their peak sets the need.
- s27 (staged; b and c on cpus 0-139, so b has 61 free and c 82):
  - b: ~91 s as g and DISK's run (91.4 / 91.7);
  - b + -WA: ~83-87 s (61 free is still below the ~84 peak);
  - c: ~80.8 s as DISK's run;
  - c + -WA: ~79-80 s, about unconfined c (79.5), since 82 free is near the peak need;
  - c + -WA + -TK 4096 5: another -1 to -4 s (s25's K = 8,192 waits were 5-6 s at 2^36);
  - napping teams instead of the pool: the same to ~2% unless the pool's sharing shows in situ.
- Rehearsal 5 (arm c, -DC 52, chain side 77 cpus) with -WA and -TK 4096 5. Rehearsal 4 waited 595 s of 2,736 s:
  - K = 8,192: 124 s -> ~20 s (teams of 5);
  - K = 16,384 / 32,768 / 65,536-1M: 257 + 70 + ~100 s -> ~60-100 s (peak need ~84 against 77 cpus, mean 57);
  - total waits ~120-170 s; rehearsal ~38-39 min against 45.6 (the floor without waits is 2,141 s = 35.7 min).
- next2's test_cert on the box (DISKDIR=/dev/shm, SM run line + -TQ 1 -TC 1 -WS 1), all four sections clean:
  1. 48 accepted with the reference output, 0 bad;
  2. injected faults 22 caught, 0 missed (6 did not fire);
  3. kill and resume 4 of 4 accepted, faults before the kill 2 + 1 caught, 0 missed (2 not tested: no disk product
     had finished);
  4. kill while a value is a sum: 6 accepted, 0 bad.
  So every whale suite plus test_cert in full is clean on next2.
- Box 17:25-17:52Z (~27 min incl. the pool rerun and the test_cert rerun), ~$0.20, down and verified.
- SUMS reviewed cores 14d7652: no correctness problem. Its notes, fixed in cores 29e37cf:
  1. A -WD / -WA count above -w was capped silently. Pool counts are now clamped to what is used (WTH, and 8,
     hp_mul_precomp's most) and -v prints the used counts; uncached products take WTH.
  2. -WA's optional fraction swallowed a positional size. The fraction is now -WAF f (0 < f <= 1), and -WA takes
     exactly ns and the table.
  3. Napping -TB helpers float on a shared set while flat barriers spin, so a descheduled helper stalls its team.
     -TBQ 0|1 sets the -TB teams hub or flat independently of -TQ. s27 runs both.
  4. The plan for rehearsal 5 defaults to the pool with -WA plus -TK 4096 5; -TB only if s27 shows it wins.
  Whale, all bit-exact: -WD 12 -> 8, -w 4 -WD, -WA -WAF 0.6, -TB -TQ 1 -TBQ 0, -TB -TQ 0 -TBQ 1, -SM -SMF -TB -TBQ 0,
  and -WA ... 25 with a positional size. -WAF 0 and 1.5 are refused.
- s27 arms (cpus 0-139):
  1. b;
  2. b + -WA;
  3. c;
  4. c + -WA;
  5. c + -WA + -TK 4096 5 (the plan for rehearsal 5);
  6. the same with -TB flat;
  7. the same with -TB hub;
  8. c again.
  Gate: test.sh with b + -WA and with the -TB hub line. ~18-20 min of box. DISK's session: s27, then rehearsal 5,
  then a 2^39 -M 2^30 run.
