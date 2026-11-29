# SUMS lane log

## STATUS of branch `next` for DISK's rehearsal (kept current; whale suites, 4 cpus, -P)

**PASS (11:41Z): every whale suite on `next` 9e17360 has 0 failures.**

- `next` = 9e17360 (integration cb8f860 + pipe d3d9e28 + sums 7ec66f3 + fix 9e17360). **Frozen** from 12:00Z until
  DISK's session ends.
- whale suites on 9e17360 (SM options as in the run line: `-SM 1 -SMF 1 -UW 1 -TK`, with `-P -PK 32 -PC 16` for
  whale):
  - test.sh with `-P -PK 32 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 64 2` on every standard config: **272 checks, 0 failures**
    (10:58Z).
  - test_cert.sh (`SM_="-P -PK 32 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 64 2"`), 11:13Z, **all sections pass**: 1. 48 of 48
    accepted with the reference output; 2. injected faults 22 caught, 0 missed (6 did not fire); 3. kill and resume
    4 of 4 accepted (kills at 54, 128, 263 checkpoints, and at 122 with the SM options), faults before the kill
    2 + 1 caught, 0 missed (2 not tested: no disk product finished at the kill); 4. kill while a disk value is a sum,
    resume: 6 of 6 accepted (2 with the SM options), 0 bad.
  - test_disk.sh with `PIPE="-P -PK 32 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 64 2"` on all 12 configs (DISK's -DSUM on by
    default, -NOSUM config, the two -SM configs) and its truncated runs with and without the SM options, 11:26Z:
    **80 checks, 0 failures** (up to 7 disk depths, 526 disk products per config at 25,000,001 steps).
  - test.sh `PIPE="-P -PK 32 -PC 16"` (standard configs with the pipeline + the SM block: 5 SM configs incl. -SMS 1,
    -Z 2, -a 0.37 now really running -SM, and `-SM 1 -SMF 1 -UW 1 -TK 64 2 -T 4`, each also -b 1 / -b 17), 11:40Z:
    **527 checks, 0 failures**.
  - test.sh plain (`-P`, standard configs), 11:41Z: **272 checks, 0 failures**.
  - Not covered on whale: real teams (whale's layout forms none), so -TK with -SMF on teams of 4 at K >= 4,096 is
    left to DISK's test.sh with the full option line on the run box.
- Recommended run line: `bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 3 -U 60 -H 12000 -HK 5
  -PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1` (DISK's -DSUM and store-file pool are defaults).

Lane SUMS: `-SM 1`, sums instead of adds above the pipeline (`../speed/DESIGN.md`, "Sums instead of adds"; model
`../speed/sums_ref.py`). Engine worktree `../engine-sums`, branch `sums` (from `integration`). Labels: [M] measured
(machine, size), [E] estimated. Paths are relative to the research folder.

## 2026-11-12

### Reading
- DESIGN "Sums instead of adds", `speed/sums_ref.py`, `engine-sums/hydra.c` (A, B, Bp, workers, M3), `fftp/pipe.h`,
  `pipe.c` (pipe_A), `dlevel.c` (RAM subtrees are entered through whole-number A() calls), `pipe/M3.md`,
  `pipe/REPORT.md`, the three test scripts.

### First version: carries between ranges (dropped)
- Built the first model's design: worker range sums without the carry from below, carry cells per depth, a wrap
  test, products corrected by (c - v m) P, the carry folded into q' when it had already arrived. Bit-exact at
  2^24 on whale on the first run, plus a self-test of the range sum / fold / correction against GMP (200,000 cases
  with all-ones slices, 8,171 wraps, 0 bad), because wraps essentially never happen with 64-bit limbs (a wrap needs
  the true value's range to be below the carry).
- Then the lead's message: lane DISK found that H^k(2^k q + r) = 3^k q + H^k(r) holds for every r >= 0, so no carry
  is needed at all (model and DESIGN rewritten). Replaced the carry code by the simpler design before any
  timing; the carry version is not kept.

### `-SM 1` as built (no carries) — `engine-sums/sums.c`, included by `hydra.c`
- Roots: every whole-number `A()` with K > PIPEK at a RAM depth, not truncated (the top call, each RAM subtree under
  the disk depths, the whole first children on a truncated right edge). In: one addend (the input); out: the list
  summed once with `add_into`, after all SM workers have drained. Old path everywhere else, untouched.
- `smA(d, V, top, K)`: main posts one job to the depth's worker (sum of the [K, top) range of every addend that can
  reach K, then the product with 3^(64K)), and recurses; the node's output list is [product] + the B part's list.
  `smB`: first child on V cut to [0, K), second child on the first child's whole list.
- Bottom (K <= PIPEK): main waits for every addend, sums [0, K) (in place if only one addend reaches it), gives the
  old `A()` (the pipeline) the sum mod 2^(64K); the excess c becomes one more addend c 3^(64K), from a table built
  at setup (c < 64, every bottom size).
- Buffers: per depth 2-4 product buffers used in turn (`-SMB n`; default 4 up to K = 2^16, 2 above), two bottom
  outputs, the root input, the table. Each write is a version; readers are counted per version (slot v mod 8) when
  main posts the job, and a writer waits until the previous version has no readers. A job counts itself only on
  addends that can reach its range (the exact length if the addend is written at post time, else the producer's
  bound); bounds decide who reads, never how much (lengths read are the exact ones).
- Powers: the size walk's "q is provably zero" does not hold for redundant values (a sum of cut addends can exceed
  2^(64 top)), so with `-SM` every slot of the SM region builds its power (`sm_mark_powers`); a nonzero q at a node
  without a power stops the engine.
- Residue checks (-Q) on SM products as on the old ones (input residue before the reader is released, output after
  publishing). `HYDRA_FAULT` hits the 4th SM product of its depth.
- Workers run one loop for both: SM jobs from a 4-slot ring, and old-path products (w->st), so truncated nodes and
  non-pipeline bottoms keep working with the same threads.
- `-SMS 1` stress: random delays in the workers, and every bottom output Y is stored as two addends,
  Y - (2^(64(n-1)) - 1) and 2^(64(n-1)) - 1: nearly every range sum then overflows into its top limb and the bottom
  excess is frequent and larger (largest 9 at 2^24, lists up to 15).
- `-v`: a second table (per depth: jobs, idle, waits for inputs, sum, waits for readers, product, check, limbs and
  adds per job, overflows, in-place q; main's bottom sums and main's waits by depth of the product it waited for),
  plus main's totals (bottom sums, waits, ring full, posting, exit sums, excess, longest list). `SMDEBUG=1`: a
  watchdog printing every worker's queue and every buffer's versions and readers each 2 s.

### Bugs found on whale
- Deadlock, 2 of 6 runs at 2^24: reader counts kept per version parity alias when a worker falls several jobs
  behind. A worker can: a product that is provably empty (q = 0) never enters a list, so main never waits for it,
  and its job may still be queued while later versions of the same buffer already have readers. The writer of
  version 1 then waited on the readers of version 3. Fix: SM_RDV = 8 slots > the 4-job ring (a later version that
  shares the slot is posted 8 writes later, which the ring allows only once this writer is done).
- The Makefile did not list `sums.c` as a dependency of `bin/hydra`, so the first fix was not compiled (found by the
  watchdog showing the old state); fixed.

### Tests on whale (taskset 4 cpus, nice 19; timing meaningless there: 18 spinning threads on 4 cpus)
- `test.sh` (timeouts added; new SMCONFIGS block, each config also with -b 1 and -b 17, -Z must certify):
  `CONFIGS="-l 1"`, N = 1 63 64 65 127 1000 4097 100003 1000000 3333333 16777216, SM configs
  `-PK 32 -PC 16 -SM 1`, `-PK 64 -PC 16 -SM 1 -SMS 1 -a 0.37`, `-PK 48 -PC 16 -SM 1 -Z 2`,
  `-PK 32 -PC 8 -PU 16 -SM 1 -SMS 1 -l 2 -T 3 -TL 64 -TH 100000`: **176 checks, 0 failures**.
- 2^24 `-PK 32 -PC 16 -SM 1`: 12 runs in a row bit-exact after the deadlock fix.
- After the no-carry rewrite, the wait fix and the power fix (below): `test.sh` again 112 checks, 0 failures
  (whale, `-P`: on whale the engine's pinning does not respect taskset, so whale runs use -P from here on).

### Workers' waits without yield loops (commit 5840c83)
- Workers waiting for an input or for readers spin 4096 times, then nap on one futex word that every product
  publication and every job's release of its inputs bumps (wake-all, 100 us timeout). PIPE had measured yield
  loops as system time and slower team products (M3 session 10).

### Box session 1 (dev box r8g.12xlarge: 48 Graviton4 Neoverse V2 cores, 384 GB, THP always; BOX=sums, spot, from 07:55Z)
- c8g.12xlarge (96 GB) cannot hold 2^36 (peak RSS 107.8 GB measured below), so `BOX_TYPES="m8g.12xlarge
  r8g.12xlarge"`; the fleet gave r8g.12xlarge (same cores as c8g). `sums/box/push.sh`, `sums/box/s1.sh`.
- Configuration B(r,256): `-PK 256 -PC 16 -k 256 -TL 256 -PI 1000 -t 48`. On 48 cores no team fits (47-49
  spinning threads already): every product above the pipeline is one thread, and the chain is product-bound
  (main waits ~43 s of ~65 at 2^34), as PIPE found on this box.
- 2^34 off 64.89 s [M]. 2^34 -SM 1 **88.24 s** [M], peak RSS 43.6 GB against 28.3: main waited **25.2 s for a
  power** at the start. Cause: `sm_mark_powers` marked every slot of the SM region needed, so the power thread built
  the largest powers (3^(64 2^28), with transforms) first, and the root's job asked for its power though its q was
  zero. Fix (20fd984): no blanket marking; the size walk (mark) gets 8 bits of slack on a first child's input under
  -SM (a sum of cut addends exceeds the true r by less than (#addends - 1) 2^(64K)); a job asks for its power only if
  an addend can reach K.
- 2^36 off 309.17 s [M] (user 9630 s, sys 480 s, peak RSS 107.8 GB).
- Operational: stopping a session with `pkill -f <script name>` from an ssh command kills that ssh's own shell first
  (its command line contains the name); the old session went on and overlapped with the next one for ~2 min.
  Those runs are discarded (results/s1/s2time-overlap.txt). Kill by pid from /proc instead (ps hung on the box
  while a 100 GB process was faulting).

### Box session 2 (same box, engine 20fd984)
| 48 cores, B(r,256) | wall s | user s | sys s | peak RSS GB | main: adds or bottom sums s | main: waits for products s |
|---|---|---|---|---|---|---|
| 2^34 off (s1) | 64.89 | 2159 | 112 | 28.3 | 3.4 | 43.0 |
| 2^34 off (s2, repeat) | 64.57 | 2157 | 113 | 28.2 | 3.4 | 42.7 |
| 2^34 -SM 1 | 63.97 | 2163 | 80 | 27.9 | 0.60 | 44.4 |
| 2^34 -SM 1 -SMB 2 | 64.35 | 2171 | 81 | 27.8 | 0.60 | 44.1 |
| 2^36 off (s1) | 309.17 | 9631 | 480 | 107.8 | | |
| 2^36 -SM 1 (s2) | 287.77 | 9762 | 369 | 101.8 | | |
- Bit-exact: the same bits and mod4 in every pair.
- 2^34 per depth (main's waits, s, off -> -SM): d14 1.6 -> 2.2, d15 7.6 -> 6.4, d16 0.95 -> 0.6, d17 1.2 -> 3.2,
  d18 1.7 -> 7.4, d19 4.5 -> 9.8, d20 (K = 256, the pipeline's own depth) 25.2 -> 14.2. The waits moved up from the
  pipeline's depth to K = 512-2,048, where the worker's range sum now sits in front of its product, and the total is
  unchanged: the lead's warning, measured, on a box where those products are single-threaded and late anyway.
- Workers' range sums at 2^34 (per job): K = 256 0.48 us (887 limbs, 3 addends), 512 0.86 us, 1,024 1.5 us,
  2,048 2.7 us; 2 addends per job above the bottom depth, 3 at it. Products per job: K = 256 31.6 us.
- Main thread with -SM: user 49 s, sys 15 s (it spins in its waits) against user 28 s, sys 22 s off.
- Tests on the box: test.sh PIPE="-PK 256 -PC 16" (standard configs + the SM block) 476 checks, 0 failures;
  test.sh PIPE="-PK 256 -PC 16 -SM 1" SMCONFIGS="" (-SM 1 on every standard config) 272 checks, 0 failures.
- 2^36 [M]: off 309.17 s (session 1) against -SM 1 287.77 s (session 2), -6.9%, same bits/mod4; to be repeated in
  one session (session 3) before it counts.

### Range sums at the team depths (lead's warning: PIPE's Intel session with M3 moved main's adds into main's waits)
- `-SMTS L` (commit 20fd984): range sums of >= L limbs split over the depth's team by limb chunks (one extra team
  round trip), the chunks' carries passed up serially (usually one limb each).
- `-SMF 1` (commit 3de0773): the range sum fused into the team product's residue pass (`hp_mul_precomp_team_sum`,
  `fftp/hp_team.c`). Thread i owns a limb chunk of q whose ends are coefficient boundaries (multiples of
  lcm(64, bits x rounding) / 64 limbs: 7-29 limbs for the profiles in use), so its coefficients read only its own
  limbs; it sums that chunk of every addend, converts it, and puts the chunk's carry c (worth c 2^(64 L_i+1)) into
  its own last coefficient as c 2^bits (a redundant coefficient: the residues get c (2^bits mod p) added). The top
  thread writes its carry into q's top limb. No limb-level add before the product, no extra round trip.
  Exactness needs headroom in the profile's bound: the profiles hp_pick chooses at the team depths [M, whale]:
  K = 256 (5 primes, 112 bits), 512 and 1,024 (6, 136; bn_bound 144.8 M limbs against ~0.8-1.6 K), 2,048 (5, 112;
  32.8 M), 4,096-16,384 (5, 116; 132,790 against 6.5-26 K). The code checks min(an, bn) + 64 x 16 x 64 <= bn_bound
  and otherwise takes the serial path. The residue check uses q = Q + sum c_i 2^(64 L_i+1).
- `bench/fusetest.c` against GMP (whale, 4 cpus): team sizes 1, 2, 3, 4, 6, 8; K = 256, 512, 1,024, 4,096, 8,192;
  2-8 addends with all-ones and random limbs; 1,300 products, 0 bad, up to 971 chunk carries per run; the redundant
  q checked too.
- whale cannot form a team inside the engine (the layout needs a core per spinning thread), so the engine paths
  with -SMTS and -SMF are tested on the box (session 3).

### Box session 2's end: spot reclaim (08:32:12Z)
- The r8g.12xlarge was reclaimed during test_disk.sh (Server.SpotInstanceTermination). Lost: the disk and
  certificate test results and the -v profile of the 2^36 -SM run (its summary line had been read). `box.sh down`:
  nothing left. Session 3 never started.

### Box session 4 (m8g.12xlarge, 48 Graviton4 cores, 192 GB; 08:36-08:59Z; trimmed: DISK needed the quota)
- engine 3de0773; `sums/box/s4.sh` without its disk/certificate tests (moved to whale). Results `results/s4/`.
- fusetest on the box: team sizes 2, 4, 8, 12, 2,000 products, 0 bad. test.sh SM block with teams (-SMTS 16,
  -SMF 1, -SMS 1, -Z 2, -TF 2 6, -T 8 -SMB 2): 272 checks, 0 failures; at 2^26 the paths are really taken (32,706
  team sums, 32,706 fused products).

| m8g.12xlarge, 48 cores | wall s | user s | sys s | peak RSS GB |
|---|---|---|---|---|
| 2^36 B(r,256) off | 294.20 | 9669 | 490 | 112.7 |
| 2^36 B(r,256) -SM 1 | 290.18 | 9838 | 380 | 101.6 |
| 2^34 B(r,128) teams (`-PK 128 -PC 16 -k 128 -TL 128 -TF 2 6 -T 4 -PI 1000`) off | 54.27 | 1677 | 129 | 28.2 |
| same, -SM 1 | 57.37 | 1691 | 96 | 27.6 |
| same, -SM 1 -SMTS 128 | 56.32 | 1692 | 95 | 27.5 |
| same, -SM 1 -SMF 1 | 56.24 | 1687 | 95 | 27.5 |
- 2^36 in one session: -1.4% (the -6.9% across sessions 1-2 was session-to-session variance: withdrawn).
- The team layout got only two teams on 48 cores (K = 128 of 5, K = 256 of 2); everything above is one thread.

Per depth, 2^34 B(r,128) team layout, us per node (off: worker product, main's add, main's wait at the end of the
node; -SM: the job's wait for its inputs, its range sum, its wait for readers, its product; main's waits at the
bottoms for products of that depth, per node of the depth). Off does not time K < 256 (PROFK).

| K | nodes | off product | off add | off wait | -SM inputs | -SM sum | -SM readers | -SM product | -SM main wait | -SMF inputs | -SMF product+sum | -SMF main wait |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 128 (team 5) | 2,097,152 | 14.1 | - | - | 9.6 | 0.40 | 0.01 | 15.3 | 8.5 | 9.4 | 16.3 | 8.1 |
| 256 (team 2) | 1,048,576 | 21.0 | 0.32 | 1.26 | 24.3 | 0.48 | 0.01 | 22.7 | 5.4 | 23.9 | 22.9 | 5.1 |
| 512 | 524,288 | 67.7 | 0.64 | 11.1 | 24.2 | 0.95 | 0.01 | 67.4 | 10.7 | 22.7 | 67.4 | 11.6 |
| 1,024 | 262,144 | 129.4 | 1.31 | 4.1 | 40.2 | 1.48 | 0.01 | 129.2 | 17.0 | 38.5 | 129.2 | 18.3 |
| 2,048 | 131,072 | 234.8 | 2.43 | 6.4 | 82.7 | 2.65 | 0.02 | 234.1 | 7.9 | 77.1 | 234.4 | 10.2 |
| 4,096 | 65,536 | 481.1 | 3.97 | 8.9 | 109.3 | 7.68 | 0.02 | 480.5 | 3.7 | 97.8 | 480.2 | 3.6 |
| 8,192 | 32,768 | 554.2 | 7.63 | 133.0 | 91.9 | 22.9 | 0 | 521.5 | 94.7 | 59.8 | 522.1 | 94.9 |
| 16,384 | 16,384 | 977.4 | 14.9 | 72.0 | 219.0 | 44.4 | 0 | 881.4 | 65.0 | 160.8 | 870.3 | 63.5 |

Main thread, totals: off adds ~3 s (K >= 256), -SM bottom sums 0.69 s (501 limbs, 2.92 adds per bottom); main's
waits -SM 41.0 s (off: not comparable, K = 128 untimed). Main's own cost is gone; the chain is in the products.

Reading:
- Where a product's time goes with -SM: the range sum is small next to the product, 2.6% at K = 128, 2.1% at 256,
  1.4% at 512, 1.1% at 1,024 (0.40-1.48 us). Waiting for readers is nothing (0.01 us). The "inputs" column is the
  job posted early, waiting for the products it sums (main posts without waiting now); it is where the old path's
  main waited, moved to the worker.
- What costs: the **team products themselves run ~8% slower** with -SM (K = 128: 14.1 -> 15.3 us, +1.2 us; K = 256:
  21.0 -> 22.7 us, +1.7 us), three times the range sum in front of them; the single-thread products at K >= 512 are
  unchanged or faster (8,192: 554 -> 522 us). This is the effect PIPE saw with M3 steps 3-4 (team products ~20%
  slower once main runs ahead; cause open). Main's waits rose at K = 256 (1.3 -> 5.4 us/node) and K = 1,024 (4.1 ->
  17.0), and K = 128's products are waited for 8.5 us per bottom.
- Reads of addends from other cores do not dominate: range sums run at 0.5-0.9 ns per limb summed (K = 128: 437
  limbs from 2.92 addends in 0.40 us), against 1.0 ns per limb handed between cores on Graviton4.
- The fused sum (-SMF) removed the separate sum (0.40 / 0.48 us) but not the products' 8%. At K = 128 it cost more
  than it saved (16.3 us against 15.3 + 0.40): a modular power 2^bits mod p for each chunk carry and prime (~0.6 us
  per product with 5 primes); now cached once per profile (commit 18287b0, not measured on a box). At K = 256 it saved
  0.3 us per product.
- Suspected for the slowdown, fixed since (4544cf2, not measured on a box): a worker waiting for an input spun only
  4096 times (a few us), then napped on one futex word that every publication woke (a syscall on the publisher, a
  herd of wake-ups). With the chain at 7-15 us per bottom that is wake latency on every late input. Now each buffer
  has its own word and sleeper count (a wake syscall only if someone sleeps on that buffer) and spinning-class
  workers (K < 2^16) spin ~1 ms before a nap.

### The helper (lead's idea 4), priced from the timers [E]
- Main's bottom sums: 0.603 s at 2^34 B(r,256) (0.57 us per bottom, 1,023 limbs, 3 adds) = 0.035 ns/step;
  0.69 s at 2^34 B(r,128) = 0.040 ns/step. B(r,512) on the run box: ~0.03-0.04 ns/step [E, same limbs per step].
  A helper keeping the running sum of the completed addends' [0, 512) leaves main one prepared block + the last
  product + the excess entry: about half of that, **~0.015-0.02 ns/step** of 1.27.
- The first team (K = 512 on the run box): its range sum ~0.95 us per job (K = 512 measured here, single thread) in
  front of a 24.5 us product that already fills its window; the helper would cut it to one block + the last product
  (~0.4 us), worth up to ~0.5 us per node = ~0.015 ns/step if that product is on the chain; -SMF already spreads the
  sum over the team (0.3 us saved per product at K = 256).
- Total at most ~0.03 ns/step (~2.5% of the chain), less than the open team-product slowdown (+1.2-1.7 us per
  product at K = 128-256 here, ~5-7%). Not worth building before that slowdown is understood.

### whale: disk and certificate suites with -SM (4 cpus, nice 19, -P)
- test_disk.sh PIPE="-P -PK 32 -PC 16 -SM 1" (all 11 configs incl. its two -SM ones, truncated runs with and
  without -SM): 75 checks, 0 failures (binary rebuilt mid-run, 3de0773 -> 4544cf2); rerun on 18287b0: see below.
- test_cert.sh (its -SM configs: section 1 "-M 2048 -DS 2048" and "-M 1048576" (all in RAM) with -SM, section 2
  HYDRA_FAULT 9/11/13 with -SM), engine 4544cf2: **1. 48 accepted with the reference output, 0 bad; 2. 22 faults
  caught, 0 missed (6 runs where the hook did not fire)**. Section 3 (kill and resume; no -SM case) was cut by the
  30-minute background limit after 3 kills.
- The -SM fault cases one by one (18287b0, -M 1024 -DS 512 -Q 1 -Z 2, N = 3,333,333 and 16,777,216, whole and -b 1):
  11 of 12 fail the certificate (exit 3: "certificate segment does not check" / FAILED); depth 13 at N = 3,333,333
  does not fire (fewer than 4 products there). With the engine's checks on, the -SM residue check names the
  product: "INTEGRITY FAILURE: RAM product residue (depth 3, 103873 limbs, sums)" (exit 3); with -Q 1 the same fault
  changes the result (mod4 2 against the reference's 0).

### Staged: the run-box session (`sums/box/r1.sh`), waiting for the lead's slot
- i8ge.48xlarge, `BOX_MAX_PRICE=3.00` (PIPE's session 3 cost ~$2.4/h; box.sh's generic cap of 1.50 would refuse
  it), SAFETY_HOURS=1. Build, fusetest (teams of 8 and 16), test.sh with `-PK 512 -PC 16 -TF 1 8 -PI 1000 -SM 1`
  on every standard config and with -SMF 1 on the SM block; then 2^34 off / -SM 1 / -SM 1 -SMF 1 and 2^36 off /
  -SM 1 / -SM 1 -SMF 1 / off, all -v. ~7 min of runs, ~20 min with the bootstrap. Timings run only if every test
  is clean.
- test_disk.sh rerun on 18287b0 (same settings): **75 checks, 0 failures**; disk products per config 843, 0, 41,
  415 x 4, 200, 415, 415, 200 (the -SM configs are the last two).

### whale, before the run box: -SMW 0 (commit 7ec66f3)
- `-SMW 0` brings back session 4's waits (4096 spins, then one shared word woken on every publication) next to the
  default per-buffer waits, so the run box could answer whether the waits caused the team products' slowdown.
  Bit-exact at 2^24 (plain and -SMS 1).

### Run-box session r1 (i8ge.48xlarge, 192 Graviton4 cores, 2 sockets, THP always; 10:11-10:28Z; engine 7ec66f3)
- Lead's slot after PIPE's dev box; launched when only the unrelated instance was up. `sums/box/r1.sh`, results
  `results/r1/`. Down at 10:28Z, nothing left (verified by tag). Spend tool: $0.62.
- Tests first: fusetest teams of 8 and 16, 1,000 products, 0 bad; test.sh `-PK 512 -PC 16 -TF 1 8 -PI 1000 -SM 1`
  on every standard config 272 checks, 0 failures; with -SMF 1 on the SM block 272, 0 failures.
- Layout: 51 stages, teams K = 512 of 8, 1,024-8,192 of 6, 100 cores used, 73 spinning threads.

| run box, B(r,512) | 2^34 wall s | 2^36 wall s | 2^36 user s | 2^36 sys s | 2^36 peak RSS GB | long-run ns/step (2^34 -> 2^36) |
|---|---|---|---|---|---|---|
| off | 26.93 | 84.77 / 84.80 (first / last run) | 8804 / 8828 | 297 / 300 | 117.6 | 1.123 |
| -SM 1 | 24.93 | 79.83 | 8392 | 229 | 123.7 | 1.066 |
| -SM 1 -SMW 0 | 25.01 | 80.13 | 8383 | 229 | 115.7 | 1.070 |
| -SM 1 -SMF 1 | 24.66 | 78.50 | 8228 | 224 | 124.7 | 1.045 |
- Bit-exact: the same bits and mod4 in every run of a size. Off matches PIPE's 84.97 s.
- Gain: -5.8% (-SM) and -7.4% (-SMF) wall at 2^36; long-run -0.057 and **-0.078 ns/step**; processor time -4.7% /
  -6.5% (user), -23% (sys).
- Main thread at 2^36, s (off -> -SM -> -SMF): adds 16.3 -> 0 -> 0; bottom sums 0 -> 2.41 -> 2.39; waits for
  products 7.5 -> 12.9 -> 11.6; pipeline 52.3 -> 51.5 -> 50.8; posting -> 0.6 (the "posting 10.3 s" printed includes
  the start-up wait for powers, 9.6 s; off waits 8.3 s for them too); the root's exit sum 2.45 / 2.97 s (off's adds at
  depths 2-10 are 2.4 s of its 16.3, so this is the same work). Like for like: off's adds at depths >= 11 are 13.9 s
  = 0.20 ns/step; -SMF replaces them by bottom sums 0.035 + extra waits 0.06 + posting 0.01 ns/step.
- Per depth, us per node (off -> -SM -> -SMF): main's waits K = 512: 2.44/2.57 -> 2.16 -> 2.05; 1,024: 0.38/0.76 ->
  1.26 -> 0.93; 2,048: 1.80/1.27 -> 4.29 -> 2.45; 4,096: 0.73/1.05 -> 6.53 -> 4.89; 8,192: 1.55/4.13 -> 12.80 ->
  5.64; 16,384: 7.84/7.86 -> 14.28 -> 9.20; 32,768: 2.44/4.12 -> 8.42 -> 4.36; 65,536: 1.16/0.85 -> 4.03 -> 1.10.
  Products (off -> -SM; -SMF includes the sum): 512: 24.5 -> 24.6 (24.9); 1,024: 41.3 -> 40.8 (41.0); 2,048: 73.2
  -> 75.3 (73.9); 4,096: 127.6 -> 134.0 (132.8); 8,192: 250.3 -> 252.9 (259.7); 16,384: 690 -> 670; 65,536: 2,452 ->
  2,269. Workers' range sums (-SM): 0.97 / 1.58 / 2.99 / 5.70 / 23.3 / 49.8 / 103 / 206 us at K = 512 ... 65,536.
- The lead's worry at the first team (K = 512, 24.5 us of a 24.05 us window): main waits *less* for those products
  with -SM (2.5 -> 2.2 -> 2.05 us per node). The job is posted earlier (main no longer adds before it posts), which
  more than pays for its 0.97 us sum; -SMF removes the sum from the critical team.
- The extra waits sit at K = 2,048-16,384: the sums there are 3-50 us in front of the product (one thread; -SMF
  spreads them over teams of 6 up to K = 8,192 and halves those waits), and the K = 4,096 products run ~4-5% slower.
- -SMW 0 against -SMW 1: 80.13 against 79.83 s; per depth within noise. The waits were not the dev box's 8%
  question; on the run box the K = 512 team product is not slower at all (24.5 -> 24.6 us), and the dev box's 8% at
  K = 128-256 does not appear there.

## 2026-11-12 (afternoon): the merge (branch `next`) and the late waits

### A. Branch `next` (worktree `../engine-next`), lead's order: integration head + pipe head + sums
- `next` from `integration` cb8f860 (DISK: store-file pool and -DSUM on by default, -NOSUM to turn off).
- Merge `pipe` d3d9e28 (PIPE's c = 16 leaf with the index recurrence as the default build of pipe.c in its own object,
  -UW / -TK / -PG / -PH / -PH2 / -PX / -B / -PF / -PM 3 / -PE, message switches, PIPEASM build option, thread names,
  processor time by thread kind): **no textual conflicts** (da80cbe). Spot checks bit-exact.
- Merge `sums` 7ec66f3 (d2387cb). Conflicts and resolutions:
  1. `Makefile`: PIPE builds pipe.c as `bin/pipe.o` (PIPEFLAGS, PIPEASM objects); sums had added `sums.c` to the old
     one-line `bin/hydra` rule. Kept PIPE's rules, added `sums.c` to `bin/hydra`'s dependencies; `bin/fusetest`
     merged without conflict.
  2. `hydra.c`, `worker_main`: PIPE added `pthread_setname_np` (thread kinds for its per-kind processor time); sums
     split the loop body into `wmul` / `old_job` and the `-SM` branch to `worker_sm`. Kept the split and added the
     thread name.
  3. `hydra.c`, options: PIPE added -M3K -M3S -B -PH -PH2 -PX -PF, sums -SM -SMS -SMB -SMTS -SMF -SMW at the same
     place. Kept both.
  4. `test_disk.sh`, CONFIGS: DISK added `-M 2048 -DS 2048 -NOSUM`, sums two -SM configs + timeouts + BCFGS. Kept all.
  - Not a textual conflict, found when reading the merged test_cert.sh: DISK's new section 4 (kill while a value is
    a sum) starts its kill target as `$H ... &`, and sums had made `$H` a `timeout` wrapper, so `kill -9 $P` would
    have killed `timeout` and left the engine running. Fixed: `bin/hydra` there, as sums does in section 3.
  - Also cosmetic: a comment of the M3 line had landed after the -SM check (my edit in sums); moved back.
- Added (test_cert.sh): deadlines on every kill/wait loop of sections 3-4 (fail fast after TMO), a kill/resume case
  with -SM in section 3 (`120 $SM_`) and two in section 4 (kill while a disk value is a sum, -SM in the RAM
  subtrees, -b 1 and whole).
- PIPE's -B (nobody spins) is not honoured by -SM's own waits (workers spin ~1 ms before a nap); not in any
  recommended configuration.

### B. The late waits (branch `sums`, d2af522; not merged into `next` yet)
- Found on the way: with uneven splits (-a 0.37 / 0.63 / 0.55) the bottom-size table (16 sizes) overflowed and -SM
  **switched itself off** with a message: the earlier test.sh configurations with -a 0.37 never ran -SM. Table now 64
  sizes; with -a 0.37 / 0.63 / 0.55 at 3,333,333 and 16,777,216 steps -SM runs (1 root) and is bit-exact (-Z OK);
  test.sh's SM block now fails a configuration that switches -SM off.
- Pre-sums (default; -SMP 0 off): while a job waits for a late input, the inputs already there are summed into a
  second q buffer and their readers let go; after the wait only the late ones are read (with -SMF: the pre-sum and
  the late addend go into the fused pass as two operands). Main does the same at the bottoms.
- Big-K range sums (K >= WTHK depths without a team, L >= -SMPS 8,192 limbs) on the worker's FLINT threads (chunk
  sums, carries passed up serially).
- The root's exit sum: one pass over all addends split over FLINT's pool. Before, each addend was add_into'ed into
  the output, and add_into's parallel path runs over max(len) - the whole output - every time (22 addends at
  2^36: 2.45-2.97 s on the run box).
