# breakthrough/ log

Lane BREAKTHROUGH: one more attempt at a mathematical speedup worth a lot, after `math/`, `lit/`, `formula/` and
`opt/`. Machine for everything below: whale, one thread, a few core-minutes in total. No cloud spend. Paths are
relative to `breakthrough/`.

## 2026-11-10

### Read first
`README.md`, `FINDINGS.md`, `BRIEF.md`, the reports of `math/`, `lit/`, `formula/`, `opt/`, the start of
`formula/LOG.md`, and the parts of `engine/LOG.md`, `engine/README.md`, `engine/RUNBOOK.md` on truncation, residue
checks and the chain.

### Thought through and dropped (no code; reasons in REPORT.md §2–3)
- A formula for c: useful only if c is algebraic. Dead end, agrees with `formula/`.
- Parallel in time: speculation, parallel prefix over blocks, guess-and-repair of the parity string. Dead end: a
  block hands on 0.585 K fresh bits (identity 1 below), and the repair problem is the original problem on the tail.
- Newton or fixed-point doubling on c or on the parity string. Dead end: no smoothness, one parity per iteration.
- Relaxed 2-adic multiplication. Dead end: the sum is a base change, not a product.
- The 3-adic mirror (backward map ceil(2y/3)), the delete-every-third sieve, the Josephus link, the
  three-distance theorem for the smallest elements of the residue set. Dead end: all restate the problem.
- Mixed base 2^a 3^b and chip-firing ("exploding dots") forms. Dead end: normalization is the same carries.
- Precomputing the linear part of every block from the start value alone. Dead end: the linear stream
  `floor(10 (3/2)^t)` costs a recursion of the same size, and the late part still follows the same chain.
- Starting products early by linearity. Checked `opt/` §7's count: the dependent part is 0.585/1.585 of what is
  stated there. Verdict unchanged (≤ ~1.3x on the per-depth bound for ~1.5x more work).

### Identities (`identities_check.py`)
```
python3 identities_check.py
identity 1 (linear part minus late part): ok
identity 2 (parity = next term mod 3; ceil(2y/3) undoes H): ok
identity 3 (delete-every-third sieve): ok
identity 4 (phi and its two functional equations): ok  c = 9.508315509841706
identity 5: K=12: s_K takes 129 distinct values over all 2^K inputs; (3/2)^K = 130
```
Identity 1 on 20,000 random (K < 200, R up to 400 bits) cases; identity 2 on 5,000 steps from 10; identity 3 for
m ≤ 8; identity 4 on 60 steps and 200 random u; identity 5 exhaustive for K = 12. Verdict: all hold. They explain
the structure and give no shortcut.

### The certificate (`cert_check.py`)
Found while asking whether a guessed parity string can be checked: it can, in one commutative pass, and with the
full final number that is a complete proof of the run (REPORT.md §1).
```
python3 cert_check.py        # seed 20261110
N=   4096 leaf=   64  true run accepted: True   faults accepted: log bit False, final number False, mid-run state False, last leaf False
N=  65536 leaf= 1024  true run accepted: True   faults accepted: log bit False, final number False, mid-run state False, last leaf False
N= 200704 leaf= 1024  true run accepted: True   faults accepted: log bit False, final number False, mid-run state False, last leaf False
per-subtree form, 4 subtrees of 16384 steps: all accepted: True; wrong output accepted: False
random log with an X derived from that same log: accepted: True  (expected True: such an X proves nothing)
all checks behaved as expected
python3 cert_check.py 7      # same lines
```
The last line is the reason a truncated run cannot be certified from residues alone: an X computed from the log
passes for any log. First idea (carry residues of the truncated high parts through the recursion and compare at the
end) was wrong for exactly this reason; dropped.

### Checker cost (`cert_leaf_bench.c`)
```
gcc -O2 -march=native -o cert_leaf_bench cert_leaf_bench.c && nice -n 19 ./cert_leaf_bench 3000000
2000 leaves match the plain iteration
3000000 leaves, 4 primes: 1351 ns per leaf (1.319 ns per step)
full run: 1.12e+11 leaves -> 42 core-hours on this core
```
Measured, whale (Ryzen 5 3600XT), load average ~1.2, one thread. Plain `%` on 128-bit values, no Montgomery, no
assembly: an upper bound on a careful checker. The Graviton4 figure (≈ 60 core-hours) is extrapolated at 1.5x from
`lowlevel/`'s single-thread ratios, not measured.

