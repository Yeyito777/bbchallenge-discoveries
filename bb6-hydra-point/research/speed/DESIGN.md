# Speed program: design and targets

2026-11-11. Owner: "we're not running this at 3.3 days, this is a test of your ability to see how far down you can
get the hydra point". This file is the shared specification for the speed lanes. Lanes log in their own folders
(`pipe/`, `disk/`, ...); this file is kept by the lead. Labels: [M] measured, [E] estimated, [P] proved.

## Target (owner, 2026-11-12): 4,000 core-hours, 250 GB peak memory

Owner, after the 1.8-day / 8,000-8,400 core-hour / 738 GB result: "i want 4k core hours, 250GB peak mem", and when
asked what counts as a core-hour: **"core hours is proxy for lowest time without spamming machines"**. So the goal is
the shortest wall time on one machine; core-hours only rules out buying speed with more boxes. 4,000 core-hours on
the 192-vCPU box is **0.87 days = 0.65 ns/step all-in**. Peak memory toward 250 GB comes second, and its cost in
time is to be stated. (A slow run on 40-48 busy cores would reach 4,000 core-hours at about 3 days; that is the
wrong direction and is dropped.)

Where it stands [M at 2^36-2^38, E to full size]: **about 1.94 days**, chain-bound at ~1.46 ns/step. (The
1.74-1.82 reported earlier left out the disk depths' additions on the main thread: +0.15 ns/step, +0.20 days;
DISK's walk of the disk recursion matches the measured 2^36/2^38 adds, loads and stores to 2-8%.)

| chain item, Graviton4 run box | ns/step | lever |
|---|---|---|
| pipeline: leaf 0.557 us per 1,024-step block | 0.54 | leaf at ~2x its dependency chain: specialized leaf (PIPE) |
| pipeline: main's other work 0.13 us, wait for stage 1 0.064 us | 0.19 | trims; then the stage-1 loop (PIPE) |
| main's adds at the RAM depths | 0.28 | sums instead of adds (SUMS) |
| main's adds, loads and stores at the disk depths | 0.15 | sums at the disk depths (DISK) |
| waits for products (K = 512: 24.5 us of a 24.05 us window) | 0.10 | binds again once the pipeline is faster |
| certificate hook and checkers | ~0.07 | |

Tried and closed: the Intel box of the same size (i7ie.48xlarge, 96 cores / 192 threads) is 1.49x slower at 2^36
(126-140 s against 85 s): main's adds 0.66 ns/step, the stage-1 round trip 0.34 us per block against 0.064, product
waits 0.27; its leaf is faster (0.46 us) but that is not enough [M pipe session 14]. The run stays on i8ge.48xlarge.

Below about 1.3 days the drives and the cores bind as well [E, DISK's model]: at a chain of 1.0 / 0.75 ns/step the
run takes 1.56 / 1.49 days at today's drive efficiency (0.48 of the drives' limits, 28.5 GB/s in aggregate) and
1.36 / 1.10 at 0.70; products use ~55 of the ~90 cores the pipeline leaves free. Drive bytes at full size: products
3,340 TB, the disk adds 663 TB (16%), loads and stores 37, segment checks 39.

Memory [E, DISK]: today's configuration peaks near 1,100 GB (not 738: the in-RAM subtree gets a full-size input and
FLINT's scratch is ~7x the products in flight). Fewer GB cost days as things are: ~710 GB +5%, ~540 +9%, ~335 +17%,
~245 +27%. A leaner in-RAM multiply for the top RAM depths is being priced. For wall time the box's RAM is there to
be used (-XR at depth 9: about -0.11 days for ~250-310 GB more).

Expected, each to be measured on the run box before it counts: sums at RAM and disk depths -> chain ~1.0, ~1.35-1.4
days (drive-bound without the drive changes); leaf and stage loop -> chain ~0.75-0.85; then drives and cores hold the
run near 1.05-1.15 days. 0.87 needs bytes and work cut as well.

Milestones are wall days on one box: 1.5, 1.3, 1.1, 0.87.

### Measured on 2026-11-12 (run box unless stated; 2^36, long-run ns/step)

| change | result | status |
|---|---|---|
| Intel box of the same size (i7ie.48xlarge) | 1.84 against 1.24 ns/step at 2^36 | closed |
| leaf: 13-bit table, 39-step passes, index recurrence without mask or shift on the chain | leaf 0.484 -> 0.382 us standalone; block 0.742 -> 0.68 us; engine 1.13 -> 1.082 | default on `pipe` |
| generated leaves (rounds, assembly), pipeline mode 3, early pieces, message protocols | no gain | closed |
| `-UW 1 -TK 4096 4` (non-spinning workers unpinned, teams of 4 from K = 4,096) | 81 pinned threads instead of 100, 1.075 | adopted |
| stage folding `-PG`; `-w 4` | +4%; +35% | dropped |
| sums at the RAM depths `-SM 1 -SMF 1` | 84.77 -> 78.50 s (1.123 -> 1.045, old leaf); adds 16.3 s gone, sums 2.4 s, waits +4.1 s | adopted |
| sums at the disk depths `-DSUM`, store-file pool | 2^38 from disk: same wall (chain-bound there), main's disk-depth time 8.2 -> 6.3 s, peak RSS 239 -> 185 GB, certified | default on integration |
| store-file pool (no XFS unwritten-extent conversion) | one product, 2 drives: 48 -> 19.3 core-s/GB | default on integration |

| K = 512 team product: range CRT, flat teams, spin-only hand-overs (`-TC 1 -TQ 1 -WS 1`) | 23.6 -> 13.1 us in situ; chain at 2^36 1.08 -> 1.006-1.018 with everything merged (branch `next2`) | adopted |
| `-w 6`; stage folding again; job B of the sums (pre-sums, FLINT-thread sums) | +23%; no gain; no gain | dropped |
| cpu split `-DC n` (disk products and I/O on their own cpus) | chain slow-down per disk product in flight +0.293 -> +0.016 ns/step | adopted |

**The rehearsals** (2^41 from disk, `-b 1 -Z 3`, 8 disk depths, 240 disk products, 49.4 TB moved; all certified,
one output hash) [M]:

| | engine | wall | ns/step | main's waits for RAM products |
|---|---|---|---|---|
| 1 | integration (sums at disk depths, pool, per-drive queues) | 60.8 min | 1.659 | 1,174 s |
| 2 | `next` (+ new leaf, 81 pinned, sums at RAM depths) | 54.2 min | 1.479 | 1,189 s |
| 3 | `next` + `-DC 44` | 50.6 min | 1.381 | 968 s |
| 4 | `next2`, B(r,256) with 60 pinned threads, `-DC 52` | 45.6 min | 1.244 | 595 s |

- The run is short of cores, not of drives: confined to 140 cpus the B(r,512) chain loses 20% (91.7 s at 2^36)
  and B(r,256) with 21 fewer pinned threads wins (80.8 s). The remaining 595 s of waits are at K = 8,192-32,768,
  mid-size products on FLINT's shared pool when cpus are short. PIPE's branch `cores` (per-depth thread counts,
  napping teams above K = 8,192) is built for that and not yet measured on the run box.
- One disk product of full-size shape (0.58 TB out): 20.6 core-s per GB at 1.11 GB/s [M].
- Full run [E, DISK's model fitted to the four rehearsals]: 1.64 days with the split, 2.15 without. Not measured:
  the chain's base rate at full-size RAM subtrees (2^37.7 steps against 2^34 in the rehearsals).
- If the remaining waits go, the rehearsal is ~36 min and the full run ~1.3 days [E]. 0.87 days is not reachable
  on this machine by anything known.
- The earlier figures of 1.74-1.94 days were sums of parts measured apart; the first run with real overlap between
  disk products and the chain (rehearsal 1) corresponds to ~2.2 days. Estimates now come only from rehearsals.

## Objective (owner, 2026-11-11)

Reach the hydra point with as few resources as possible, through algorithmic and engine gains, not through more
hardware: fewest core-hours, and lower memory requirements count too ("this is the kind of engineering problem I'm
talking about"). No added machines. Measures, reported together for every configuration:
- core-hours: cores of the machine the run occupies x hours it occupies them (idle cores count), with the processor
  time actually used next to it;
- peak RAM the run needs (not what the box has), and the smallest RAM it still runs in and at what cost in time;
- peak disk.
Today's memory figures: a 1.5 TB box, of which the in-RAM levels hold about 0.6 TB of products in flight and the
multiply buffers 0.4-0.8 TB [engine README]; peak disk 72.8 TB at `-U 40`, 85.9 TB at `-U 60` [engine disk plan].

- Today: 192 cores x 79 h = about 15,200 core-hours, of which about 2,400-2,600 are work (in-RAM products 60-70
  core-days [M engine], transforms of the disk products ~37 core-days [E]). Five sixths of the rented core-hours
  are cores waiting for the main chain.
- So the first lever is the chain (the same machine for less time), then the disk part, then the work itself.
- Every lane reports both numbers for every measurement: wall time on the box, and total processor time
  (user + system over all threads, with time spent spinning stated separately where it can be).

## Where the time is now (one i8ge.48xlarge, 192 Graviton4 cores)

Chain 2.07–2.16 ns/step (2.9 days), disk part 1.8 days alongside, total 3.3 days. From
`engine/results/i8ge.48xlarge-hw3.txt` (2^37 steps, 284.5 s) [M]:

| Main thread | s | ns/step |
|---|---|---|
| waiting for a product (69.8 s of it at nodes of 256 limbs) | 71.5 | 0.52 |
| adds of worker results at nodes of 256 limbs and up | 38 | 0.28 |
| bottom kernel (K ≤ 16) and its share at K = 32–128: hand-offs and adds | 175 | 1.27 |

Per-core facts used below [M, `lowlevel/REPORT.md`]: bottom kernel 0.50 / 0.65 ns/step at K = 8 / 16 on Graviton4
(0.37 / 0.43 on Intel Emerald Rapids); handing limbs to another core costs 1.0 ns/limb and a flag round trip
256–271 ns on Graviton4 (2.1 ns/limb, 105–122 ns on Intel); a 16 x 26-limb product is about 0.3 µs on Graviton4.

## Three floors on one box [E]

- Chain: N x (what the main thread must do itself). With everything but the leaf moved off it: ~0.6–0.7 ns/step
  on Graviton4, ~0.45–0.5 on Intel.
- Processor work: in-RAM products 60–100 core-ns per step [M engine profile, E to full size] plus ~37 core-days of
  transforms for the disk products: 0.5–0.7 day on 192 cores at full use.
- Disk: 254 TB of product output x 13.5–17 disk bytes per byte, writes capped at 25 GB/s: 0.9–1.2 days at full
  drive use with today's pass structure.

So one box bottoms out near one day. Going well below needs the in-RAM part and the disk part on different
machines (the account's spot quota is 192 vCPUs today).

## Milestones

| | Change | Chain ns/step | Run |
|---|---|---|---|
| now | | 2.07–2.16 | 3.3 d |
| M1 | pipeline bottom (below) replaces every node up to 512 limbs | ~0.9–1.0 | disk-bound, 1.8 d |
| M2 | disk part: fewer bytes per product, drives kept busy, depths 8–9 in RAM | | ~1.2–1.4 d |
| M3 | adds and unloads off the main thread (low limbs first), products on deadline-ordered teams | ~0.65–0.75 | ~1.0–1.2 d |
| — | in-RAM part and disk part on separate machines | | < 1 d, not pursued |

Every milestone is a measured number on the run box before it counts.

Owner, 2026-11-11: nothing unusual in the AWS account and no large spend. So: one machine, the existing spot
quota (192 vCPUs), no quota request, small dev boxes, a few short sessions on the run box. Budget for the speed
lanes: $12 each, sessions on the run box only with the lead's OK.

## The pipeline bottom (lane PIPE)

**What it replaces.** Every node of K ≤ K_pipe limbs. Today those are the bottom kernel (K ≤ 16), three levels of
worker products (32–128) and the level where the main thread waits (256).

**The block map.** With c = 16 limbs per chunk, B = 2^(64c), P = 3^(64c) (26 limbs), one block of 64c steps is

    x' = (x >> 64c) * P + H^(64c)(x mod B).

Running K/c blocks on x is A(x, K) = q * 3^(64K) + H^(64K)(r), by the halving identity.

**Redundant chunks, no carry between stages [P].** Write x = Σ_j Y_j B^j with 0 ≤ Y_j < 2^(64(c+1)): chunk
values of c+1 limbs that are allowed to exceed B. Let X_0 = Y_0 mod B, v = Y_0 div B, O = H^(64c)(X_0) < P,
Z = O + v P, and Π_j = Y_j P for j ≥ 1, each split in base B as Π_j = Π_j[0] + Π_j[1] B + Π_j[2] B²
(16, 16 and ≤ 11 limbs), Z = Z[0] + Z[1] B. Then x' = Σ_i Y'_i B^i exactly, with

    Y'_0 = Z[0] + Π_1[0]
    Y'_1 = Z[1] + Π_1[1] + Π_2[0]
    Y'_i = Π_(i-1)[2] + Π_i[1] + Π_(i+1)[0]        (i ≥ 2)

as plain integer sums, each below 3B, so they fit c+1 limbs. No carry ever crosses a chunk boundary: the
overflow limb of a chunk is simply multiplied along with it. The identity is exact for any redundant input, and
A(x, K) = q~ 3^(64K) + H^(64K)(r~) holds for any split x = r~ + 2^(64K) q~ with q~ ≥ 0, so a loaded value may
carry its overflow in its top chunk. Normalize only when a number leaves the pipeline.

**Stages.** Stage j ≥ 1 is a pinned thread that owns Y_j: each block it computes Π_j (one 17 x 26-limb product,
~0.3 µs), publishes it, then forms Y'_j from its own middle piece and its two neighbours' published pieces.
Stage 0 runs the existing bottom kernel on X_0 and forms Y'_0. All stages run in lockstep; all communication is
between neighbours; there is no ripple. Expected cycle per block: the larger of the leaf (0.44 µs Intel, 0.67 µs
Graviton4 for 1,024 steps) and a neighbour round trip plus one product.

**Sizes.** Loading 512 limbs and running 32 blocks computes B(r, 512), output ≤ 812 limbs: 52 stages. In
general a node with input n limbs and K limbs of steps needs (n + 0.585 K)/16 stages. Work is 0.033 K
limb-products per step, about twice the divide-and-conquer levels it replaces at K = 512, but it is spread over
the stages and none of it is on the critical path. K_pipe and c are parameters to measure.

**Requirements for the engine.** Node sizes at and below K_pipe must be multiples of c: round the splits above
K_pipe to multiples of K_pipe/2 and run the remainder as one short node first, the way the engine already
treats N mod 64. Truncated nodes (the right edge) keep the old path. The certificate hook becomes one
`cert_leaf` per block (the 16-limb X_0).

## Sums instead of adds (lane SUMS, 2026-11-12)

Main's adds above the pipeline are 0.28 ns/step of the chain's 1.27 on Graviton4 [M pipe, 2^36], and more on a CPU
where limbs handed between cores cost more (2.1 ns/limb on Emerald Rapids against 1.0). M3 moved them to the
producers (each worker adds its product into the node's output) and lost to hand-overs. This design removes them
instead: **no value above the pipeline is ever added up.** Reference model: `speed/sums_ref.py` (720 cases against
plain iteration, limbs of 2-8 bits).

- A value is a list of **addends, all aligned at limb 0**: a node's output is its product plus its B part, and the
  B part is again a product plus a B part, down to the pipeline's output. Addends are written once and then only
  read.
- **Whoever needs limbs [lo, hi) of a value sums that range of every addend itself.** `A(x, K)` splits x at limb K:
  the node's worker sums the q range and multiplies it by 3^(64K); the recursion goes on into limbs [0, K), where
  the next worker takes [K/2, K), and so on down the left spine; the main thread sums only [0, PIPEK) and feeds the
  pipeline. At a node boundary every limb of the value is claimed by exactly one consumer, all at once and in
  parallel.
- **No carries at all** (found by DISK, 2026-11-12; my first version carried between ranges and corrected the
  products). H^k(2^k q + r) = 3^k q + H^k(r) holds for every r >= 0, not only r < 2^k. So a range is summed as plain
  integers and its overflow stays in the top bits of that consumer's sum: q is the sum of every addend's [K, top)
  range, and the recursion goes on with every addend cut to [0, K), whose sum may exceed 2^(64K) by a few bits.
  Only the pipeline needs exactly PIPEK limbs: the main thread's sum r gives it r mod 2^(64 PIPEK), and the excess
  c = r >> (64 PIPEK) (at most the number of addends) adds the addend c * 3^(64 PIPEK), from a table of multiples.
  Consumers are fully independent of each other.
- Counts [model, 1,024 pipeline nodes]: the main thread reads 4.0 node-lengths of addends per pipeline node (one
  the pipeline's own output, one the table entry), i.e. ~1,024 foreign limbs per 32,768 steps = ~0.03 ns/step on
  Graviton4 against 0.28 today; a product reads 3.5 addends on average instead of one q; lists reach 12 addends;
  the excess at the pipeline stays below 8. Total add work is about the same as today, on the workers, before each
  product (~1 us at K = 512 unless the team splits it). Since no carry is needed, the range sum can go straight into
  the product's limb-to-residue pass (sum the addends' coefficient slices: about +4 bits of headroom).
- Lifetimes: two product buffers per depth (first and second product of a node alternate) and two pipeline output
  buffers; a buffer is rewritten half a node after its last consumer was posted. Guard it with a reader count, do
  not rely on the timing.
- Lengths: every addend's exact length is known when its product completes, which is before the boundary that
  consumes it; a sum's bound is the longest addend plus one limb, and the top consumer normalizes. Bounds never
  pass from node to node.
- Old path kept, on whole numbers, where it is not worth it: truncated nodes (`-b`), the disk depths, leaves
  without the pipeline. The value is summed once (in parallel) at that interface.
- Later, if it pays: a helper that keeps the running sum of the low ranges of the addends already complete, so the
  boundary costs the main thread and the first team one read each; the range sum fused into the product's
  limb-to-residue pass (no q' buffer); the same at the disk depths (the product's read pass sums the addends, and
  the separate add passes over the drives disappear).

Expected [E]: 0.2-0.25 ns/step off the chain on Graviton4 (1.27 -> ~1.05), more on Intel.

## The disk part (lane DISK)

Per product today: read a, write T(a) (2.9x the output), read T(a) and the cached T(3^K), write T(c), read T(c),
write the output: 16–17 disk bytes per output byte, 6.8 of them writes, on drives that write 25 GB/s and read
50 GB/s. The engine gets 55% of the mixed bandwidth, and its products are also limited by the RAM budget
(80 threads, ~2.4 s/GB at full size against 0.58 at 192 threads). Levers: transforms packed to 50 bits per
residue (2.3x instead of 2.9x); asynchronous I/O so a few threads keep every drive busy; products of depths 8–9
(and 7 where it fits) entirely in RAM with the same code; the write share reduced. Target: the disk part under
1.2 days on one box, measured per product on 2–4 drives and then on the run box.

## Measuring: coarse and cheap (owner, 2026-11-11)

Cheap measurements that keep most of the accuracy, so the work moves faster. An estimate good to 15-20% is enough
to choose between designs.
- Chain: the engine at 2^32 and 2^34 steps on one dev box of 32-48 cores, with the per-depth profile; the rate on
  the run box is predicted from that profile and the windows.
- Disk: one product of 2^31 or 2^32 limbs on 2 drives, scaled by the measured per-drive rates.
- Core-hours, peak RAM and peak disk of the whole run come from the model fed with those rates.
- No full-size shapes, no long soaks, no sweeps over every combination. Box sessions planned ahead, under about
  30 minutes. One short run on the run box at the end confirms.
- whale: builds and small correctness tests only, at most 4 threads, `nice -n 19`, seconds each, under 2 GB.

## Rules for the speed lanes

- The engine is `../engine/` (nested git). Do not edit it in place: `git -C ../engine worktree add
  ../engine-<lane> -b <lane> <base>` and work there; `ln -s ../engine/deps deps`. ENGINE (the certificate lane) is
  editing `../engine/` itself on `main`; its work lands first and the lead merges.
- Bit-exact first: every change keeps `test.sh` and `test_disk.sh` at 0 failures, and new kernels get their own
  tests against `bin/hydra_ref` (or plain iteration) before any timing counts.
- Measure on AWS spot, not whale (`../../../../../aws/COMPUTE.md`, `box.sh`; `BOX_ARCH=arm64` for Graviton). whale is
  for editing, builds and runs of a few seconds. Tear boxes down when idle. Budgets are per lane, in the brief.
- Log as `../README.md` says: dated `LOG.md`, `REPORT.md`, measured vs estimated, no absolute paths or private
  details, no commits outside your worktree branch, nothing posted anywhere.
