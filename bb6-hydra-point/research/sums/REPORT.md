# SUMS report: sums instead of adds above the pipeline (`-SM 1`)

2026-11-12. Labels: [M] measured (machine, size), [E] estimated, [P] proved. Dated history, every command and number:
`LOG.md`. Spec: `../speed/DESIGN.md` ("Sums instead of adds"); model `../speed/sums_ref.py`. Engine branch `sums`
(worktree `../engine-sums`, from `integration`), measured build 7ec66f3:

| commit | what |
|---|---|
| 8444922 | `-SM 1` |
| 5840c83 | worker waits without yield loops |
| 20fd984 | powers; `-SMTS` |
| 3de0773 | `-SMF`, `bench/fusetest.c` |
| 4544cf2 | per-buffer waits |
| 18287b0 | fused-sum table |
| 7ec66f3 | `-SMW` |

Results: `results/s1/`, `results/s4/` (48-core dev boxes), `results/r1/` (the run box). Scripts: `box/`.

## Bottom line

- **Built, bit-exact, measured on the run box.** On i8ge.48xlarge, B(r,512) (`-PK 512 -PC 16 -TF 1 8 -PI 1000`), one
  session [M]:
  - 2^36: off 84.77 s; `-SM 1` 79.83 s (−5.8%); `-SM 1 -SMF 1` **78.50 s (−7.4%)**.
  - 2^34: off 26.93 s, −7.4% and −8.4% respectively.
  - Long-run rate (2^34 → 2^36): **1.123 → 1.066 → 1.045 ns/step**.
  - Processor time at 2^36: user 8,804 → 8,392 → 8,228 s (−6.5%), system 297 → 224 s.
  - Peak RSS at 2^36: 117.6 → 124.7 GB (+6%).
- **Against the 0.2-0.25 ns/step predicted: 0.078 ns/step measured (long-run, with `-SMF`).**
  - Main's adds really leave the chain: 16.3 s at 2^36 → 0. Like for like, the adds at depths ≥ 11 were 0.20 ns/step.
  - About 0.12 ns/step comes back: main's bottom sums (0.035 ns/step), main's extra waits for products at
    K = 2,048-16,384 (0.06), and posting (0.01).
  - The extra waits come from the range sums now sitting in front of those products, which are 3-50 µs on one
    thread at K ≥ 2,048 (the lead's warning, measured).
  - At the critical first team (K = 512) the warning did not materialise. Main waits less for those products than
    off (2.5 → 2.05 µs per node), and the K = 512 product is unchanged (24.5 → 24.6 µs).
- **Recommendation:** `-SM 1 -SMF 1` for the run box's B(r,512) configuration (−7.4% wall, −6.5% processor time,
  +6% peak RSS). The next −0.04-0.06 ns/step is in the big-K range sums (below, open).
- On 48 cores (dev boxes) the chain is bound by single-thread products and nothing shows:
  - 2^36 B(r,256): −1.4%.
  - 2^34 with two small teams: +3.6-5.7%, with the team products ~8% slower. That 8% does not appear on the run box
    and was not caused by the waits (`-SMW 0` against `-SMW 1`: 80.13 against 79.83 s).

## The merge: branch `next` (for the 2^41 rehearsal)

- Worktree `../engine-next`, branch `next` = 9e17360: integration cb8f860 (DISK: store-file pool and -DSUM on by
  default), pipe d3d9e28 (its head; PIPE's new leaf as the default pipe.c build, -UW / -TK / -PG / -PH / -PX / -B,
  message and mode switches), sums 7ec66f3, and one fix commit. Frozen while DISK rehearses on it.
- Conflicts:
  1. `Makefile`: kept PIPE's separate `bin/pipe.o` build and added `sums.c` to `bin/hydra`'s dependencies.
  2. `worker_main` in `hydra.c`: kept the sums split (`wmul` / `old_job` / `worker_sm`) and added PIPE's thread
     names.
  3. The options in `hydra.c`: kept both sets.
  4. `test_disk.sh` CONFIGS: kept DISK's `-NOSUM` config and the two `-SM` ones.
- Two problems found that were not textual conflicts:
  - DISK's test_cert section 4 started its kill target through `$H`, which sums had made a timeout wrapper, so
    `kill -9` would have left the engine running. Now `bin/hydra`, and every kill loop has a deadline.
  - With uneven splits (-a 0.37) -SM had switched itself off: the bottom-size table was too small (16). It is now
    64, and test.sh fails an SM config that switches -SM off. Production (α = 0.5) was not affected, but the
    earlier -a 0.37 test configs had not run -SM.
- whale, all 0 failures (LOG.md STATUS):
  - test.sh: 272 with the SM options on every standard config, 527 with the pipeline + SM block, 272 plain.
  - test_disk.sh with the SM options and -DSUM: 80.
  - test_cert.sh: all four sections, including -SM kill/resume and kill while a disk value is a sum.