### Literature re-check (web searches, lookups only, nothing posted)
Queries: "fast algorithm iterate floor(3n/2) … Hydra Antihydra"; "Josephus constant K(3) Odlyzko Wilf independent
method"; "rational base 3/2 … conversion from binary algorithm complexity"; the machine's name with "simulation
steps 2026"; "Consistent Collatz … relaxed multiplication 2-adic"; arXiv 2607.01270 (abstract). Result: nothing
beyond `lit/`. Verdict: no new method in print.

### Machine-checked proof (`rocq/Certificate.v`)
After the owner said he wants the run proved and no second run. Written in Rocq because Coq 8.20.1 is installed
on whale (no Lean toolchain here).
```
cd rocq && coqc Certificate.v        # 2.0 s user
Closed under the global context      # x5: certificate, log_certificate, handover, bad_primes_bound, hydra_point
```
Failures on the way: `cbn` turns `1 * X` into a `match` on X and unfolds `Nat.ltb`, after which `lia` and `apply`
fail; fixed by `change … with …` instead of `cbn` in every base case. First idea for the instance, a literal
`114817814715809%nat`, would be a unary number; the step count is `Z.to_nat 114817814715809`, never computed.

### Complete coverage without the full final number (paper count)
A truncated output cannot be certified, but the run can be cut into segments that each end in a whole number
(REPORT.md §1). Count: right-edge node of K steps, input K + g bits: the left child's last product in full
(+0.29 K bits) and the node's first product in full (+0.79 K); the top one differs because `x_(N/2)` has only
0.29 N bits (+0.34 N). Sum 0.34 N + 0.27 N (1 + 1/2 + …) ≈ 0.88 N bits ≈ 12.6 TB. Not simulated with
`engine/model/`. Verdict: looks cheaper than the untruncated run (+23 TB); needs ENGINE.

### Not done
- The certificate is not in the engine. Variant A's cost to the run is taken from `engine/LOG.md` and `opt/`, not
  re-simulated; `engine/model/diskplan.py` would have to be rerun untruncated.
- The pipeline of REPORT.md §4 is a count on paper.

## 2026-11-11

Owner: "Get this done and get the hydra point to <1day if you can't do it lmk."

### libcert (`cert/`)
```
cd cert && make test
leaf: 928 cases against plain iteration
speed: chain side 76 ns per leaf; one checker thread 1168 ns per 1024-step leaf (1.14 ns/step) -> 36 core-hours for the full run
all tests passed
```
(The 76 ns includes generating the random test input; the hook itself is about 40 ns.) One bug found by reading
before the first run: an empty chunk kept across `cert_take` kept its old step offset; the offset is now set at
the first leaf of each chunk.

### Inside the engine (scratch copy of engine commit 1c03431 + `cert/engine-hooks.patch`; engine/ untouched)
```
./test.sh 1 64 65 4097 100003 1000000 3333333        # the engine's own test: 112 checks, 0 failures
cert/test_engine.sh SCRATCH
1. true runs: 117 accepted with identical output, 0 bad
2. injected faults: 43 caught, 0 missed (2 runs where the hook did not fire)
3. forced disk mode: 6 accepted with identical output, 0 bad
```
Overhead on whale, 8 threads, load average 7–10: 2^26 0.957 s without, 0.939–0.974 s with; 2^28 4.689 s without,
4.824 / 4.868 / 4.926 s with 1 / 2 / 4 checker threads. Verdict: works; overhead within noise at 2^26, about 3–5%
at 2^28 on a loaded machine, to be measured on the run box.

A first run of the timing loop printed nothing for the `-Z` cases: the loop ran under zsh, which does not split
`$z`, so the engine got one argument "-Z 2" and printed its usage. Rerun under bash.

### Under one day
Read `engine/results/i8ge.48xlarge-hw3.txt` (the 2^37 profile) and the README's estimate section; queried the
account's quotas (`aws service-quotas list-service-quotas --service-code ec2`, eu-north-1: standard spot 192
vCPUs, on-demand 16) and instance facts (`describe-instance-types`: i8ge.48xlarge 2.7 GHz, 300 Gbit/s;
i7ie.48xlarge 3.2 GHz, 200 Gbit/s; spot $2.389 and $3.067/h). Verdict in REPORT.md §8: not on one machine.

