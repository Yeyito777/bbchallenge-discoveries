# Lane OPT: algorithm-level savings

2026-11-08. N = m = 114,817,814,715,809 steps. "Depth" = level of the recursion; "A-node of K" = a node doing K
steps (K in limbs of 64 steps unless said otherwise); tau_d = single-thread ns per step of all products at depth d.
Labels: **[M]** measured (machine, size), **[C]** counted exactly by a script, **[E]** extrapolated (model stated).
Whale (Ryzen 5 3600XT) was under heavy load during every measurement here (load average 38–65 on 12 threads), so
whale timings carry roughly ±30%; instruction counts do not.

## Short answer

No asymptotic gain and no constant factor on the total work beyond about 1.5x (cached transforms, already in engine
v2) times 1.1x (3-way splits). The large gains are in **scheduling**, and they are real:

| # | Idea | Gain | Status |
|---|---|---|---|
| 1 | Give each mid depth (A-nodes of 512–8192 limbs) 4–8 threads per product | in-RAM wall ~3.5–4.7 → ~0.9–1.0 day (~3.5x) | [E] model on [M] inputs, §1 |
| 2 | Run the out-of-core products of the top depths inside their windows, concurrently with the in-RAM work | total wall ~2.7 → ~1.7 days (the ledger's own figures added, not overlapped) | [E] §8 |
| 3 | Deferred normalization: the chain normalizes only the limbs it consumes; products take unnormalized sums plus a late carry fix | removes the big adds from the critical path | argument only, §1.4 |
| 4 | Cache T(3^K) on disk for out-of-core products; fuse the pointwise product into the row pass | −18% disk bytes per out-of-core product | [C] §8 |
| 5 | 3-way splits (fractions 0.283/0.331/0.386) | −9% multiply instructions and cycles | [M] bit-exact, whale 2^26 and 2^28 |
| 6 | Cached transforms of 3^k, both products of a node from one cached transform | ~1.3–1.5x on FFT-size products | standard; engine v2 has it |
| 7 | Truncation at the top | −12% of the out-of-core work, ~1.5% overall | [C] engine's sim |
| — | FFT trading (van der Hoeven k-ary nodes) | ≤1.4x fewer flops at nodes ≥ 2^32 bits, but 2.1–3x more memory/disk traffic | [C] ruled out, §5 |
| — | Staying in the transform domain across steps | none beyond ~5% (merge right-spine inverses) | argument, §2 |
| — | Other split ratios, top-split tuning, k = 4+ | < 1% (ratio), < 2% (top), worse (k ≥ 4) | [C] §4 |
| — | Base 3, RNS, lazy 3^a·2^b·y forms, speculation, parity-first | none | argument, §6–7 |

Projected best on one box (whale-class cores, ~192 threads, 1.5 TB RAM, 120 TB NVMe): about **1.3–1.7 days**,
with compute, disk and chain all within a factor of ~1.5 of each other [E]. Below that the run needs more boxes,
and the floor is the chain at ~0.5–0.7 ns/step, about 16–22 hours [E].

## 1. Where the time goes at full size

### 1.1 The per-depth stream bound

**Claim.** Let P_v = 3^(K_v) q_v be the product of A-node v. P_v cannot start before v starts, because q_v is the
high part of v's input, which is the full output of the node before v. It must be finished when v ends, because the
next node's input is P_v + B(r_v) (its low limbs feed the chain, its high limbs the next product). A-nodes at one
depth cover disjoint step intervals, so the products of a depth run one at a time. Hence

    wall time  >=  max over depths d of  N * tau_d / s_d,

where s_d is the speedup one product at depth d gets from parallelism. The core count does not enter. The only
ways around it are a faster single product (s_d, cheaper multiply) or less work per depth.

The chain gives the other bound: wall >= N * c_chain, with c_chain = leaf cost + the tau of every depth done inline.

### 1.2 Per-depth costs [M, whale, FLINT 3.4, one thread, `bench_tau.c`]

tau(K) = [M(K x 1.585K) + M(1.585K x 1.585K)] / (128K) ns/step (the two products of a B-node with children of K
limbs). Two runs; the second (load 65) is in `bench_tau_whale.txt`:

| K limbs | 1 | 2 | 4 | 8 | 16 | 32 | 64 | 128 | 256 | 512 | 1024 | 2048 | 4096 | 8192 | 16384 | 65536 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| tau ns/step | 0.48–0.57 | 0.26–0.29 | 0.18–0.20 | 0.20–0.23 | 0.38–0.45 | 0.53–0.65 | 0.93–1.0 | 1.4–1.5 | 1.8–2.0 | 2.5 | 2.1–2.2 | 2.2–3.1 | 2.3–3.5 | 2.3–3.6 | 3.8–5.8 | 4.2–4.7 |
| 2nd product, us | 0.03 | 0.04 | 0.05 | 0.13 | 0.4 | 1.2–1.5 | 4.7 | 13–15 | 36–38 | 89–91 | 137–146 | 300–550 | 670–935 | 1335–1717 | 2600–3300 | 12000–13500 |

Inline pass kernel (LOWLEVEL's `ll_A`, H^(64C) of a C-limb input by C passes of 3^64, per step): 0.88–0.92 (C=1),
0.76–0.78 (C=2), 0.68–0.77 (C=4), 0.87–0.91 (C=8), 1.07–1.30 (C=16), 2.1 (C=32) ns/step.

Thread handoff round trip between spinning threads [M, `handoff.c`, whale]: 70 ns minimum within a core complex,
210 ns across the two complexes, 30 ns between SMT siblings; means of 100–1,600 ns on the loaded machine.

### 1.3 Schedule model [E, `sched_model.py`]

Inline pass kernel for the bottom chunk, every larger depth offloaded, s_d threads per product at 0.8 efficiency
per extra thread, cached transforms modelled as x0.75 on products of 512 limbs and up, tau above 2^16 limbs rising
from 3.3 to 5.0 ns at 2^39 limbs (HW's per-output-limb extrapolation):

| Plan | chain | worst depth | ns/step | threads | in-RAM days |
|---|---|---|---|---|---|
| inline ≤ 16 limbs, 1 thread per depth (≈ v1) | 1.07 | 3.52 | 3.52 | 151 | 4.7 |
| pass kernel C=4, 1 thread/depth | 0.68 | 3.52 | 3.52 | 230 | 4.7 |
| C=4, cached transforms, 1 thread/depth (≈ v2) | 0.68 | 2.64 | 2.64 | 176 | 3.5 |
| C=4, cached transforms, ≤ 4 threads/depth | 0.68 | 0.78 | 0.78 | 194 | 1.03 |
| C=4, cached transforms, ≤ 8 threads/depth | 0.68 | 0.65 | 0.68 | 196 | 0.90 |

Total single-thread work: 127 ns/step = 4,060 whale core-hours; 3,094 with cached transforms. At ~190 threads this
is ~0.9 day of compute, so the last row is compute-bound and the chain is no longer the limit. Engine v2 measured
3.1–3.9 ns/step (m7a, 128 cores), consistent with the 1-thread-per-depth rows.

How to get s_d = 4–8 on products of 0.1–2 ms: a multi-prime NTT is s independent transforms (one per prime) plus
a CRT/carry pass that splits by coefficient range. That is 2 barriers per product, against product times 100x
longer than a handoff. Splitting q into pieces costs more total work (each piece pays for the whole of 3^K) and is
the worse choice.

### 1.4 Deferred normalization (removes the big adds from the critical path)

Engine v2 reports cross-chiplet adds on its critical path. For a, b >= 0, with lo = mod 2^(64K), hi = div 2^(64K)
and c = [lo(a) + lo(b) >= 2^(64K)]:

    A(a + b, K) = 3^(64K) * (hi(a) + hi(b)) + c * 3^(64K) + B(lo(a) + lo(b) - c*2^(64K), K).

So the next product can start on hi(P) + hi(s) unnormalized: an NTT accepts coefficients one bit wider than the
base (one guard bit), so the add can be fused into the transform's input pass and never materialized. The carry fix
c * 3^(64K) is a known constant added when c is known. That is before the node ends, because the chain has consumed
all K low limbs by then. Recursively, the chain only ever normalizes the limbs it consumes: one limb per 64-step
leaf, plus a carry. Correctness is the identity above, applied at each split. Not prototyped; it needs ENGINE's
own NTT (`fftp/`), because FLINT's mpn interface requires normalized inputs.

### 1.5 The chain

c_chain ≈ 0.7 ns/step with the pass kernel up to 4 limbs inline [M, inputs]. The leaf's only dependent chain is
"table lookup → add → mask": the next index is ((bits [b,2b) of t) * 3^b + T[t mod 2^b]) mod 2^b, and the
multiply only needs bits that are known one round earlier, so it can be scheduled ahead. With a 12–13-bit table in
L1 that is ~6 cycles per 12 steps, about 0.15 ns/step at 4 GHz [E]. A 16-bit table (256 KB, L2) is slower per step
than a 12-bit one. Offloading depths from 8–16 limbs (product 0.15–0.5 us, window 0.35–0.7 us at 0.7 ns/step)
needs handoffs under ~200 ns: possible within a core complex, not across sockets or chiplets. Floor: about
0.4–0.5 ns/step ≈ 13–16 h [E].

**Box choice follows.** The chain wants the fastest single core. Per core, Graviton4 (2.8 GHz) is roughly 1.5x
slower than whale or Genoa on this latency-bound chain [E, clock ratio]. An x86 box with high clocks (i7ie, Emerald
Rapids) gives the chain ~1.3–1.5x more headroom than i8ge at the same NVMe size.

## 2. Transform reuse, and staying in the transform domain

- **Reuse of T(3^K)** [C]: a product costs 2 forward transforms + 1 inverse; with 3^K's transform cached it costs
  1 + 1. That is a 1.5x upper bound on transform work, ~1.3x after pointwise/CRT overhead and the cheaper forward
  of the half-filled q. One cached transform serves both product lengths of a node: for a power-of-two (or smooth)
  length L, the length-L/2 transform of 3^K mod (z^(L/2) − 1) is the even-indexed half of the length-L transform,
  and a cyclic product of length L/2 is exact whenever the true product fits.
- **Staying in the transform domain: no.** Each node must split its output at bit K (low part to the chain, high
  part to the next product). Selecting coefficients is not a pointwise operation, and getting the low coefficients
  needs an inverse transform. A pruned inverse that outputs only the first third of the coefficients saves ~1 stage
  of log L; then re-injecting the high part needs a forward transform again. Net ≥ the plain 2 transforms per
  product. The one real merge: products that end at the same step (the right spine of a node: the A-node's own
  product and its last child's) can be summed in the frequency domain and inverted once. The longer length inflates
  the smaller product's forward, so only the top two merge profitably: ~5% of transform work, not worth the
  complexity.

## 3. How much of each product is needed (short, truncated and middle products)

- Away from the right spine of the whole run: **all of it**. The low part of out = P2 + B(r2) feeds the chain, and
  the high part feeds the next product whole (3^K is odd, so every bit of q matters).
- On the right spine (only x_N mod 2 is needed): the engine's sim with 64-bit truncation [C] gives the needed
  fraction of product output per depth: d2 29%, d3 76%, d4 90%, d5 96%, d6 98%, d7 99%, deeper ~100%. Out-of-core
  depths: 195 → 172 TB (−12%); overall 1,609 → 1,585 TB (−1.5%).
- FFT short products: a low product mod 2^w of two w-bit numbers costs a full w x w product. Mulders' short
  product helps only in the Karatsuba range (~0.8x there), i.e. at depths that are not binding. No middle product
  appears anywhere: no product in the recursion has an unneeded low part.

## 4. Shape of the recursion

**Cost model [C, `split_opt.py`].** A node of K steps split into children f_1 K, ..., f_k K: child i's product has
K(1 + 0.585 F_i) output bits (F_i = prefix sum). With product cost ∝ output size (FFT range), the total per step
per binary level is (k + 0.585 Σ F_i) / H(f), H = entropy in bits.

| arity | equal fractions | best fractions | best |
|---|---|---|---|
| 2 | 2.877 | 2.867 (0.465/0.535) | −0.4% |
| 3 | 2.631 | 2.612 (0.283/0.331/0.386) | −9.2% vs binary |
| 4 | 2.731 | 2.704 | −6.0% |
| 5 | 2.909 | 2.874 | 0% |

**Measured [M, `kary.c`, bit-exact against `engine/bin/hydra_ref` on 11 sizes from 1 to 25,000,001 steps].**
Instructions and cycles in multiplies above 64 limbs, user-mode perf counters, with the cost of building the extra
powers of 3 subtracted:

| run | multiply Ginstr | multiply Gcycles | total Ginstr minus powers |
|---|---|---|---|
| 2^26 binary | 11.93 | 8.2–8.4 | 13.34 |
| 2^26 ternary from 4 limbs | 11.05 (−7.4%) | 7.97–8.1 | 12.28 (−7.9%) |
| 2^28 binary | 58.96 | 42.54 | 64.62 |
| 2^28 ternary, equal fractions | 56.15 (−4.8%) | 38.62 | 60.97 (−5.6%) |
| 2^28 ternary from 4 limbs | 53.83 (−8.7%) | 38.64 (−9.2%) | 58.81 (−9.0%) |
| 2^28 ternary from 512 limbs | 53.58 (−9.1%) | 38.61 (−9.2%) | 59.04 (−8.6%) |

The model's −9.2% holds at 2^28. Caveats: ternary nodes need several powers 3^(f K) per level (the prototype
rebuilt hundreds of them; round the child sizes so that each level uses ≤ 3 distinct ones). A child's product now
has a window of ~0.33K steps instead of 0.5K at 1.4x the product per window, so ternary raises the per-depth load
of §1.1 by 1.4x. Use it where products have threads to spare (FFT-size depths with many threads, and the
out-of-core depths), not at the binding mid depths.

- **Top-level split sweep** [C, `topsweep.py`, engine's sim with per-depth top fractions, 64-bit truncation]:
  out-of-core product output 168–183 TB across top splits 0.4–0.631 (default 0.5: 171.7 TB). Gain < 2%. Nothing.
- **Unbalanced binary split** α: −0.4% at 0.465; it also does not lower the maximum product/window ratio (the A1
  and A2 ratios move in opposite directions). Nothing.
- **Best leaf**: see §1.5 and LOWLEVEL. The pass kernel beats the D&C below ~8–16 limbs because both do about
  L/2000 limb-multiplies per step on an L-bit chunk (schoolbook D&C and passes have the same count), and the passes
  have no call overhead.

## 5. FFT trading (van der Hoeven 2010/2016; LIT's lead) — ruled out [C, `ft_model.py`]

Node of K = kL steps; child j's input is bits [jL, (j+1)L) of Z_j = 3^(jL) y − Σ_(i<j) 2^(iL) 3^((j−1−i)L) P_i
(LIT checked the identity). Exact enumeration of the block pairs, for the best variant I found:
- Transforms are of length 2L (products of L-bit blocks). Each y block and each of the 2 blocks of every P_i is
  transformed once: 3k forwards.
- Child j's window comes from coefficient blocks j−1 and j of Z_j. Both come out of one inverse (half-shift
  combine), and the newest term P_(j−1) enters with 3^0, as an integer add on the chain, so it costs no MAC.
- Carries: Z_j ≡ 0 mod 2^(jL) makes the incoming carry an exact integer. A float estimate of the top bits of block
  j−2 resolves it, so no lower blocks need to be computed (LIT's guard digits; correct).
- The node also outputs S_K (its own block sum, 1.585k blocks) for the parent.
- Per node: 3k forwards, (k−1) + ⌈1.585k⌉ inverses, and MACs 47 (k=4), 237 (k=8), 573 (k=12), 1,057 (k=16).

Per step per binary level, relative to the binary D&C with cached powers (lower is better):

| node K | ternary D&C | FT k=4 | FT k=8 | FT k=12 | FT k=16 |
|---|---|---|---|---|---|
| 2^16 bits, flops | 0.90 | 1.10 | 1.04 | 1.15 | 1.29 |
| 2^24 bits, flops | 0.91 | 1.04 | 0.87 | 0.90 | 0.96 |
| 2^32 bits, flops | 0.91 | 1.02 | 0.81 | 0.80 | 0.82 |
| 2^40 bits, flops | 0.91 | 1.00 | 0.77 | 0.74 | 0.75 |
| 2^44 bits, flops | 0.91 | 1.00 | 0.75 | 0.72 | 0.72 |
| any size, memory or disk passes | 0.91 | 1.76 | 2.09 | 2.54 | 2.98 |

Flops: butterfly = MAC. Passes: transform = 2 read+write passes, MAC = 2 input reads with the accumulator tiled in
cache, D&C pointwise fused into a pass.

**Verdict.** FT's flop advantage (up to 1.4x over binary, 1.26x over ternary) appears only at nodes of 2^32 bits and
up. Those nodes live out of cache, in RAM or on disk, and there every MAC streams a distinct precomputed slice of a
power of 3: about 4.6 k² slices per node, against about 9 passes per product for the D&C. FT then moves 2.1–3x more
bytes. With one read per distinct slice (fused per window), FT k=8 is still 1.5x worse in bytes. At in-cache sizes
(≤ 2^24 bits) it gains ≤ 1.15x over binary and nothing over ternary. Critical path: unchanged (every term except
the newest can be accumulated during the previous child). The MACs are embarrassingly parallel, a small plus at mid
depths that prime-split NTTs already give the D&C. No prototype, because the model shows < 1.2x wherever it could
apply. LIT's 1.0–1.2x for the disk-bound case assumed fewer passes per MAC than the slices need.

## 6. Representation

- **Base 3 / mixed 2^a 3^b / lazy 3^a·2^b·y.** Keeping x = (3^E Q + T)/2^D lazily is exactly the S-form
  x_t = (3^t x_0 − S_t)/2^t with S_t the mixed-radix block sum. Every split needs the low bits of 3^E Q, which is
  a fresh low product each time. Over the whole run that is the same product tree, at +8% (schoolbook) to +17%
  (FFT) more product volume than the D&C [C, per-node areas 1.10K² vs 1.02K²; outputs 3.375 vs 2.875 per node].
  Pure base 3 makes ×3^K free but makes mod 2^K and ⌊/2^K⌋ (done at every node) a radix conversion each.
- **RNS** (residues mod many primes). ×3^K and + become pointwise and cheap, but every node splits at bit K, which
  is a base extension or reconstruction per node. That is the transform-domain problem of §2 again, and an NTT is
  already the useful form of RNS.
- **Elsenhans 2025's "Collatz polynomials"** (affine maps aX+b over 2^c, composed by binary splitting, 8-bit
  table leaf, outer steps of half the bit length) are the S-form of our recursion. Nothing extra to borrow.

## 7. Parallelism restructurings that do not work

- **Speculation** on a child's input: 2^K candidates; there is no linearity in the input of H^K (only in the part
  above bit K).
- **Parity-vector-first** (chain computes only parities with low products, high parts rebuilt in parallel from
  the parities): the chain needs every node's first-half S fully (0.79K < K bits) at its midpoint. So the
  "reconstruction" is on the chain, and this is the D&C again (§6).
- **Making products start earlier by linearity**: P_v = (3^(2K) q_u + 3^K (s_u − r_v)) / 2^K lets part of P_v start
  with the previous node, but the dependent part 3^K (s_u − r_v) is as large as P_v. Net extra work, no shorter
  stream.
- **Bit-range blocks with carries** (burn-hydra): the work is quadratic (HW).
- **Low-first (progressive) products** would let consecutive products at one depth overlap. That works for
  schoolbook and Karatsuba, which are not the binding sizes; an FFT cannot produce its low half cheaply.
- **Parallel prefix over chunks**: every chunk applies the same map H^C; composing maps gives nothing without a
  compact representation of H^C, which would be a 2^C-entry table.

## 8. Disk traffic

- **Which depths touch disk.** Products above ~200 GB of output: depths 2–7, 172 TB of product output with
  truncation [C]. Depth 8 (89 GB operands) fits in 1.5 TB with a cached transform and the live data (~1 TB).
- **Bytes per out-of-core product** [C, 2-pass four-step FFT; T = transform size ≈ 2.4x output bytes]:
  - Plain: forward a (read a, write T), forward b (read b, write T), fused pass (read 2T, write T), last inverse
    pass (read T, write out). Total ≈ a + b + out + 6T ≈ 16.4x output bytes.
  - With T(3^K) cached on disk and the pointwise product fused into the row pass: a + out + 5T ≈ 13.5x output
    bytes, **−18%**. Across 172 TB of output that is ~2.8 PB → ~2.3 PB.
  - Ternary at the top: the out-of-core size range spans ~log3 instead of log2 levels, at 4.14 vs 2.88 per level:
    −9%.
- **Order of evaluation: overlap, don't add.** An out-of-core product at depth d has a window of K_d chain steps:
  depth 2 ≈ N/4 steps ≈ 8 h at 1 ns/step, against ~1.5 h of I/O for its product (~110 TB at 20 GB/s); depth 7
  ≈ 15 min against ~4 min. Every disk product fits inside its window. So the disk part runs concurrently with the
  in-RAM part (on the same depth-first schedule), and wall ≈ max(compute, disk), not the sum. The price is RAM: the
  out-of-core FFT buffers (~128–256 GB) come out of the in-RAM budget, which may push depth 8 to disk (+40 TB of
  product output). By the ledger's figures (in-RAM ~1 day, disk ~1.7 days) this is 2.7 → ~1.7 days, and ~1.3 days
  after the −18% and −9% cuts. Disk and compute then overlap; check the disk's busy fraction: total disk time must
  stay under the wall time.
- **Peak disk footprint**: depth-first order keeps one node per depth live. That is about 2–3x the top node's
  data (inputs, pending product, transforms): 20–40 TB, well inside 120 TB.

## 9. Literature checked for constant factors

- Bernstein's scaled remainder trees and Brent–Zimmermann's FastIntegerOutput gain by replacing divisions with
  (middle) products. The halving identity has no divisions, so there is nothing to remove (agrees with LIT).
- van der Hoeven's relaxed multiplication and FFT trading: our recursion is the semi-relaxed D&C with a known
  factor (the powers of 3). The faster relaxed algorithms need many equal-size block products summing into one
  output. Ours has one product per node, of geometric sizes, so §5 applies.
- Elsenhans 2025 (§6), same recursion. y-cruncher's "up to ~30%" from precomputed forward transforms of the powers
  matches §2.

## Files

- `kary.c`: k-ary prototype (binary/ternary, limb-aligned, FLINT), perf counters; `bench_kary_28.txt`.
- `bench_tau.c` + `bench_tau_whale.txt`: per-depth product costs and pass-kernel costs. `handoff.c` +
  `handoff_whale.txt`: spinning-thread handoff latency.
- `sched_model.py`: wall-clock model (§1.3). `split_opt.py`: arity/fraction optimizer (§4). `ft_model.py`: FFT
  trading counts (§5). `topsweep.py` + `topsim.py` (engine's `model/sim.py` with per-depth top fractions, made by
  the sed in LOG.md): top-split sweep.
- Build: see LOG.md (FLINT from `../engine/deps`).
