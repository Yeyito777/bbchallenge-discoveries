# Lane BREAKTHROUGH: is there a mathematical speedup worth a lot?

2026-11-10. Target: `e_m = H^m(10) mod 2`, `H(n) = floor(3n/2)`, `m = N = 114,817,814,715,809`. Starting point:
everything in `FINDINGS.md` and the `math/`, `lit/`, `formula/` and `opt/` reports, which I read first. Labels:
**[P]** proved here, **[M]** measured (whale, one thread), **[A]** argued, not built.

## Verdict

**No.** I found no mathematical speedup, and after this pass I think none is within reach of known mathematics.
The three ways a large gain could come all close, each for a reason that can be stated:

1. **A formula for the constant `c`** would not help even if one existed, unless `c` were algebraic. Every known
   non-algebraic constant costs at least O(M(n) log n) to compute to n bits, the same order as the Hydra recursion
   itself, and the bit still needs `c` to 0.585 N bits and a full-size product (`formula/` measured ≤ 1.7x in the
   best case). `c` is not algebraic of degree ≤ 32 (`formula/`). [A]
2. **Running the time steps in parallel** is blocked by an exact identity: a block of K steps hands exactly
   0.585 K fresh, input-dependent bits to everything after it (§2). Guessing ahead L steps therefore costs 1.5^L
   candidates, so a million processors buy about 34 steps of lookahead. [P] for the identity, [A] for the
   conclusion (it assumes those bits are incompressible, which every test in `formula/` supports).
3. **Inside the halving recursion** the work, the per-depth stream bound and the chain floor are as `opt/` says.
   I re-derived them independently and found one inaccuracy that does not change the outcome (§3).

What is left is engineering, already priced in the ledger (chain scheduling, disk traffic): at best about 1.8x.

Two things came out of the search that are worth having, neither of them a speedup:

- **A complete certificate for the run, checkable in linear time** (§1). It bears on the open decision of how to
  verify the bit: about 40–60 core-hours of a 100-line independent program instead of a second multi-day run.
  Its soundness is machine-checked in Rocq (§6).
- **A structural idea for the mid-depth waits** (§4): a short pipeline at the bottom instead of the recursion.
  An engineering lead for the "open lead" in `FINDINGS.md`, not a breakthrough.

## 1. A linear-time certificate for the whole run

**Claim [P].** Let `x0 ≥ 0`, `N ≥ 0`, bits `e_0 … e_(N−1)` in {0,1} and an integer `X` satisfy

    2^N X + Σ_(i<N) e_i 2^i 3^(N−1−i) = 3^N x0.                                   (*)

Then `e_i = H^i(x0) mod 2` for every i, and `X = H^N(x0)`.

*Proof.* For N = 0, (*) reads X = x0. For N ≥ 1 reduce (*) mod 2: every term but `e_0 3^(N−1)` on the left is
even, so `e_0 ≡ x0 (mod 2)`. Then `3^N x0 − e_0 3^(N−1) = 3^(N−1)(3 x0 − e_0) = 2 · 3^(N−1) H(x0)`. Subtract and
divide by 2: the same identity holds with N−1, `H(x0)`, and the bits shifted by one. Induct. ∎

So (*) is a full certificate: any bit string and any integer that satisfy it are the true parities and the true
final value. No trust in how they were produced is needed.

**Checking it is linear.** (*) is an identity between integers of about 1.585 N bits. Test it modulo k random
61-bit primes chosen independently of the data:

- the sum is a Horner pass over the parities (one pass, any number of threads: the terms commute);
- `X mod p` is one pass over the final number; `2^N`, `3^N` are modular powers.

If (*) is false, the difference is a nonzero integer below 2^(1.585 N + 5), so it has at most 3.0e12 prime factors
above 2^60, out of 2.7e16 primes in [2^60, 2^61). A random such prime accepts a false certificate with probability
below 1.2e−4, and four independent primes below 2e−16. [P]

**What the engine would have to provide.**

1. *The parities.* The chain already holds them: the input of each bottom-kernel call (16 limbs for 1,024 steps)
   determines those 1,024 parities, and the checker recomputes them from that input with its own plain code. So the
   engine only copies 128 bytes per bottom call into a ring buffer (N bits in total, 14.4 TB over the run, about
   55 MB/s; nothing is stored). The checker folds `P = 3^1024 R − 2^1024 H^1024(R)` of each logged input R into the
   running sums.
2. *The final number as a real integer.* See the two variants below.

