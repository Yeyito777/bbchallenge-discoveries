# Findings

What we know, what we ruled out, and what is still open. Newest facts are folded in; details and evidence are in
the lane folders. Last updated 2026-11-08.

## Established

- **The reduction.** The machine halts iff `H^m(10)` is odd, `m = 114,817,814,715,809` (equivalently
  `H^(m-1)(10) mod 4` is 1 or 2, Katelyn's 2025 form). Checked three ways: Racheline's rules replayed (`check/`),
  the raw machine simulated through rounds 1–4 and into round 5 with 4,620 rule cases (`math/tm_sim.py`), and
  rwst's Lean formalization read line by line (no `sorry`). If the bit is even, the next check is out of reach.
- **Locality.** `H^k(x) mod 2^w` depends only on `x mod 2^(k+w)`. So the final bit never needs the full 8.4 TB
  value; the largest number that must exist is about `x_(m/2)`, 0.29m bits (about 4.2 TB).
- **Scale.** `H^m(10)` has about 6.72e13 bits (2.02e13 digits). Community record before us: 2^38 steps (2025).
- **Cost structure.** The halving recursion costs Θ(M(n) log n), spread evenly over the levels. Naive Hydra costs
  about one GMP base conversion of its output (`lit/`), so there is no hidden slack of that kind.
- **What exceeds RAM:** first count, the top ~6 levels (about 195 TB of product output, ~12 full-size multiplications).
  With FLINT's 7.5x multiply scratch counted (`engine/model/mem.py`), a 1.5 TB box keeps depths >= 10 in RAM and does
  depths 2–9 out of core, roughly 16 full-size multiplications' worth (`engine/LOG.md`).
- **Engine v2** (`engine/`): 2^34 steps in 52.5 s on 128 cores, bit-exact against the naive program; in-RAM part of
  the target extrapolates to about 5 days. Limited by the critical path (adds across chiplets, mid-depth product
  latency), not core count; total work about 60 core-days.
- **Engine v3 on the target box** (i8ge.48xlarge, `engine/LOG.md`): 2^38 steps (the 2025 community record, ~30 h on one
  core) in 570 s, 412 GB peak; 2.03–2.07 ns/step from 2^34 to 2^38, nearly flat. Full run ~3.2 days: the chain
  (~2.9 days at 2.16 ns/step) and the disk work for depths 2–9 (~2.4 days now, ~1.7 with planned fixes) overlap.
  The chain is now the limit.
- **Out-of-core multiply** from the 16 drives: 256 GB product in 221 s, 27.4 GB/s of product, 22 disk bytes per
  product byte; drives measured 50.8 GB/s read, 25.3 write, 25.1 + 25.1 mixed, sustained; no box-level cap.
- **What made v2 3.3x faster than v1** (ablation at 2^30, 128 cores, `engine/LOG.md`): moving products off the main
  thread from nodes of 32 limbs up (instead of 16,384) is by far the main factor (13.6 s without it vs 3.0 s); then
  building only the powers used (4.7 s), FFT threads only for big products (4.2 s), the background power thread
  (4.0 s) and pinning (3.8 s). Cached transforms, spinning and parallel adds matter little at this size.
- **The leaf chain is not the bottleneck** with an inline pass kernel up to 4 limbs: about 0.7 ns/step (`opt/`).
- **3-way splits** cut multiply instructions 8% (measured bit-exact at 2^26) but raise per-depth load 1.4x (`opt/`).
- **NVMe speed** (`lowlevel/`, i8ge.6xlarge, fio with io_uring and O_DIRECT): 3.05 GB/s read and 1.51 GB/s write per
  drive, flat over block size (128 KB–16 MB), queue depth (4–64) and access pattern; 50/50 mixed 1.5 + 1.5; linear
  over 2 drives; steady over 4 min of writes. Sixteen drives would give ~49 GB/s read, ~24 write, ~48 balanced, if
  the i8ge.48xlarge has no instance-level cap: 2–3x HARDWARE's 15–25 GB/s assumption. Confirmed on the 48xlarge: no cap (see engine v3 above).
- **Core-to-core hand-off** (write n limbs on one core, add them on another; `lowlevel/`, 4096 limbs): Graviton4
  1.0 ns/limb any pair (260 ns flag round trip), Zen 4 1.3 same CCD / 4.3 across CCDs, Intel Emerald Rapids 2.1,
  SMT siblings 0.72. Fits Graviton4 winning end
  to end. An IFMA NTT would help only on Intel (~1.2x on mid-size products; ties FLINT on Zen 4).
- **FLINT's multiply** needs scratch of 7.5x the product (4.5x for squaring), and is 2.9x faster than GMP at 512 MB
  on one thread (`hw/`).

- **Run-readiness** (2026-11-09, `engine/LOG.md`): the out-of-core multiply is wired into the engine (write-once
  striped numbers on disk, products on threads, streamed adds, powers on disk). Forced-disk runs are bit-exact against
  the in-RAM engine on full output bytes at 2^34 (6 disk depths, 56 disk products, 371 GB moved) and 2^36 (1.44 TB
  moved; 3,318 s vs 401 s in RAM on a 24-core, 2-drive dev box); `test_disk.sh` 30/30. Residue checks: every disk
  product, every RAM product of 2^14+ output limbs and every full read of a disk number is checked modulo a random
  61-bit prime per run (Montgomery residues); the manifest logs each live number's residue and an FNV hash chain of all
  checkpoint states. Injected one-bit faults in a disk multiply and a RAM product are caught. Cost +0.3–0.8% at 2^34
  (the first version cost +11.6% until moved off the critical path). They already caught an O_DIRECT page race and a
  temp-file name race. Measured on the i8ge.48xlarge (16 drives, 2^33 x 2^33 limbs,
  137 GB product): 109.9 s before, ~100 s with the fused boundary fix-up, 79–80 s with 3^K's transform also cached
  (built once in 47–49 s): 0.80 -> 0.58 s per GB of product, 22 -> ~17 disk bytes per product byte, so the disk part
  of the run is ~1.7 days (still under the ~2.9-day chain). A disk-mode bug ran every product thread and the OpenMP
  pool on core 0 (inherited pinning); after the fix 2^38 forced to disk (4 disk depths, 2.6 TB moved) takes 670 s vs
  574 s in RAM, bit-identical on the full output. 2^40 rehearsal: killed with -9 at 1,500 s and resumed to completion.
  Checkpoints: local kill -9 / resume and an off-box restore onto wiped drives are bit-exact; the S3 transport waits
  on the owner (the account guardrail blocks temporary credentials). 2^40 from disk twice (one killed
  and resumed, one with a different RAM cap, 16.8 TB moved, 2,952 s): identical 643-Gbit H^(2^40)(10), sha256
  fd433b6f..., all integrity checks passed. That is 4x the 2025 community record (2^38). But disk mode slows the chain
  about 0.09x per disk depth with products, and the target has 8: ~5.0 days with today's code. The cause is the main
  thread's disk adds (~3 GB/s while background products load the 16 drives); giving them I/O priority (not built)
  would make it ~3.6 days. Root cause found instead: the drives were never short; the add's threads shared cores with
  pinned spinning workers and team helpers (runnable but not running), and the add buffers were never 4 KB aligned (an
  earlier edit silently didn't apply), so every O_DIRECT access went through a bounce copy. Fix: the chain's
  add/load/store pool and the disk product threads run on the 144 cores with no spinners, with aligned per-thread
  buffers (throttling products alone changed nothing). 2^38 forced to disk: 591 s vs 577 s in RAM (+2.4%, was +17%);
  adds 6.4 s instead of 63 s (42.9 GB/s); bit-identical. 2^40 re-measured: 2,445 s (was 2,952), adds 44.7 s (was 463),
  bit-identical for the third time. Disk mode ~0.012–0.018x of the chain per disk depth: **~3.2–3.3 days, ~$185–190**
  for the target. Deferred adds (OPT) not built: ~2–3% to gain for a lot of risk (`engine/LOG.md`).
- **Full-size disk plan** (`engine/model/diskplan.py`, `engine/results/diskplan.txt`, simulated): peak disk 72.8 TB at
  day 2.1 of 110 TB usable (99 TB with a 10% margin), with a 40 TB multiply-scratch cap and cached transforms only at
  depths 5–9 (~101 TB uncapped). Live set peaks at 35.4 TB (mean 22.5 TB); ~369 TB written over the run. On-box
  checkpoints after every finished disk-depth result: a crash loses at most ~9 min of chain. Truncated disk powers
  save ~2.1 TB (only depth 2's power can be short). Drive full: exit 4, lower caps, resume. Drive failure: exit 5,
  box lost. Resume now verifies every checkpoint entry (~15 min at full size; corruption exits 3). `RUNBOOK.md`
  covers launch, monitoring, checkpoints, every failure and its resume, and reading the bit (SAFETY_HOURS=120).
- **Off-box copy** (measured 2026-11-09, `engine/LOG.md`, `engine/results/s3bench-*.txt`, `copytest-*.txt`): presigned
  URLs work under the account guardrail with no account change (`aws/presign_ckpt.py`, keys from the environment
  under `secrets run`, mode-600 output; a URL reused on another key gets 403). One S3 stream moves only 0.116 GB/s
  up and 0.10 GB/s down, so `ckpt_store.py` now pushes and pulls with worker processes over 16 key prefixes (one
  prefix tops out near 3.5–4.4 GB/s). On an i8ge.12xlarge (75 Gbit/s): 7.4 GB/s up with 64 streams, 7.9 with 96;
  5.75 GB/s restoring onto the drives with 128. Push alongside a forced-disk 2^35 run: 153.2–153.4 s vs 153.2–153.3 s
  alone. Kill at 60%, wipe every drive, pull, resume: identical output. Modelled at full size (64 upload streams):
  copy stale by 0.5 min on average and 22 min at worst; restore 65 min average, 103 worst; a reclaim costs ~1.9 h on
  average and ~3.0 h at worst (relaunch 30 min is an estimate); S3 ~$65; pool of 12,000 objects (model needs 9,344).
  The first single-stream version would have been a day or more stale. Not measured: restore speed on the
  i8ge.48xlarge, and the copy at full scale.
- **Reclaim risk for the run box is not known.** AWS's Spot Advisor rates i8ge.48xlarge under 5% interruptions a month
  in the regions it lists (Stockholm is not listed); the spot placement score for it in eu-north-1 is 3/10 in every
  zone (2026-11-09); its spot price sat at the floor ($2.389/h) for 14 days; our own i8ge.48xlarge sessions total
  ~7.5 h with no reclaim, while other types in eu-north-1 were reclaimed several times in this project. In expected
  dollars the copy pays only if a reclaim is likelier than about 2 in 3 ($65 against a mean loss of ~$95); what it
  buys is time (a reclaim costs ~2 h instead of 1.6 days on average) and an early full-scale test of the copy.
- **Largest multiply never run at size** (gap, 2026-11-09): the biggest product run from disk is 2^34 x 2^34 limbs
  (256 GB product). The run's largest is about 20x bigger (2.84 TB x 2.84 TB with truncation, 5.7 TB product; plan np 8,
  176 bits, 2^39 coefficients), planned with `oocbench -plan` but not executed. A full-size pre-flight of that one
  product is in progress (`engine/`).
- **Bugs found while integrating** (`engine/LOG.md`): a lost wake-up in the team code (fixed in
  `engine/fftp/hp_team.c`; `lowlevel/pmul/hp_team.c` still has it), oversubscribed team helpers starving the power
  thread (2^32 took 213 s instead of 10.5 s; fixed: one thread per physical core), and parallel adds that never got
  threads (so that ablation entry measured nothing).

- **Certificate in the engine** (2026-11-11, engine 2f0a721, `engine/LOG.md`): libcert hooks in; per-subtree sums and the
  4 primes kept in the manifest so resume reuses them; segment form on the right edge (first children and the last RAM
  piece whole, segments checked from byte residues). Tests: 117/117 runs, 43/43 + 8/8 faults caught, 32/32 forced-disk
  runs, kill -9/resume at 3 points OK, a fault made before a kill caught after resume (2/2). Full size: +4.2 TB of
  product output (257.7 TB), new largest product 76e9 x 711e9 limbs = 6.30 TB at depth 2 (~day 1.8), transform
  length 2^39 / l1 16 (pre-flight PASSED 2026-11-11: 6,007 s at 192 threads, 0.95 s/GB, two residues + low 1024 + top 32
  limbs; ~$6; it caught a RAM-budget bug that shrank disk tiles to 16 KB at 0.6 GB/s, fixed with tiles >= 256 KB, so
  29 threads per product with -Z 3, ~3 s/GB est., windows still ~2x slack, -U 60), threads per product 80 -> 74, peak disk 94 TB of
  99, every depth still fits its window: still ~3.27 days.

- **Certificate committed** on engine main (e85d3a4; 2026-11-12): (a)–(f) done; 11 segments with `-b 1`; checker
  threads cost 0.7–1.1% when pinned (+33% unpinned on a full box); forced-disk 2^34 rehearsal with kill/resume:
  certificate OK. **Correction (2026-11-12):** the certificate hook reused `-Z`, which was already the option that sends
  small products to disk (now `-DS`), so `test_disk.sh` and `test_cert.sh` (including their kill/resume and
  fault-before-kill cases) ran with 0 disk products from the certificate commit until 9437a33. The box rehearsals at
  2^34+ used real disk products. Scripts fixed; full re-run at 9437a33 (engine LOG at f746ff6): test_disk 40/40,
  test_cert 32/32 true runs with 2–508 disk products per config, 12/12 faults caught (including inside disk products),
  kill/resume 3/3 OK with disk products after resume, fault-before-kill 2/2. The `-M 4096 -t 4` config runs no disk
  products by design (default DSMALL; commented). A fault inside a disk product before a kill is now tested too
  (d3e1087): caught after resume, 2/2. The RUNBOOK refuses to start unless THP is `always`. **Gap (closed in 9437a33):** it covers 64·K = 114,817,814,715,776 steps from x0 = H^33(10); the first
  m mod 64 = 33 steps run on a 128-bit value outside it (`engine/hydra.c` lines 495–497). Being closed by the speed
  lead: Rocq side done in `breakthrough/rocq/Certificate.v` (start_value: Hn 33 10 = 6153400; hydra_point_engine: a
  certificate for the 64·K steps from 6153400 gives Hn m 10; no axioms); checker side (libcert recomputes H^33(10),
  engine prints m steps) next.

- **Speed program, milestone 1** (2026-11-12, `pipe/`, `disk/`, `speed/DESIGN.md`): chain 1.24 ns/step on the run box at
  2^36 (2.05 baseline; 1.66x) with a pipelined bottom; disk multiply 1.71x faster at equal RAM with async I/O and 50-bit
  packing (14.7 disk bytes per output byte). Estimate ~1.6–1.75 days, ~7,500–8,000 core-hours, peak RAM ~655 GB, peak
  disk ~79 TB; not yet run end to end, branches not merged with the certificate. THP=always is required on the run box.

- **Speed program, milestone 2** (2026-11-12): long-run chain 1.13 ns/step on the run box (1.82x the 2.06 baseline);
  disk multiply 2.68 s/GB at 8 threads (was 5.21) and 13.72 disk bytes per output byte; in-RAM levels need ~335 GB by
  measured RSS (the engine README's ~600 GB counted FLINT scratch at every depth at once). Estimate ~1.5–1.7 days,
  ~6,900–7,900 core-hours, peak RAM ~750 GB, peak disk ~79 TB. Open: whether the new disk code scales to 16 drives
  (the old engine reached only ~35% of them in its read-heavy passes).
- `aws/box.sh`: BOX names other than box/run/hunt now get their own tag (`bbch-<name>`) and state dir (`state-<name>`);
  before, an unknown name fell onto the shared box, so `BOX=disk box.sh down` would have torn that down.

- **Speed program, milestone 3** (2026-11-12): chain final for the full box at 1.13 ns/step. Ruled out for now: adds off
  the main thread (built, bit-exact, 11–14% slower on the dev box; team products slow ~20% when main runs ahead,
  cause unexplained), the column-slice product in the stages (1.62 cycles per MAC), a faster leaf multiply loop
  (latency-bound). The half box (i8ge.24xlarge, 96 cores) is more core-hour efficient: 1.75 ns/step, 168 box core-ns
  per step against 217 on the full box, but its 8 drives (~50 TB usable) can't hold the run's disk yet. Correction:
  with certificate segments counted, the full box's peak disk is 92–100 TB, not 79, so the 99 TB limit is tight;
  DISK is building disk savings (drop powers once their transform is cached, punch out consumed parts, per-depth
  cache switch). Real work ~4,000–4,200 core-hours: the full box's ~7,300 is ~1.7x that floor. The engine takes its
  thread layout from the affinity mask (pipe 1edeeb6). An integration branch (main + pipe + disk) is being built.

- **Merged engine, first end-to-end run** (2026-11-12, branch integration = main + pipe + disk, i8ge.48xlarge, 2^38):
  from disk 438.3 s (1.594 ns/step; old engine 670 s), in RAM 357.4 s (1.300 ns/step; old 574 s), certificate OK both
  ways. **Correction:** the separately measured parts did not add up. The chain at 2^38 in RAM is 1.30 ns/step, not
  the 1.13 long-run figure; disk mode adds ~63 s to the main thread at 2^38 (old engine 14 s, cause not found yet); and
  the 16 drives top out near 28.5 GB/s for this workload, about half the 2-drive scaling. Estimate now ~2.2–2.6 days,
  ~9,950–11,750 core-hours (was stated as ~7,300); back toward ~8,000 if the disk-mode overhead is removable. Half box
  ruled out (peak disk can't go under ~51–55 TB).

- **Disk-mode cost found and fixed** (2026-11-12): out-of-core products ran 76 threads each on the cores the pipeline
  leaves free and crowded the chain's helpers. With 24 threads per product (the new default, an eighth of the cores) the
  2^38 run from disk takes 358.0 s against 357.4 s in RAM, both certified. The in-RAM chain is 1.19–1.20 ns/step and
  doesn't grow with size; the certificate (-Z 3) costs +6.4%. Estimate ~1.74–1.82 days, ~8,000–8,400 core-hours, peak
  RAM ~738 GB, peak disk ~91 TB of ~99. Before any real run: merge to engine main with the RUNBOOK, and a full-size
  pre-flight of the largest product with the new disk code (the one that passed used the old multiply); both wait for
  the owner.

## Decisions

- 2026-11-09, owner: one i8ge-class box (1.5 TB RAM, 120 TB local NVMe); no multi-machine version and no big-RAM
  machines. This holds for the current understanding of the problem only; revisit it if measurements change the
  picture (for example much slower disks, or a run much longer than ~2 days). Reasons as of now: more RAM saves
  little disk work (about one depth per doubling), the big-RAM machines cost 10–60x more or lack local SSD, and both
  they and a multi-machine run need quota we don't have. Measured since (engine v3 on the
  i8ge.48xlarge): ~3.2 days, ~$185; a multi-machine in-RAM run would not help, because the chain runs on one node
  (~20 x8g.48xlarge, ~$3.1K, a distributed multiply that doesn't exist, ~3,800 vCPUs of quota).

- 2026-11-10, owner (in the breakthrough conversation): verification is an end-to-end certificate covering the
  whole run, checked by independent code (`breakthrough/`: `rocq/Certificate.v`, `cert/` libcert), not a second
  run. The run does not start before the certificate is built into the engine (in progress, `engine/`). He also
  asked for under one day; `breakthrough/REPORT.md` argues one box cannot (chain floor ~0.9 d, disk floor ~0.8–1.0 d,
  quota allows one box).

- 2026-11-11, owner: "we're not running this at 3.3 days"; the speed program and the engine codebase belong to
  the breakthrough lane (conversation 1794327561912-f83xgl): lanes PIPE (`pipe/`, new bottom for the main chain) and
  DISK (`disk/`, the out-of-core multiply) in worktrees `engine-pipe`, `engine-disk`; plan in `speed/DESIGN.md`. The
  certificate lands on engine main first. S3 copy and go are parked until a measured number.
- **Bit -> halting proved** (`proof/rocq/HydraPoint.v`, no axioms, busycoq terms): `Z.odd (Hn m 10) = true -> halts tm c0`;
  needs one counter-1 rule; no hidden side conditions in the wiki rules (`proof/build.sh`, 21.6 s).

- 2026-11-12, owner: target **4,000 core-hours and 250 GB peak RAM** for the hydra point (today ~8,000–8,400 and ~740 GB).

- **Plan for 4,000 core-hours / 250 GB** (speed lead, 2026-11-12): on the 192-core box the run is chain-bound and the
  chain is near its limit, so neither more chain speed nor less work gets there. The road is few threads that all
  work: one Intel Emerald Rapids thread did 2^32 steps in 110.4 s = 25.7 ns/step [M], against 150–300 core-ns per step
  in the parallel runs. Extrapolated [E]: ~70–90 core-ns/step on Intel (2,300–2,900 core-hours) or ~100–130 on
  Graviton4 (3,200–4,150), i.e. ~16–24 cores for ~5–8 days. **Corrected the same day:** without the pipeline the chain runs ~2.1–2.5 ns/step
  and the real work keeps ~40–48 cores busy at that pace, so the shape is ~40–48 busy cores for ~3–3.5 days: ~3,500–3,900
  core-hours on Graviton4, ~2,500–3,000 on Intel [E]. A whole-machine fit: i7ie.24xlarge with hyperthreading off
  (48 cores, 768 GB, 60 TB), if the run's disk fits in 50–55 TB (DISK levers, or ~20 TB of EBS for cold data). Memory: two more disk depths, small tiles, fewer threads
  per product -> ~85–170 GB for the in-RAM levels, at ~+350–450 core-hours of disk-product work. Peak disk stays
  ~90 TB (51–55 with DISK levers), and only 96- or 192-vCPU AWS boxes carry that disk, so the box will have idle
  cores. Open questions for the owner: whether core-hours means cores the run uses x hours, and whether a 5–8 day
  run of ~3–3.5 days on an Intel box (i7ie.24xlarge) is acceptable.

- 2026-11-12, owner, clarifying the target: "core hours is proxy for lowest time without spamming machines". The goal is
  the shortest wall-clock time on one machine, with peak memory toward 250 GB; core-hours only rules out buying speed
  with more machines. So the 40–48-core, ~3–3.5-day shape above is the wrong direction (slower than today's ~1.8 days).

- **Direction reset** (speed lead, 2026-11-12, `speed/DESIGN.md`): few-core plan dropped. 4,000 core-hours on the
  192-vCPU box = 0.87 days = 0.65 ns/step all-in. Today 1.74–1.82 days at 1.27–1.30 ns/step (pipeline 0.73, main-thread
  adds 0.28, waits 0.10, certificate ~0.07). Below ~1.3 days the chain, the cores (~100 of 192 pinned by pipeline and
  teams; products need 88–118 more at 1.2 days) and the drives (28.5 GB/s) bind together; no known route to 0.87 yet.
  In progress: the Intel box of the same size (i7ie.48xlarge: leaf 1.5x, flag round trip 2.3x, FFT 1.9x faster per core,
  never measured with the pipeline), adds off the main thread on a run box, processor time of disk products
  (17–25 core-s/GB vs 8–12 in RAM, 1,200–1,800 core-hours), the drive ceiling, and a memory-vs-days table (740 / 500 /
  350 / 250 GB). Milestones: 1.5, 1.3, 1.1, 0.87 days on one box.

- **Memory correction and memory-vs-time** (DISK, 2026-11-12) [E]: today's configuration peaks near ~1,100 GB of RAM,
  not ~738: the 335 GB in-RAM figure was scaled from a run started at 10, while the real run's in-RAM subtree gets a
  full-size input, and FLINT scratch for products in flight (~7x their size) dominates. Still fits the 1.5 TB box.
  Model, full box, pipeline on: ~1,100 GB 1.74 d; ~710 GB 1.82 d (+5%); ~540 GB 1.89 d (+9%); ~335 GB 2.04 d (+17%);
  ~245 GB 2.21 d (+27%). Each extra disk depth adds ~41 TB of disk products and +0.23 days of drive time. A leaner
  in-RAM multiply (~-200 GB for little time) is being priced.
- **New lane SUMS** (2026-11-12, worktree `engine-sums`, `speed/DESIGN.md` "Sums instead of adds",
  `speed/sums_ref.py`): takes the main thread's big additions (0.28 of 1.27 ns/step) off the chain; expected
  ~1.05 ns/step on Graviton4 [E], about 1.4 days if cores and drives keep up.

- **Correction: current best ~1.94 days, ~8,900 core-hours** (DISK, 2026-11-12), not 1.74–1.82. The additions at the
  disk depths run on the main thread and were missing from the estimate (the +0.06 ns/step guess came from 2^38, where
  only two disk depths have products). A walk of the disk recursion, matching the measured 2^36/2^38 adds, loads and
  stores to 2–8%, gives ~4.9 h of main-thread disk work at full size: +0.20 days, 0.15 ns/step [E]. Drive bytes at full
  size [E]: products 3,340 TB, adds 663 TB (16%), loads/stores 37 TB, segment checks 39 TB. The no-additions design
  now covers both halves: SUMS at the RAM depths (0.28 ns/step) and DISK at the disk depths (0.15 ns/step, 10–13% of
  drive bytes, -0.15 to -0.2 days). With a faster chain the drives bind before the cores: at 1.0 / 0.75 ns/step,
  1.56 / 1.49 days at today's drive efficiency (0.48), 1.36 / 1.10 at 0.70; the drive ceiling is next in line.

- **Status 2026-11-12 (speed lead):** the Intel run box (i7ie.48xlarge, $1.96 session) is 1.49x slower than Graviton4 at
  2^36 (126–140 s vs 85 s); the run stays on i8ge.48xlarge. Corrected chain breakdown: the leaf kernel is 0.557 µs per
  1,024-step block = 0.54 ns/step, the largest single item; it runs ~60 cycles per 40-step pass where its dependency chain
  needs ~33; PIPE's next target is <= 0.33 µs per block (~-0.2 ns/step) [E]. The no-additions design needs no carries
  at all (the splitting identity holds for any r >= 0; 720 cases pass). DISK built one I/O queue per drive and reused
  pre-written store files, bit-exact, to be measured on 16 drives. Chain today ~1.46 ns/step all-in; with sums and the
  leaf as estimated ~0.75–0.85, and drives and cores then hold the run near 1.05–1.15 days [E, nothing at run scale yet].

- **Correction: full run ~2.3–2.5 days** (~10,600–11,500 core-hours) [E] with the engine as it stands (DISK model rerun
  2026-11-12 with costs measured on the run box: three concurrent disk products on 16 drives cost 36–42 core-s per GB
  of output, mostly kernel time; 5–7 disk products in flight at full size). The run is bound by CORES, not the chain or
  the drives: ~100 threads pinned by the pipeline and teams, RAM products 41–50 core-ns/step, disk products 2,540–2,690
  core-hours. A faster chain alone makes the run longer (RAM products then take cores from the disk products).
  Same model: store-file pool + sums at the disk depths (built, bit-exact, certified at 2^38) 2.03–2.23 days; plus
  per-drive I/O queues at 24 core-s/GB (measured, speed still to recover) 1.86 days at today's chain, 1.64–1.75 at
  1.0–1.1 ns/step. Measured today: new bottom kernel -21% standalone (pipeline block 0.74 -> 0.68 µs); two pipeline
  variants and three message-protocol changes did not pay (closed); SUMS bit-exact, -1.4% on a 48-core box; PIPE
  options free ~23 of the ~100 pinned threads (run-box measurement pending). Lead's rough count if all lands: ~1.2
  days; 0.87 not in sight. One longer rehearsal will confirm before the next quote.

- **Status 2026-11-12, measured on the run box** (i8ge.48xlarge, 2^36 unless noted, all bit-exact): (1) new bottom
  kernel in the engine: long-run chain 1.13 -> 1.082 ns/step. (2) Fewer reserved threads at no cost: 81 pinned instead
  of 100 at 1.075 ns/step (non-spinning workers unpinned, smaller teams at two depths); two other economies measured and
  dropped (+4% and +35%). (3) No-additions design at the RAM depths: 78.50 s vs 84.77 s (-7.4% wall, -6.5% processor
  time); gain 0.078 ns/step against the predicted 0.2–0.25, because part of the removed additions came back as waits for
  the mid-size products; adopted, tuning continues. (4) Disk side: sums at the disk depths plus the store-file pool run
  2^38 from disk certified with the same output; no wall change at that size (chain-bound there); peak RSS 239 -> 185 GB.
  (5) **DISK withdrew the absolute days of its cores model**: its costs were measured with a tile shape 16x smaller than
  the engine uses, so the 2.3–2.5 days above is provisional and probably too high; the structure (cores can bind; a
  faster chain alone is not enough) stands. (6) Next: a 2^41 rehearsal from disk on the run box (~90 min, ~$4; the
  smallest size with 4–7 disk products in flight), model prediction written down before the run; SUMS merges the three
  lanes into one branch for a second rehearsal of the candidate engine. The next full-size figure comes only from those
  two runs. Speed-lane spend 2026-11-12: about $12.

- **Measured 2026-11-12: full run ~2.0 days (floor for the engine as merged)** [M at 2^41, E at full size]; replaces
  the model figures above. Two certified 2^41 rehearsals from disk on the run box (`hydra 41 -b 1 -Z 3`, B(r,512),
  8 disk depths, 240 disk products, 49.4 TB moved, same output hash): (1) integration with the disk fixes (sums at disk
  depths, store-file pool, per-drive I/O queues) 60.8 min = 1.659 ns/step; (2) branch `next` = (1) + new leaf + 81 pinned
  threads + no-additions at RAM depths: 54.2 min = 1.479 ns/step (-10.9%). Linear scaling of (2) is ~1.97 days; the full
  run has more disk products in flight, so 2.0 days is a floor (~9,200 core-hours). In both runs the main thread waited
  ~1,180 s (a third of the run) for RAM products at K = 512–65,536 while disk products shared their cpus; the drives
  never bound, main never waited for a disk product, 121–137 cores busy. A cpu split (`-DC 44`: disk products and I/O on
  their own 44 cpus) was at 62 of 128 subtrees after 23.1 min, on course for ~48 min (~1.7 days), when the box safety
  timer cut it; rerun queued. With the engine's real tile size disk products cost ~21–22 core-s per GB (not 36–42);
  per-drive queues give +17% and 34.6 GB/s on the drives. Speed-lane spend 2026-11-12: ~$15, ~$19 after the queued
  sessions.

- **Measured 2026-11-12: third 2^41 rehearsal, cpu split** [M at 2^41]: candidate engine + separate cpu sets for the disk
  products (`-DC 44`): 50.6 min = 1.381 ns/step, certified, same output hash as the other two (60.8 -> 54.2 -> 50.6 min,
  -17% in a day). The split removes the chain's slow-down per disk product in flight (+0.293 -> +0.016 ns/step), but 44
  cpus starve the disk side a little (main waited 117 s for disk products); set size to be tuned. **Full run [E, DISK
  model fitted to the three rehearsals]: 1.8–2.1 days with the split, 2.2–2.5 without**; the spread is one unmeasured
  number, the processor time per GB of a full-size disk product. On the chain, ~970 s of 3,036 s were main waiting for
  its own RAM products; PIPE measured a fix for the largest part (the K = 512 team product 23.6 -> 13.1 µs by spreading
  its CRT phase over the whole team), merged in branch `next2`, being timed on the run box. A fourth rehearsal with it and
  a larger disk set follows; then box spending pauses and the lead reports to the owner. Speed-lane spend: ~$24 so far,
  ~$29 after the two queued sessions.

- **Measured 2026-11-12: fourth 2^41 rehearsal, full run ~1.64 days** [M at 2^41, E at full size]: branch `next2`
  45.6 min = 1.244 ns/step, certified, same output hash as the other three. Day's sequence on the run box: 60.8
  (integration + disk fixes) -> 54.2 (new bottom kernel, 81 pinned threads, no-additions) -> 50.6 (disk cpu set of 44)
  -> 45.6 min (`next2`: K = 512 team product 23.6 -> 13.1 µs by splitting its CRT phase over the team, flat teams,
  spin-only hand-overs; pipeline B(r,256) with 60 pinned threads, chosen by a confined test where it beat B(r,512) 80.8 s
  to 91.7 s at 2^36 on 140 cpus; disk set of 52 cpus). One full-size-shape disk product (0.58 TB out) costs 20.6 core-s
  per GB at 1.11 GB/s, so the full run follows the model's cheap row. **Full run [E, DISK model fitted to the four
  rehearsals]: 1.64 days with the split, ~7,600 core-hours** (2.15 that morning). Largest uncertainty: the chain base
  rate on full-size RAM subtrees (2^37.7 steps vs 2^34 in the rehearsals). Peak RSS at 2^41: 184–188 GB. Remaining:
  main waited 595 s of 2,736 s for RAM products, mostly at K = 8,192–32,768 (mid-size products short of cpus on the
  shared FLINT pool); PIPE built per-depth thread counts and napping teams for that (branch `cores`), not yet measured on
  the run box; if those waits go, ~36 min rehearsal, ~1.3 days full size [E]. Lead's position: 0.87 days is not
  reachable on this machine by anything known; ~1.3 days looks like the practical floor. Run-box sessions paused
  pending the owner (box spend 2026-11-12: $27.34 by the tracker; next two sessions ~$4); dev-box work continues.

- **Status 2026-11-12 (late), dev box only:** PIPE measured that the big RAM products should hold 5 threads each, not 8
  (5 primes; one per thread runs at 0.95–1.00 efficiency vs 0.70 at 8), lowering the free cpus the chain needs at
  ~1.05 ns/step from ~72–121 to ~57–84 [E]; built and bit-exact on branch `cores`. Prediction written before any run:
  rehearsal 5 at ~38–39 min (45.6 today), main waits for RAM products 595 s -> ~120–170 s; floor with no waits 35.7 min,
  ~1.3–1.4 days full size [E]. Not measured on the run box; sessions paused until the owner answers (next session:
  confined check + rehearsal 5 + a 2^39 base-rate run, ~$4–5). DISK drafted the candidate engine's runbook
  (`disk/RUNBOOK-candidate-draft.md`) and rewrote `disk/REPORT.md` around the four rehearsals. All boxes down; box spend
  2026-11-12 $27.5.

- **Reported 2026-11-24 (separate owner-started conversation, not yet checked by the speed lanes):** `engine-turbo/`
  (see `engine-turbo/RUNBOOK-turbo.md`) adds a Bailey 4-step out-of-core multiply (`OOC_PBP`). Claimed [M]: 20 GB
  oocbench on the run box 45.83 -> 23.29 s with `OOC_PBP=2` (-47% processor time, 38x less system time); a certified
  2^39 rehearsal from disk (8 disk depths, `-DC 64 -Z 3 -C`) in 614.72 s = 1.118 ns/step, peak RSS 52.5 GB, certificate
  OK; full-size `-plan` within limits (28.78 TB max store). Projection [E, from 2^39]: ~1.40–1.50 days, ~$80–86.
  Compare with rehearsal 4 at 2^41 before relying on it (different sizes; the lanes' rule is to quote from 2^41).
  **Review by the breakthrough lead (2026-11-23, `breakthrough/LOG.md`; code, logs, local `-plan`, no box):** holds up:
  the new disk multiply (same session, 20 GB: 45.8 s / 718 core-s tiled vs 23.3 s / 377 online, 32.7 s / 334
  streaming), the 2^39 certificate (9 segments, 215 new-style products), the lean in-RAM multiply halving memory at 2^36
  (60 vs 108–123 GB). Does not: 1.118 vs 1.244 ns/step compares 2^39 (RAM subtrees 2^31) with 2^41 (2^34; real run
  2^37.7), no same-size A/B; 52.5 GB is the same per step as 2^41; `-PBP` was not on the chain path in that run, and
  where it was (2^36 in RAM) turbo was ~10% slower than `next2` (93–94 s vs ~84 s with certificate, different
  sessions); 1.40–1.50 days is linear scaling, lead says 1.5–1.8 until full-size RAM subtrees are measured; `-plan`
  checks only the old tiled shapes; kill/resume never completed on the run box; saved oocbench logs read "residues BAD"
  (script passed `-prime 42`; the passing rerun is only in the transcript). Risks for the run: new multiply untested
  above ~20 GB / depth 31 (run needs 72–580 GB at depths 33–35); its RAM is outside the engine budget (1.2–1.3 TB
  before overlaps on 1.5 TB); 34–36 h spot with no off-box copy. Recommended first: ~75 min run-box session (~$3):
  2^39 with `-M 2^30` and the exact run options, kill/resume on the real drives, one new-style product at depth-8 and
  one at depth-6 shape; cap the new multiply's total RAM; try `-WA` from branch `cores` for the K = 8,192–16,384 waits.

## Ruled out, and why

| Idea | Why not | Where |
|---|---|---|
| burn-hydra's block pipeline | total work grows with the square of the step count | `hw/` |
| GPUs for the sequential chain | latency-bound: each small step depends on the previous one | — |
| GPUs for the big multiplies | no GPU multiply near this size; data crosses PCIe repeatedly; 30 TB disk limits | `hw/` |
| y-cruncher | no integer floor or loops in its formulas; its library is Windows-only, no disk mode | `hw/` |
| A repeating pattern in the parities | proved impossible (H(n) > n rules out 2-adic periodic points) | `math/` |
| BBP-style digit extraction | no formula exists for the constant; using `c` is circular | `math/`, `lit/` |
| A finite-state converter base 2 to base 3/2 | impossible by Akiyama–Frougny–Sakarovitch | `lit/` |
| Baby-step/giant-step (P-recursive) route | the orbit is not P-recursive (Stephan 2026) | `lit/` |
| Josephus / Collatz verification methods | plain iteration or the same recursion | `lit/` |
| FFT trading (van der Hoeven k-ary nodes) | at most 1.4x fewer flops, only at nodes >= 2^32 bits, but 2.1–3x more memory/disk traffic where those nodes live | `opt/`, `lit/` |
| Staying in the transform domain across steps | each split needs ordinary digits (an inverse transform); at most ~5% | `opt/` |
| Other split ratios, 4-way+ splits, base 3 / RNS / mixed radix, speculation, parities first | measured or counted: no gain (split ratios -0.4%, top split <2%) | `opt/` |
| A closed form or formula for `c` | worth at most ~1.7x even if one existed (needs `c` to 0.585m bits, then 3^m and one full product; measured at 2^28: quadratic-irrational best case 10.6 s vs Hydra 17.6 s; a π-like constant is slower than Hydra); none found by PARI lindep at 2,000–4,000 digits against standard constants, other orbits' constants and Mahler/automatic series; not algebraic of degree <= 32 | `formula/` |
| Structure in the parity sequence | 2^30–2^31 terms behave like coin flips: linear complexity n/2, all words to length 25, no automaton under 4,094 states in bases 2/3/5/6, no correlations (Beatty, log2 3, π, Thue–Morse, other orbits), flat spectrum, incompressible | `formula/` |
| AVX-512 IFMA NTT on Zen 4 | ties FLINT's AVX2 NTT (HEXL 3.69 vs 3.65 ns/point); on Intel EMR 1.1–1.44x at 2^10–2^15 points, Intel only | `lowlevel/` |
| Intel Emerald Rapids run box (i7ie.48xlarge) for the pipelined engine | 1.49x slower than Graviton4 at 2^36 (126–140 s vs 85 s) despite faster per-core leaf, flag round trip and FFT | `pipe/` |
| Truncation as a time saver | only O(M(n)) out of Θ(M(n) log n): about 3% at full size | `math/` |

## Corrected claims

- We said a fast way to our single bit would beat the radix conversion bound. Wrong: one integer-radix digit is
  already a log factor cheaper than all of them. A fast Hydra bit would be new about base 3/2 only. (`lit/`)
- We said radix conversion was unimproved since Schönhage (1971). Wrong: van der Hoeven (2016) does it in
  O(n log² n / log log n). (`lit/`)
- HARDWARE sized the disk part as about 70 full-size multiplications; ENGINE measured about 12. (`engine/`)

## Open leads

- Mid-depth products (nodes of 512–8192 limbs) bind after engine v2: a depth with one worker costs N x tau_d whatever
  the core count. OPT's model: 4–8 threads per product bring the in-RAM part to about 1 day. Measured (`lowlevel/`):
  the thread-team product (`lowlevel/pmul/hp_team.c`, merged in engine 2d01848) makes one product 2–5.7x faster, but
  inside the engine on 32 cores the whole run got slower (2^30: 3.54 -> 4.11 s): the extra threads slow the other
  depths and the waits move to K = 128–256 limbs, where products (10–30 µs) are too small to split. Untested at 128+
  cores; may need a structural change or a faster ~200-limb product. Until then the in-RAM part is ~4.3 days
  (Graviton4 + huge pages, estimated).
- Bottom-level assembly kernel (`lowlevel/ll_kern2.h`, x86 + arm64): ~2x faster on the deepest levels (0.37–0.50
  vs ~1.6 ns/step at K = 8); no effect on total time yet because the main thread waits on workers.
- Overlapping the disk products with the in-RAM work (each top product has a long window: ~8 h vs ~1.5 h of I/O at
  depth 2), so total time is max(compute, disk) rather than the sum: ~2.7 -> ~1.7 days (`opt/`).
- Deferred big adds: start the next multiply on the high parts of both summands, fix the carry later (`opt/`, needs
  ENGINE's NTT to prototype).
- Keeping the transform of 3^K on disk: ~18% fewer disk bytes (`opt/`).
- Machine choice: OPT's model favoured x86 (i7ie) for single-core speed, but LOWLEVEL measured the engine on 32 cores:
  Graviton4 (c8gd.8xlarge) 2^32 in 13.45 s vs Zen 4 (c7a.8xlarge) 15.3–15.5 s, 1.15x faster and cheaper, although
  its single-thread NTT is 1.5–1.9x slower. The chain is bound by cache-to-cache latency (adds, hand-offs), which a
  one-die mesh handles better than chiplets. A full-scale run on both decides (`lowlevel/`, `engine/`). Handoff
  cost on whale: 70 ns within a core complex, 210 ns across (`opt/`).
- Transparent huge pages (THP=always): 7% at 2^32 on Zen 4, ~2% on Graviton4; free to turn on (`lowlevel/`).
- Assembly leaves, AVX-512 IFMA NTT, Graviton kernels, huge pages, NUMA, io_uring: `lowlevel/`.
- The out-of-core multiply (`engine/ooc/`): written, bit-exact against flint_mpn_mul from RAM and from files with
  O_DIRECT; disk I/O is 22x the output bytes per product now, ~14–16x planned (`engine/LOG.md`).

## Open questions in print

- Odlyzko–Wilf (1991): an independent way to compute K(3).
- Knuth, "Ambidextrous Numbers" (2022), §7: can the n-th digit be computed asymptotically faster?
- Orbit of 10 is OEIS A381677 (no constant listed). A 2-adic Mahler-method transcendence argument via
  Σ e_n (2/3)^n = 30 (2-adic) = 3(10 − c) (real) might prove the parities are not automatic; it would compute nothing
  (`formula/`).
- Elsenhans (arXiv 2502.16743, 2025): published state of the art for huge Collatz-type orbits, same recursion.
