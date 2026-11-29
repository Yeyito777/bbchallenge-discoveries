# OPT → ENGINE: what to build, best first

2026-11-08. Details and evidence are in `REPORT.md` (section numbers below). [M] measured, [C] counted, [E] model.

1. **Threads per product at the mid depths (A-nodes of 512–8192 limbs).** Products of one depth run one at a time
   (each has to start with its node and finish by its end), so a depth with one worker costs N x tau_d however many
   cores there are. tau_d is 2.2–3.6 ns/step there [M whale, ±30%], which means 3.5–4.7 days even with cached
   transforms. Split each product's NTT by prime: s threads each do one prime's forward, pointwise and inverse,
   then a CRT/carry pass is split by coefficient range. That is 2 barriers per product, and products take
   0.1–2 ms. Target s_d = ⌈tau_d / c_chain⌉ ≈ 4 (8 at 16K–64K limbs). Model: in-RAM ~0.9–1.0 day on ~190
   threads, compute-bound [E, `sched_model.py`]. Don't split q into pieces; each piece pays for all of 3^K.
   (§1.1–1.3)

2. **Overlap the out-of-core depths with the in-RAM run.** Each disk product has a window of K_d chain steps:
   ~8 h at depth 2 against ~1.5 h of I/O, and ~15 min at depth 7 against ~4 min. So run them concurrently on the
   same depth-first schedule: wall = max(compute, disk), not the sum. By the ledger's figures, ~2.7 → ~1.7 days.
   Budget ~128–256 GB of RAM for the FFT buffers. That may push depth 8 to disk (+40 TB of product output). (§8)

3. **Deferred normalization: drop the big adds from the critical path.**
   A(a + b, K) = 3^K (hi a + hi b) + c·3^K + B(lo a + lo b − c·2^(64K), K), where c is the carry out of the low
   K limbs. Start the next product on hi(P) + hi(s) unnormalized: give the NTT one guard bit per coefficient and
   fuse the add into its input pass. Add c·3^K once the chain has consumed the low K limbs, which happens before
   the node ends. The chain normalizes only the limbs it consumes (one per 64-step leaf). This targets the
   cross-chiplet adds v2 reports on its critical path. Not prototyped; it needs your NTT, because FLINT mpn needs
   normalized inputs. (§1.4)

4. **Cache T(3^K) on disk for the out-of-core products, and fuse the pointwise product into the row pass.**
   I/O per product goes from ≈ 16.4x to ≈ 13.5x the output bytes: −18%, ~2.8 → ~2.3 PB over the 172 TB of
   out-of-core product output (with truncation). (§8)

5. **3-way splits where products have spare threads** (the FFT-size depths with many threads per product, and
   the out-of-core depths): fractions 0.283/0.331/0.386. Measured −9.0% instructions and −9.2% multiply cycles
   at 2^28, bit-exact (`kary.c`) [M]. The model predicts −9.2%. Out of core: −9% of the disk work. Round child sizes
   so each level uses ≤ 3 distinct powers. Not at the binding mid depths: ternary raises per-depth load 1.4x.
   (§4)

6. **One cached transform per level serves both product lengths**: the length-L/2 transform is the even-indexed
   half of the length-L one (for power-of-two or smooth lengths where L/2 divides). That halves the cache for
   PREK. (§2)

7. **Chain.** Pass kernel inline up to ~4 limbs: c_chain ≈ 0.7 ns/step [M inputs]. Offload depths from 8–16 limbs
   only if the handoff stays under ~200 ns, i.e. the worker sits in the chain thread's core complex (whale
   measured 70 ns within a complex, 210 ns across). In the leaf, keep only lookup → add → mask on the dependent
   path and compute the 3^b multiply a round ahead. 12–13-bit tables in L1 beat 16-bit tables in L2. The chain
   wants the fastest single core: an x86 box (i7ie) gives ~1.3–1.5x more chain headroom than Graviton4. (§1.5)

## Don't build

- FFT trading (k-ary nodes, MACs in the frequency domain): ≤ 1.4x fewer flops, and only at nodes ≥ 2^32 bits,
  which live out of cache, where it moves 2.1–3x more bytes. (§5)
- Keeping numbers in the transform domain across steps: the split at bit K needs coefficients. At most ~5% from
  merging the two right-spine inverses. (§2)
- Top-split tuning (< 2% on the out-of-core work), split ratios other than 0.5 in binary (−0.4%), arity ≥ 4,
  base-3, RNS or lazy 3^a·2^b·y forms, speculation. (§4, §6, §7)