**Why X must be a number the run actually produced.** An X derived from the log by ring operations (for example by
carrying residues of the never-materialized high parts through the recursion) satisfies (*) for any log
whatsoever; `cert_check.py` demonstrates this with a random log. The statement being checked is "X is an integer",
which is a 2-adic fact, and no residue modulo an odd prime can see it. For the same reason the truncated outputs
of a `-b 1` run cannot be certified this way.

**Three ways to use it.**

- **Complete, by segments (my pick if the aim is to need no second run).** Cut the run at N/2, 3N/4, 7N/8, …,
  down to the last in-RAM piece. Each segment starts from the low bits of the previous segment's result and must
  end in a number the run keeps whole; the identity then certifies that segment, and `handover` in the Rocq file
  shows that passing on only the low bits is sound. Every step of the run lies in exactly one segment, so
  everything is covered: leaf kernel, every product and add, splits, disk numbers, checkpoints, resumes.
  - What the run must keep whole that it now cuts short: `x_(3N/4)` (6.3 TB instead of 3.6 TB), then the
    mid value of each later node on the right edge (4.6, 2.3, 1.15 TB, …, about 2.6x their truncated size).
    `x_(N/2)` is whole already.
  - Cost, counted on paper, not simulated [A]: two products per right-edge node computed in full instead of
    their low part, about 0.88 N bits ≈ 12.6 TB more product output, 5–7% of the out-of-core total and inside the
    disk part's slack. Largest product result 6.3 TB (5.7 TB x 0.61 TB operands), against the 5.69 TB the
    pre-flight ran. ENGINE has to confirm with `engine/model/` and the startup shape check.
- **Complete, from the full final number.** Run untruncated and check (*) once against `H^N(10)` (8.4 TB). Same
  coverage, but about 23 TB more product output and a final product of 340e9 x 710e9 limbs (figures from
  `engine/LOG.md` and `opt/`). The segment form gives the same guarantee for about half the extra work.
- **Partial, no change to the tested disk plan.** Keep `-b 1` as it is and certify what is whole anyway: the first
  half outright (`x_(N/2)` exists in full), and in the second half every node whose output is kept whole, which
  at each depth is all but the last two (at the first in-RAM depth those two can be kept whole for free, 22 GB
  each). Not covered: the truncated products on the right edge of the second half, two to three per disk depth,
  about two dozen in all; they keep only the engine's own per-product residue checks.

All three need the leaf log and the checker, and the residues of the numbers involved, which the checker should
compute from the bytes itself.

**Cost [M].** `cert_leaf_bench.c`: an unoptimized checker (32-step passes, plain `%` reductions, four primes) takes
1,351 ns per 1,024-step leaf, 1.32 ns per step: 42 core-hours for the whole run on a whale core. Allowing 1.5x for
Graviton4, about 60. The run itself is about 15,000 core-hours. One or two checker threads keep up with the chain
at 2.16 ns/step, so the check finishes with the run. Its 2,000 random leaves match a bit-by-bit iteration.

**Tested [M].** `cert_check.py` (direct iteration as the "engine", N up to 200,704, leaves of 64 and 1,024 steps,
four random 61-bit primes, two seeds): the true run is accepted; a flipped bit in one logged leaf input, a final
number off by one or with one flipped bit, a state corrupted in mid-run with the run carrying on consistently, and
a wrong last leaf are all rejected. The per-subtree form accepts four true subtrees and rejects a wrong output.