### Handed over
The engine-side work (resume sums in the manifest, whole numbers at segment ends, rehearsal) went to the manager
conversation with the patch and the test results. The machine-to-bit proof runs as lane `proof/`.


## 2026-11-12

### The first N mod 64 steps (gap reported by the manager)
The engine runs N mod 64 = 33 steps on a 128-bit value before the limb recursion, so the certificate covered
64 K = 114,817,814,715,776 steps from H^33(10), not m steps from 10.
- Rocq (`rocq/Certificate.v`): `start_value` (Hn 33 10 = 6153400), `m_split`, `hydra_point_start`
  (Hn m 10 = Hn m_long 6153400), `hydra_point_engine`. `coqc Certificate.v`: six "Closed under the global context".
  My first constant for H^33(10) was wrong (6405441, written from memory); the proof refused it. Use the computed one.
- `cert/`: `cert_start` recomputes H^rem(x) by plain iteration and returns its residues; `make test` passes (it
  checks H^33(10) = 6153400).
- Engine main (commit 9437a33): both final checks take the start from `cert_start` and compare it with the engine's;
  the line reads `certificate: OK (N steps: the first r by the checker, 64K certified, ...)`.

### A bug of mine: -Z shadowed the engine's own -Z
`cert/engine-hooks.patch` used `-Z` for the checker threads. The engine already had `-Z` (DSMALL: disk products
below that many limbs run in RAM), parsed later in the same chain, so it could no longer be set. The engine's
`test_disk.sh` and `test_cert.sh`, and my `cert/test_engine.sh` part 3, pass `-Z 1024` and the like to force small
products onto disk: since the certificate went in they ran with **0 disk products**. Found when reading the option
list for the fix above.
- Fix (commit 9437a33): DSMALL is `-DS`; both engine scripts and `test_engine.sh` updated.
- Quick check with real disk products [M whale, N = 3,333,333, 4 threads]: whole run, `-M 1024 -DS 1024 -Z 2`:
  certificate OK, output identical, 59 disk products; `-M 2048 -DS 2048 -b 1 -Z 2`: certificate OK, 6 segments,
  low limb identical, 24 disk products; `OOC_FAULT=1 -Q 1`: exit 3, "INTEGRITY FAILURE: run certificate"; without
  `-DS`: 0 disk products.
- Still owed: the full `test_disk.sh` and `test_cert.sh` with real disk products (asked of ENGINE on a small box).
- Lesson: check the option list before adding a letter; a shadowed option fails silently.

### The certificate hook's cost on the chain (after DISK measured +6.4% for -Z 3 at 2^38 on the run box)
Suspected the copy into chunk memory that a checker core touched last. `cert_test.c` now times the hook in steady
state (the chain does ~0.4 us of other work per leaf, 3 checkers keep up): 22-25 ns per 16-limb leaf on whale,
with or without write prefetching three lines ahead. So the copy is about 0.02-0.03 ns/step and prefetching does
nothing; removed again. The 6.4% was a comparison across two box sessions (357.4 s with -Z, 335.9 s without), so
part of it is session-to-session noise and part the three checker threads' cores; not measured apart. Dead end for
the hook; the earlier 57 ns figure in the test was first-touch page faults of fresh chunks, not steady state.

### The owner's target, and a day as lead of the speed lanes (06:30-17:40Z)
Owner: "i want 4k core hours, 250GB peak mem"; asked what a core-hour counts: "core hours is proxy for lowest time
without spamming machines". So: shortest wall time on one machine; 4,000 core-hours = 0.87 days on 192 vCPUs.
My first reading (a slow run on 40-48 busy cores, ~3 days) was the wrong direction and was dropped the same hour.