- Recommended run line:
  `bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 3 -U 60 -H 12000 -HK 5 -PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1`
  (DISK's -DSUM and pool are defaults; PIPE dropped -PG and -w 4 after measuring).
- Not covered on whale: real teams with -TK and -SMF (left to DISK's run-box test.sh).
- Memory risk: -SM can hold one more product buffer per RAM depth, about +40-60 GB at -M 2e9 [E], and -XB does not
  count it (within noise at 2^36).

## Job B (late waits at K = 2,048-16,384; branch `sums`, after 7ec66f3, not in `next`)

- Pre-sums while inputs are late (workers at K <= `-SMPK` 2^22, and main at the bottoms).
- Range sums of >= 8,192 limbs at the FLINT-thread depths on the worker's FLINT threads (`-SMPS`).
- The root's exit sum in one parallel pass, instead of one add_into per addend.
- Posting printed without the start-up power wait.
- Branch `sums` 5624ff3 = job B + `next` merged in (no conflicts).
- whale suites on it, all 0 failures:
  - test.sh: 272 with the SM options on every standard config, 527 with the pipeline + SM block, 176 for the
    job-B options (-SMPS / -SMPK / -SMP 0 with stress, -Z, uneven splits).
  - test_disk: 80.
  - test_cert: all four sections.
- **Measured (run box r2, 2^36, the recommended line, same session):** off 80.97 / 80.74 s; `-SM 1 -SMF 1` as in
  next 76.98 s (−4.8%); with job B 77.05 s. Job B does not win as a whole:
  - The one-pass exit sum works: 2.85 → 1.84 s.
  - The pre-sums change nothing measurable.
  - Sums on FLINT threads are 1.5-3x slower at K = 16,384-131,072 (main's waits at 16,384: 0.26 → 3.64 s) and
    faster only at the top depths (134 M limbs: waits 3.82 → 2.52 s).
- New defaults (95ecbae): pre-sums off, FLINT-thread sums from 2^19 limbs, exit sum one-pass. Expected −2.3 s at 2^36
  against next [E], not measured.
- Main's waits are still 12.6 s against off's 7.6-8.2. The extra sits at K = 2,048-8,192 (+2.4 s; teams of 4 with
  the fused sum at 8,192 under -TK 4096 4) and at the top depth (134 M, +2 s), against −2 s at K = 512.

## What was built

- **The recursion (`engine-sums/sums.c`).**
  - Values above the pipeline are lists of addends aligned at limb 0.
  - Each node's worker sums its [K, top) range of every addend, as plain integers, and multiplies the sum by 3^(64K).
  - The recursion goes on with every addend cut to [0, K).
  - Main sums [0, K) at the bottoms (K ≤ PIPEK) and runs the old path there (the pipeline) on the sum mod 2^(64K).
    The excess c becomes one more addend, c 3^(64K), from a table built at setup.
  - No carries anywhere: H^k(2^k q + r) = 3^k q + H^k(r) for every r ≥ 0 (DISK's observation; my first version
    carried between ranges and was dropped before any timing).
- **Roots and the old path.** Every whole-number `A()` with K > PIPEK at a RAM depth and no truncation is a root:
  the top call, each RAM subtree under the disk depths, and the whole children on a truncated right edge. Its list
  is summed once at the exit. The old path is untouched everywhere else (disk depths, `-b` nodes, non-pipeline
  bottoms), and `-M3` stays selectable.
- **Lifetimes.**
  - 2-4 product buffers per depth, used in turn (`-SMB`).
  - Two bottom outputs, the root's input, and the table.
  - Each write is a version, and readers are counted per version in 8 slots per buffer (more than the 4-job ring).
    Two slots (parity) deadlocked; see LOG.
  - A writer waits until the previous version has no readers.
  - Lengths are exact once written. Bounds only decide which jobs count as readers.
- **Powers.** The size walk gets 8 bits of slack for the redundant sums, and a job asks for its power only if an
  addend can reach K. Marking every slot needed cost 25 s of start-up and 15 GB on the first box run.
- **Team depths.**
  - `-SMTS L`: the range sum split over the team.
  - `-SMF 1`: the range sum fused into the team product's residue pass (`hp_mul_precomp_team_sum`,
    `fftp/hp_team.c`).
    - Each team thread sums its own limb chunk of every addend, with chunk ends on coefficient boundaries, then
      converts it.
    - A chunk's carry goes into its last coefficient as c 2^bits.
    - Exact while the profile's bound has headroom (checked; at the team depths it has 10x to 10^5 x), else the
      serial path.
- **Waits.** Per-buffer futex words with sleeper counts. Spin-class workers spin ~1 ms before a nap. `-SMW 0` gives
  the earlier shared-word waits.
- **Integrity.**
  - Residue checks (`-Q`) on SM products. For the fused form, q = Q + Σ c_i 2^(64 L_i+1).
  - `HYDRA_FAULT` hits SM products.
  - The certificate is unchanged: the same leaves in the same order.
- **Diagnostics.** A per-depth `-v` table:
  - workers: inputs, sum, readers, product, check, limbs and adds per job, overflows, team/fused counts;
  - main: bottom sums, and its waits by the depth of the product waited for.
  - Also the `SMDEBUG=1` watchdog, and `-SMS 1` stress: random delays, and bottom outputs split into two addends so
    that nearly every range sum overflows into its top limb.

## Tests (all 0 failures)

- **whale** (4 cpus, `-P`):
  - test.sh with the SM block (4 configs × full / `-b 1` / `-b 17`, `-Z` certifies): 176, 80 and 112 checks.
  - test_disk.sh with `-SM`: 75 checks, twice.
  - test_cert.sh:
    - section 1: 48 of 48 accepted, including all-in-RAM and disk with `-SM`;
    - section 2: 22 faults caught, 0 missed;
    - the `-SM` fault cases one by one: 11 caught, 1 never fires;
    - section 3 (no `-SM` case) was cut by a time limit.
  - fusetest against GMP: 1,900 products (team sizes 1-8).
- **Dev boxes:**
  - test.sh with the pipeline plus the SM block: 476 checks.
  - `-SM 1` on every standard config: 272.
  - The SM block with teams / `-SMTS` / `-SMF` / `-Z`: 272.
  - fusetest, team sizes up to 12: 2,000 products, 0 bad.
- **Run box:**
  - test.sh with `-SM 1` on every standard config: 272 checks.
  - The same with `-SMF 1` on the SM block: 272 checks.
  - fusetest, teams of 8 and 16: 1,000 products.

## Where main's time goes now (run box, 2^36, s; off → `-SM 1 -SMF 1`)

| | off | `-SM 1 -SMF 1` |
|---|---|---|
| pipeline (stage 0) | 52.3 | 50.8 |
| adds above the pipeline | 16.3 | 0 |
| bottom range sums | 0 | 2.4 (1,998 limbs, 2.9 adds per bottom) |
| waits for products | 7.5 | 11.6 |
| posting | | 0.6 |
| root exit sum (same work as off's top-depth adds) | | 3.0 |
| start-up wait for powers (fixed cost, both) | 8.3 | 9.8 |

Per depth (µs per node), main's waits off → `-SMF`:

| K | 512 | 1,024 | 2,048 | 4,096 | 8,192 | 16,384 | 32,768 | 65,536 |
|---|---|---|---|---|---|---|---|---|
| off | 2.5 | 0.4-0.8 | 1.3-1.8 | 0.7-1.0 | 1.6-4.1 | 7.8 | 2.4-4.1 | 0.9-1.2 |
| `-SMF` | 2.05 | 0.9 | 2.5 | 4.9 | 5.6 | 9.2 | 4.4 | 1.1 |

Workers' range sums with plain `-SM` (one thread):

| K | 512 | 1,024 | 2,048 | 4,096 | 8,192 | 16,384 | 32,768 | 65,536 |
|---|---|---|---|---|---|---|---|---|
| µs per job | 0.97 | 1.6 | 3.0 | 5.7 | 23 | 50 | 103 | 206 |

Reads of addends from other caches do not dominate: they run at 0.5-1 ns per limb.

## Open follow-ups

1. **Big-K range sums** (K ≥ 16,384, no teams). They are serial on the worker before the product: 50-206 µs, ~7-8% of
   the product, and the main cause of the extra waits there. Split them over the worker's FLINT threads, or fuse them
   into `hp_mul_precomp`'s own residue pass, the same construction as `-SMF`. Worth ~0.01-0.02 ns/step [E].
2. **K = 2,048-8,192 with `-SMF`.** The products still run 1-4% slower and main waits 1-4 µs more per node, worth
   ~0.03 ns/step [E]. The fused path's per-thread chunk sums read the addends from other teams' caches (possibly
   the other socket for the top workers), so it needs a per-phase profile.
3. **The low-range helper** (the lead's idea). Priced at ≤ ~0.03 ns/step [E]: main's bottom sums are 0.035 ns/step on
   the run box, and a helper would save about half of that, plus ≤ 0.5 µs per node at the first team, which `-SMF`
   already covers. Not built.
4. **Disk depths.** These are lane DISK's (the range sum fused into the disk product's read pass). Here the old
   path stays on whole numbers at the RAM/disk interface, and each RAM subtree pays one exit sum (the same work as
   the old path's adds at those depths).
5. **Memory.** +6% peak RSS at 2^36 from the extra product buffers. `-SMB 2` (two per depth) costs nothing measurable
   on 48 cores; it is untested on the run box.
6. **Dev-box only.** The ~8% slower team products at K = 128-256 with small teams on 48 cores; cause open, as for
   PIPE's M3. Not seen on the run box.

## Spend

Dev boxes ~1 h (~$0.3 [E]); run box r1 17 min ($0.62) and r2 14 min ($0.53), from `aws/spend.py`. Total ~$1.5 of
$6.