**What it replaces.** The runbook's suggestion for an independent check is a second run with different settings:
another ~3.3 days and ~$190, on the same engine. A complete form gives a stronger guarantee (it is independent of
the engine's code, not only of its settings) for a fraction of a percent of the compute. The partial form gives
that for the first half and for all in-RAM work, with no change to the big-number plan.

**Not done.** Nothing here is wired into the engine. Checkpoint and resume need the sums kept per finished subtree
(the block sums compose: `P_node = 3^(K/2) P_left + 2^(K/2) P_right`), which fits the manifest but is unbuilt.

## 2. Why the steps cannot be run in parallel

**Identity [P].** For R ≥ 0 and K ≥ 0, with `P_K(R) = Σ_(i<K) e_i 2^i 3^(K−1−i)` over the parities of R:

    H^K(R) = floor(3^K R / 2^K) − s_K(R),      s_K(R) = floor(P_K(R) / 2^K),      0 ≤ s_K < (3/2)^K.

(From `3^K R = 2^K H^K(R) + P_K(R)` and `P_K ≡ 3^K R (mod 2^K)`.) So the output of a block splits exactly into a
part that is linear in the input, which can be computed ahead of time from the input alone, and a correction of
0.585 K bits that exists only once the block has run. Checked on 20,000 random cases (`identities_check.py`).

**Consequences [A].**

- The next block's input is (known in advance) − s_K: 0.585 K unknown bits. Speculating across a boundary of L
  steps needs 1.5^L candidates. Parallel-prefix composition needs the map `R ↦ s_K(R)` in compact form, and no
  structure in it has ever been found (`formula/`).
- Verification has no such chain (§1): checking a proposed parity string is one commutative sum. Generation is
  sequential, verification is not. That asymmetry is why a certificate exists but a parallel generator does not.
- A guessed parity string cannot be repaired quickly either: the residual of (*) is again a base-2/3 digit
  expansion problem, with digit sets {0,1} or {−1,0} by position, i.e. the original problem on the tail.

Other reformulations I worked through, none of which gives a handle:

- `e_n = x_(n+1) mod 3`, and `H^m(N)` is what is left of N after m rounds of deleting every third element; so
  `x_m` is the 11th smallest element of a set of 2^m residues mod 3^m. The backward map `ceil(2y/3)` reads trits
  as H reads bits: the same problem mirrored.
- `x_n − c (3/2)^n = φ(x_n)`, where `φ(z) = Σ e_i(z) 2^i / 3^(i+1)` is a continuous map from the 2-adic integers
  to [0,1] with `φ(2u) = (2/3) φ(3u)`, `φ(2u+1) = 1/3 + (2/3) φ(3u+1)`. The factor 3 inside is what stops any
  finite recursion; in the 2-adic logarithm multiplying by 3 is a translation, but the `−e, /2` step is additive
  and the two structures do not mix.
- Newton-type doubling needs a map that is smooth in some metric; the parity map is nowhere 2-adically
  differentiable, and the fixed-point form `c = 10 − Σ e_i(c) 2^i/3^(i+1)` gains one parity per iteration.
- Relaxed (online) multiplication would give M(n)·(log n)^o(1), but the sum is an evaluation at 2/3 (a base
  change), not a product; expressing base change by relaxed products would already beat van der Hoeven's 2016
  radix conversion bound.

## 3. The recursion: what I re-derived, and one correction

- With unlimited threads the critical path is the leaf chain plus adds, provided each product finishes inside its
  window. The condition is a per-limb budget: a product at node size L limbs must cost at most about 32·64·δ ≈
  13–22 ns per limb of wall time (δ = 0.4–0.7 ns/step). `opt/`'s measured table puts single-thread products at
  2.5–5x over that budget from 64 limbs up, which is the whole of the chain problem. Same conclusion as `opt/` §1.
- **Correction to `opt/` §7** ("the dependent part 3^K (s_u − r_v) is as large as P_v"). By §2 the part that
  depends on the previous node is `3^K × (0.585 K bits)`, not `3^K × (1.585 K bits)`: 2.7x smaller as a schoolbook
  product, 1.46x in FFT cost. It does not rescue the idea: with the early part on a second thread the worst
  per-window load at a depth falls by at most about 1.3x for about 1.5x more work, less than threads inside one
  product give. [A]
- Chain floor: ~0.15–0.4 ns/step (5–13 h) for any method that consumes parities in order, as `opt/` §1.5 says.

## 4. A lead for the mid-depth waits: a pipeline at the bottom [A]

`FINDINGS.md` lists the waits at node sizes of 128–256 limbs as open ("may need a structural change"). The
quadratic block pipeline was ruled out for the whole run, but not as the bottom of the recursion, where the
quadratic factor is a small constant.

- Stage 0 is the main thread and the present 16-limb bottom kernel. Stage i holds limbs [16i, 16i+16) of the
  working number and multiplies its chunk by 3^1024 (26 limbs) once per 1,024-step block: 416 limb products.
- By §2 the only late input to the block after a leaf is 10 limbs plus a carry. The main thread multiplies those
  into its own 16 limbs itself (about 160 limb products), so it never waits on a round trip; every other hand-off
  between neighbouring stages has at least one block of slack.
- S stages replace the recursion's depths from 16 to 16·S limbs. Counted in limb products (0.32·S per step)
  against `opt/`'s per-depth costs, the work is about the same at S = 16 (256 limbs) and within about 1.5x at
  S = 64. The critical path is the leaf plus one small product: roughly 0.6–0.8 ns/step.
- Above 16·S limbs, products are 100 µs and up, where the thread teams in `lowlevel/` already give 2–5.7x.

If it worked as counted, the in-RAM part would drop to about a day and the run would be disk-bound at ~1.7 days,
the 1.8x the ledger already quotes for chain work. It needs a new threaded kernel, integration and big-box
sessions. I did not prototype it.

## 5. Literature re-check (2026-11-10)

Six searches (queries in `LOG.md`): fast iteration of floor(3n/2), the Josephus constant K(3), conversion to
base 3/2, Consistent Collatz, the machine's wiki page. Nothing newer than `lit/` found: the wiki still describes
the same recursion ("near linear") with memory as the limit and estimates this run at "a few weeks with ~10 TB";
Bello-Cruz and Quintero-Contreras (arXiv 2607.01270, 2026) treat fixed points of the Josephus function J_4 by
3-adic valuations, with no algorithm for the constant.

## 6. What is machine-proved, and what "proving the simulator" can mean

`rocq/Certificate.v` (Coq 8.20.1, standard library only, compiles in 2 s, `Print Assumptions` reports no axioms):

| Theorem | Statement |
|---|---|
| `certificate` | bits in {0,1} and an integer X satisfying (*) are the true parities, and X = H^N(x0) |
| `forward` | the true parities and H^N(x0) satisfy (*) |
| `log_certificate` | the same for the sum a checker forms from a list of leaf inputs, K steps each |
| `halving`, `locality`, `handover` | H^k(2^k q + r) = 3^k q + H^k(r); the low w bits after a + b steps need only the low b + w bits after a |
| `bad_primes_bound` | k distinct primes ≥ 2^b that all divide D ≠ 0 force 2^(bk) ≤ \|D\|: a false identity passes for at most log2\|D\| / b large primes |
| `hydra_point` | `certificate` at N = 114,817,814,715,809, x0 = 10 (the step count stays symbolic) |

With this the engine needs no proof. It becomes an untrusted producer of a log and a few whole numbers, and what
has to be trusted shrinks to:

1. the theorems above (checked by the Rocq kernel);
2. the link from the machine to the bit, "H^m(10) odd implies the machine halts". rwst's Lean file proves the
   machine follows Racheline's rules; the last mile (the rounds 1 → 7 → 24 → 301 → 459,271,258,863,235 and the
   parity condition) is so far checked by scripts (`check/`, `math/`), not in a proof assistant;