What I proposed, and what the measurements said (lanes' logs have the commands; this is the scoreboard):
- Intel box of the same size would be faster where the chain is stuck: **wrong** [M pipe s14: 1.84 against 1.24
  ns/step at 2^36]. Its leaf is faster, but the stage-1 round trip, main's adds and the product waits are worse.
- "Sums instead of adds" (`speed/sums_ref.py`, DESIGN.md): a value stays a list of addends, consumers sum their own
  ranges. My first version carried between ranges and corrected products by linearity; DISK pointed out the identity
  holds for any r >= 0, so no carries are needed at all, and the model shrank to ~40 lines (720 cases). Predicted
  0.2-0.25 ns/step on the chain; **measured 0.078** [M sums r1: 84.77 -> 78.50 s at 2^36]: part of the removed adds
  came back as waits for mid-size products. Adopted. At the disk depths (DISK, `-DSUM`): certified, no wall change
  at 2^38, where the chain binds.
- The leaf: counted its dependency chain at ~33-35 cycles per 40-step pass against ~60 measured and suspected
  store forwarding, branches and shift glue: **all three wrong** [M pipe s16: the excess is the 552 multiplies not
  hiding under the chain]. The index recurrence I gave (unmasked index into a duplicated uint16 table, one load and
  one add per round; checked in Python for B = 10, 12, 13) **held**: chain alone 0.227 -> 0.178 us per block; leaf
  0.484 -> 0.382 us; engine 1.13 -> 1.082 ns/step. Rounds with a bulk multiply and assembly: no further gain.
- Stage-1 linearity split (main multiplies its own overflow, low half) and early low pieces: **no gain** [M s19];
  my count left out ~0.2 us per stage per block of messaging. Time-triggered polling and one-flag-line messages:
  worse [M s20]. The pipeline block stays near 0.68 us on this machine.
- Thread economy: asked for a table of chain rate against pinned threads; `-UW 1 -TK 4096 4` free, folding +4%,
  `-w 4` +35% (both estimates behind them were PIPE's and were wrong; measured, dropped).
- Estimates of the full run that I passed upward and had to correct, in order: 1.74-1.82 days (parts summed), 1.94
  (disk-depth adds added), 2.3-2.5 (DISK's first cores model, inputs taken with a tile shape 16x too small), ~2.0
  (rehearsal 2 scaled), 1.6-1.7 (model fitted to four rehearsals). Lesson, now a rule in DESIGN.md: a full-size
  figure comes from a rehearsal with real overlap between disk products and the chain, or it is labelled a model.
- What moved the measured number: four certified 2^41 rehearsals, 60.8 -> 54.2 -> 50.6 -> 45.6 min. The largest
  single causes were found by the lanes from timers, not by my counts: disk products sharing cpus with the chain's
  helpers (DISK: +0.293 -> +0.016 ns/step per product in flight with a cpu split), and the K = 512 team product
  spending half its time in a CRT phase FLINT splits over three threads (PIPE: 23.6 -> 13.1 us).
- Verdict on the target as of today: 0.87 days is not reachable on this machine by anything known. With the waits
  that remain removed (595 s of 2,736 s in rehearsal 4) the full run is ~1.3 days [E].

## 2026-11-23

### Review of `engine-turbo` (branch `turbo` 27e5e70, off `cores` 29e37cf; built by another conversation for the owner)
Read-only: its RUNBOOK-turbo.md, the diff against `cores` (2,588 lines: `ooc/ooc_pbp.c`, `fftp/hp_pbp.c`, a float
FFT, c = 20/24 leaves), its session scripts and raw logs, and one local dry run of its full-size `-plan` (arithmetic
only, 2 cpus, seconds). No box, no change to its tree.

What it is: (1) `OOC_PBP`: a disk product keeps one prime of the whole product in RAM at a time (4-step FFT, rows
in cache) instead of tiles of all 8 primes on disk; "online" mode also keeps the output in RAM and writes only the
result, "streaming" mode writes packed residues once. (2) `-PBP`: the same prime-by-prime idea for in-RAM products
without a cached transform, ~1.2x scratch instead of FLINT's 11.4x. The chain side is `next2`'s arm c unchanged.

Holds up [their M, read from the logs]:
- 20 GB product, 16 drives, same box and session: tiled 45.8 s / 717.6 core-s (372 s kernel); online 23.3 s /
  377 core-s; streaming 32.7 s / 334 core-s. A real halving of the disk products' processor time where it applies.
- 2^39 from disk, 8 disk depths, `-Z 3`: 614.72 s, certificate OK over 9 segments, 187 online + 28 streaming
  products with the engine's residue checks on. So the new multiply is exact at that size.
- 2^36 in RAM with `-PBP`: peak RSS ~60 GB against 108-123 GB for `next2`.

Does not hold up as stated:
- "1.118 ns/step, down from 1.244" compares 2^39 with 2^41 from different sessions. Same number of disk depths, but
  the RAM subtrees were 2^31 steps (`-M 60000000`) against 2^34, so two fewer depths of big RAM products compete for
  the chain side's cpus. No run of the old and new engine at one size exists.
- "Peak RSS 52.5 GB, 3.5x lower than 184-188 GB": the 2^41 run is 4x larger; per step it is the same.
- `-PBP` was not on the chain's path in that rehearsal: `-v` prints every RAM depth as `8p` (cached transform, pool
  of 8). Where it was (2^36 in RAM, top depths uncached) the run took 93.2-94.2 s with `-Z 3` against `next2` arm
  c's 79.5 s without `-Z` (~84 s with it) [different sessions]: about 10% slower, main waiting 29.7 s for products
  against 13.5 s. The full run's RAM subtrees are 2^37.7 steps with uncached top depths, i.e. the 2^36 case.
- "1.40-1.50 days" is 1.118 ns/step scaled linearly (1.49 d). Until a run with full-size RAM subtrees exists I
  would say 1.5-1.8 days.
- "0 shapes outside the limits" (`-plan`): the plan lists the tiled shape of every node; it has no entry for the
  `OOC_PBP` path, so it says nothing about that path's RAM or transform sizes.
- The saved oocbench logs say "residues BAD" for every 20 GB product, the old tiled code included: the script
  passed `-prime 42`. The rerun with 2^61 - 1 that passed is reported in the transcript, not in a saved log.
- Kill and resume on the run box: the 2^37 run was killed after 40 s and the script stopped there (a shell bug);
  resume with `OOC_PBP` was then checked on whale only.

Risks for a full run as written in the runbook:
1. Sizes never run: `OOC_PBP` products up to ~20 GB of output and transform depth 31; the run needs 72 GB (depth
   9) to 580 GB (depth 6) and depths 33-35, the range where the author already found one failure by reasoning.
2. RAM is not budgeted: each `OOC_PBP` product takes up to `OOC_PBP_GB` = 250 GB (112 / 224 GB online at depths
   9 / 8, 105 / 211 GB streaming at 7 / 6) outside `-XB`'s accounting, and `dlevel.c` is unchanged. One product per
   depth is 652 GB; with `-XB 350` of tile buffers and 200-300 GB of RAM levels that is 1.2-1.3 TB before any
   overlap of two products at one depth, on a 1.5 TB box. The runbook's 900-1,050 GB is an estimate.
3. 34-36 h on spot with no copy off the box.
Cheapest way to close 1-2 and the estimate: one run-box session of ~75 min (~$3): `hydra 39 -M 2^30` with the
run's option line (four 2^37-step RAM subtrees, `-PBP` on the chain's path; ~12 min); kill -9 and resume at 2^37
on the drives; one online product at depth-8 shape and one streaming product at depth-6 shape.
Not used by the runbook though built for the waits it still shows (43.9 s at K = 16,384, 37.7 s at 8,192 of
614.7 s): `cores`' `-WA` (5 threads per big product) under the cpu split.

## 2026-11-25

### The full run was launched by the other conversation (not by this lane)
Per the manager: the owner started the full run from the "turbo" conversation at 2026-11-25 05:12Z on a
c8a.48xlarge (Zen 5, 192 cores, us-east-1a) with 5 persistent EBS volumes and its own monitor with relaunch on spot
reclaim. Its figures, **that conversation's projection, not a measurement**: ~0.46 ns/step, ~14-16 h.
- Nothing of this lane is involved: no box, no files touched, run-box sessions still paused.
- My review of 2026-11-23 covered `turbo` 27e5e70 on the Graviton4 box only. The Zen 5 machine, the EBS layout and
  whatever changed in the engine after 27e5e70 were not reviewed by me, so the three risks listed there (sizes
  never run, RAM outside the engine's budget, kill/resume on the real drives) are neither confirmed nor cleared
  for this configuration.
- The result to trust is the engine's last line, `certificate: OK (114817814715809 steps: ...)`, with the bit read
  from the output; `breakthrough/rocq/Certificate.v` and `proof/rocq/HydraPoint.v` are what that line rests on.