- "posting" no longer includes main's start-up wait for powers (printed apart).
- whale (4 cpus, -P): bit-exact at 3,333,333 with and without -SMS 1, -SMPS 64/16, -Z 2, -SMP 0.

### Job B on top of the merge (branch `sums` 5624ff3 = next 9e17360 merged into sums 1af5488)
- The merge of next into sums went without conflicts; spot checks bit-exact (-UW 1 -TK, -SMPS 64 -Z 2).
- -SMPK (1af5488): pre-sums only at K <= 2^22 (default), so the top RAM depths at full size touch no pre-sum buffer.
- whale suites on 5624ff3 (`-P -PK 32 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 64 2`, job B's defaults on: pre-sums, FLINT-thread
  sums, one-pass exit sum), all 0 failures: test.sh on every standard config 272; test_cert.sh all 4 sections (48/48;
  22 caught, 0 missed; kill/resume 4/4; kill while a sum 6/6); test_disk.sh 80; test.sh with the pipeline + SM block
  527. Also earlier on 1af5488: test.sh SM block with -SMPS 64/32/16, -SMPK 256, -SMP 0, -SMS 1, -a 0.37/0.63: 176.
- Staged for the run box (only when the lead says): `sums/box/r2.sh`: the recommended chain line, off /
  `-SM 1 -SMF 1 -SMP 0 -SMPS 0` (next's behaviour, but with the one-pass exit sum) / `-SM 1 -SMF 1`, 2^34 and 2^36.

### Run-box session r2 (i8ge.48xlarge, 14:24-14:38Z, branch sums 5624ff3; $0.53)
- Launched after DISK's run box and PIPE's dev box had come and gone (lead's go). `sums/box/r2.sh`; results `results/r2/`.
  Down at 14:38Z, nothing left.
- Line: `-PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4` (+ variants). Tests first, with real teams (-TK, -SMF):
  fusetest teams of 4 and 8, 1,000 products, 0 bad; test.sh with the full chain line on every standard config + the
  SM block: **527 checks, 0 failures**.

| run box, recommended line | 2^34 wall s | 2^36 wall s | 2^36 user / sys s | 2^36 peak RSS GB | main's waits s | bottom sums s | exit sum s |
|---|---|---|---|---|---|---|---|
| off | 26.11 | 80.97 / 80.74 | 8614 / 251 | 120.7 | 7.6 / 8.2 | (adds 16.7 / 16.3) | |
| -SM 1 -SMF 1 -SMP 0 -SMPS 0 (next's behaviour) | 24.53 | 76.98 (-4.8%) | 8063 / 177 | 127.8 | 12.64 | 2.21 | 2.85 |
| -SM 1 -SMF 1 with job B (pre-sums, FLINT sums from 8,192 limbs) | 24.70 | 77.05 | 8229 / 178 | 128.4 | 14.33 | 1.90 (+0.37 pre-sums) | 1.84 |
- Bit-exact: the same bits and mod4 in every run. With PIPE's economies and new leaf, off is 80.97 s (84.8 in r1).
- Main's waits per depth at 2^36, s (off / -SM next / -SM job B):
  - K = 512: 6.78-6.99 / 4.90 / 4.83;
  - 1,024: 0.11-0.31 / 0.23 / 0.27;
  - 2,048: 0.15-0.18 / 1.01 / 0.65;
  - 4,096: 0.02 / 0.35 / 0.47;
  - 8,192: 0.02-0.11 / 1.36 / 1.46;
  - 16,384: 0.46-0.49 / 0.26 / 3.64;
  - 32,768: 0.01 / 0.02 / 0.12;
  - 67 M: 0.59-0.69 / 0.33 / 0.14;
  - 134 M: 1.43-1.90 / 3.82 / 2.52.
- Job B, part by part:
  - The one-pass exit sum: 2.85 -> 1.84 s.
  - The pre-sums: no measurable change in waits (within 0.1-0.4 s per depth, either sign; main's own pre-sums cost
    0.37 s and saved 0.31 s of bottom sums).
  - Range sums on the worker's FLINT threads: 1.5-3x slower than one thread at K = 16,384-131,072 (53 -> 143 us
    per job at 16,384, where main's waits went 0.26 -> 3.64 s), faster at the top depths (134 M: 270 -> 167 ms per
    job, waits 3.82 -> 2.52 s); break-even near 2^19 limbs (K = 262,144: 911 against 957 us, 524,288: 1,841 against
    1,598).
- Defaults changed (95ecbae): pre-sums off (-SMP 1), FLINT-thread sums from 2^19 limbs, the one-pass exit sum kept.
  Expected against next's behaviour [E]: exit -1.0 s, top-depth waits -1.3 s, about -2.3 s at 2^36 (~74.7 s);
  not measured.
- Where -SM's extra waits are against off (2^36, -SM next): K = 2,048 +0.8 s, 4,096 +0.3, 8,192 (teams of 4 with
  -TK 4096 4, fused) +1.3, 134 M +2.0; against -2.0 s at K = 512. The K = 8,192 products with the fused sum on teams
  of 4: 410.8 us against 406.2 off; their inputs come 37 us after posting.

### Review of PIPE's next2 (branch next2, worktree ../engine-next2; lead's job 2)
- d8f4581 (PIPE: range CRT -TC, flat teams -TQ, spin-only -WS, phase timers -TP, on SUMS's team_mul and wait loops).
  Read for reader counts, lifetimes and the fused path: no correctness problem.
  - sums.c still releases inputs only after the fused product returns.
  - Flat teams: the fused jobs live on the leader's stack; the leader waits for every helper's final flag; threads
    beyond the chunk count arrive at once; the barrier after the residue phase covers Q and abuf; chunk carries are
    read after the last barrier.
  - tm_run, used by hp_team_sum and by old-path products, stays consistent with flat products.
- fbbb8cd (-WS only for threads pinned to their own cpu, through a per-thread MYSPIN; -B renamed -BL so no duplicate
  options are left; my fusetest extension, 3327eab): correct. Main sets MYSPIN after pinning itself; workers set it
  when pinned and spinning; only main and the workers use the SM waits.
- Noted to the lead: d8f4581 had taken sums 5624ff3 (job B's old defaults); the later merge took 95ecbae.
- My merge of next had missed two duplicate option names: DISK's -TK (tile floor, shadowed by PIPE's -TK; DISK
  renamed it -XT on next) and -B (PIPE's 'nobody spins' over the old synchronous powers; now -BL). Checking
  `strcmp(argv[i], ...)` for duplicates belongs in any merge review (one grep).
- Tests on next2 d8f4581 (whale, taskset -c 0-3, -P), all 0 failures:
  - fusetest, extended with the plain team product of the same q next to the fused one: 1,750 + 1,750 products
    over flat on/off x range CRT on/off, teams of 2-8;
  - -WS 1 runs at 3,333,333 bit-exact;
  - test.sh with `-SM 1 -SMF 1 -UW 1 -TK 64 2 -TC 1 -TQ 1 -TP 1` on every standard config: 272;
  - test.sh with the pipeline `-TC 1 -TQ 1` + SM block: clean through 3,333,333.
  - Stopped there on the lead's word: whale's load average was 20-29 with PIPE's suites running at the same time.
    Load counts runnable threads, so an -SM engine (~18 spinning threads) shows ~18 even inside taskset's 4 cpus.
  - Rule from now on: no -SM suites on whale; dev box.
- For PIPE's shared session: sums 6262eca adds, under -v, the workers' waits for inputs by the depth that produced the
  late input (what the extra waits at K = 2,048-8,192 wait for).

### Review of PIPE's branch `cores` (14d7652 = 595e8d8 + 14d7652, off next2 e0ed91d)
- Per-depth threads for the big products (-WD K:t..., -WA ns table [frac]) and napping teams above K = 8,192 (-TB K1 K2,
  -TBS). Changes only hydra.c and hp_team.c/.h (sums.c untouched).
- Correctness:
  - Reader counts, lifetimes and the SM worker loop are unchanged.
  - With all three options off nothing changes except one more -v line.
  - No duplicate option names (grep).
- Paths:
  - -WD/-WA act in mulP on cached-transform products, keyed by the slot's depth: SM workers (wmul -> mulP), old jobs,
    inline products (main has 0 FLINT workers, no effect).
  - -TB gives the depth a napping team instead of a spinning one, so under -SM wmul takes the team product and -SMF
    fuses the range sum at those depths too.
  - The FLINT-thread range sums skip team depths and keep WTH.
- Notes sent:
  1. flint_set_num_workers takes the min, so a -WD/-WA count above -w is silently capped at WTH (and printed
     uncapped).
  2. -TB with -SMF brings fused products above K = 8,192 for the first time. fusetest at K = 16,384 / 32,768 /
     65,536 (teams of 4 and 6, flat and range CRT on/off) is exact; at the largest size the headroom check refuses the
     fused form (3 of 20) and the serial sum runs.
  3. -WA takes a following non-option argument as frac.
  4. Performance only: napping -TB helpers float on the shared free set while -TQ's flat barriers spin.
- whale: two builds and seconds-long fusetests; the checkout is removed.