3. the checker program, about 100 lines. Unverified today (`cert_leaf_bench.c` is a timing prototype). It could be
   written as a Rocq function with a proof that "accepts" implies (*) modulo each prime, and extracted;
4. that the checker ran, on that log, with primes chosen independently of the data, and the bound of §1 on a
   false accept (below 2e−16 with four 61-bit primes).

Two limits, stated plainly:

- **Proving the engine itself is not practical.** It is about 3,900 lines of its own C on top of FLINT's FFT,
  assembly kernels, thread teams and direct disk I/O. Verifying code of that kind is a research project of months,
  and the certificate makes it unnecessary.
- **"The machine halts" cannot become a theorem the kernel checks from start to finish.** No proof assistant can
  replay 10^14 steps on terabyte numbers, and items 3–4 are a program run, not a proof term. The honest final
  statement is: proved mathematics, plus one run of a small checker, with error odds below 2e−16.

## 7. The checker library, tested inside the engine (2026-11-11)

`cert/` holds the certificate as a library (`cert.h`, `cert.c`, plain C and pthreads). The chain calls
`cert_leaf(input, n, K)` at each bottom call; checker threads recompute every leaf from its logged input with their
own code (32-step passes, an 8-step table) and keep `A = Σ R_j (2/3)^(t_j) − H^(k_j)(R_j) (2/3)^(t_j + k_j)` modulo
four random 61-bit primes. A segment from `in` to `out` over S steps passes when `in = A + (2/3)^S out` modulo
each prime, which is (*) divided by 3^S. Sums of consecutive blocks compose (`cert_join`), so they can be stored
per finished node and survive a resume.

- `make test` [M whale]: 928 leaf cases against bit-by-bit iteration (every K up to 64 limbs, short and extreme
  inputs); true runs accepted and a wrong final number, a flipped log bit and a mid-run corruption rejected, with 1
  and 4 checker threads; a run cut in three with the sums joined; a segment certified from its own start and
  rejected for the wrong start; residues in pieces against a slow reference.
- Inside the engine [M whale]: `cert/engine-hooks.patch` is 14 lines against engine commit 1c03431 (option
  `-Z threads`, hooks at the two leaf sites of `A()`, final check). On a scratch copy, `cert/test_engine.sh`:
  117 runs over the engine's 13 test configurations and 9 sizes accepted, each with output identical to
  `hydra_ref`; 43 injected faults (`HYDRA_FAULT` at five depths, three configurations, `-Q 1` so the engine's own
  residue checks are off) rejected, none missed; forced disk mode 6 of 6 accepted.
- Cost [M whale]: chain side about 40 ns per bottom call (2^28 steps: 4.69 s without, 4.82–4.93 s with, on a
  loaded machine); one checker thread 1.17 µs per 1,024-step leaf, 36 core-hours for the whole run.
- Not built: sums stored in the manifest for resume, and the whole numbers at segment ends (§1). Both are in
  the engine's disk layer and were handed to ENGINE through the manager on 2026-11-11.

## 8. Can the run go under one day? No, not on one machine [E on M inputs]

Asked by the owner on 2026-11-11. The inputs are the engine's own measurements on the run box.

**Where the chain's 2.07 ns/step goes** (`engine/results/i8ge.48xlarge-hw3.txt`, 2^37 steps, 284.5 s):

| Part | Seconds | ns/step |
|---|---|---|
| main thread waiting for a product, 69.8 s of it at nodes of 256 limbs | 71.5 | 0.52 |
| main thread's adds at nodes of 256 limbs and up | 38 | 0.28 |
| everything below (bottom kernel up to 16 limbs, and the main thread's share at 32–128 limbs: hand-offs and adds, no timers there) | 175 | 1.27 |

**Two floors on the i8ge.48xlarge.**

- *Chain.* If the main thread did nothing but the leaf, it would still run the bottom kernel (0.37–0.50 ns/step
  measured by `lowlevel/`), one small late-correction product per block and one hand-off per block (§4): about
  0.6–0.75 ns/step, 0.8–1.0 day. That needs the whole in-RAM core rebuilt as the pipeline of §4 with deferred
  adds above it.
- *Disk.* 254 TB of product output at 13.5–17 disk bytes per byte is 3.4–4.3 PB. Sixteen drives move 50 GB/s
  mixed, so 0.8–1.0 day at full drive use; the engine reaches 55% of that today (1.8 days). Moving depths 8–9
  into RAM with a leaner multiply would cut a quarter.

Both floors sit at about one day, and a run is the larger of the two plus overheads. Under one day would need
both rebuilt and both at their floors at once. An x86 box (i7ie.48xlarge, 3.2 GHz, $3.07/h spot in one zone) has a
faster leaf and a slower hand-off (`lowlevel/`) and the same drives, so the disk floor stays.

**More machines** would lift the disk floor (helper boxes doing the out-of-core products, or lending their drives
over the 300 Gbit/s network). The account's spot quota is 192 vCPUs, exactly one box (on-demand: 16) [M, Service
Quotas, 2026-11-11], so it needs a quota increase first, then a distributed layer that does not exist, on top of
the chain rebuild.

**What is reachable.**

- Small: give the 256-limb products two workers (split q in two; at these sizes that halves the latency for
  little extra work). It removes most of the 0.5 ns/step wait: about 1.6–1.7 ns/step, a run of about 2.5 days.
  One engine change and one big-box session to measure.
- Large: the pipeline bottom, deferred adds and thread teams above, plus I/O work on the multiply: perhaps
  1.2–1.5 days on one box. Many changes to tested code and several big-box sessions.

**Time to the answer.** Building and validating a faster engine only pays if it takes less time than it saves.
The present engine answers about 3.3 days after it starts; the large rebuild would have to be finished and
validated in under two days to tie.

## Files

- `cert_check.py`: the certificate at small sizes, with fault injection. `python3 cert_check.py [seed]`.
- `cert_leaf_bench.c`: checker cost per leaf. `gcc -O2 -march=native -o cert_leaf_bench cert_leaf_bench.c`.
- `identities_check.py`: numeric checks of the identities in §2. `python3 identities_check.py`.
- `rocq/Certificate.v`: the machine-checked theorems of §6. `coqc Certificate.v`.
- `cert/`: the checker library, its tests, the engine patch and the engine test script (§7). `make test`;
  `./test_engine.sh ENGINE_BUILD_DIR`.
- `LOG.md`: dated notes, commands and outputs.
