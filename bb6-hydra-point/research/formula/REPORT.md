# Lane FORMULA: is there a closed form or structure that gives the bit?

Target: `e_m = H^m(10) mod 2`, `H(n) = floor(3n/2)`, `m = 114,817,814,715,809`. Known: `x_n = H^n(10) =
ceil(c (3/2)^n)` with `c = 10 − Σ e_i 2^i/3^(i+1) = 9.50831550984170660144…`. Details, exact commands and every raw
output are in `LOG.md`. All numbers were measured on whale unless marked otherwise.

## Leads, ranked

There is no real lead. What came closest:

1. **A closed form for c would be worth at most about 1.7×, so hunting for one is not worth much.** Any route
   through c still has to compute `bit m of floor(c·3^m)`: c to 0.585m bits, 3^m, and one full-size product. Measured
   at N = 2^28: if c were a quadratic irrational, that route takes 10.6 s, against 17.6 s for the whole Hydra
   recursion. If c were π- or log-like, it would be slower than Hydra (π to the same precision in MPFR takes 190 s).
   This is the strongest new finding of the lane. Only a method that gets e_m without all the bits of c could give a
   big speedup.
2. **A proved structural constraint** (new as far as I know, elementary): if e_r … e_(r+L−1) has period p, then
   `L < log₂x_r + p log₂3 ≈ 0.585r + 1.585p + 3.25`. So no tail of e begins with a square longer than a bound set by
   its position, and no tail of e is Sturmian. It is true, checked numerically, and useless for e_m, because the
   bound becomes weak far from the start of each tail.
3. **One statistical anomaly, now resolved as noise.** On e_0..e_(2^30−1) the number of distinct 30-bit words was
   2.5σ below 16 random controls. On fresh data (bits 2^30..2^31) it was 1.6σ above.
4. **A possible proof direction, theoretical only.** The series Σ e_n (2/3)^n equals 30 in Q₂ and 3(10 − c) in R. A
   2-adic version of the Mahler-method/subspace transcendence theorems might turn "e is automatic" into a
   contradiction. Stephan (2026) proved the weaker "automatic ⇒ K transcendental" for the ceiling orbit. Even a
   proof would not compute anything.

## What was tried

| Attempt | Computation | Result | Verdict |
|---|---|---|---|
| High-precision data | `hydra_par` (halving recursion that records every parity), checked against direct iteration and `naive/` | e to 2^31 terms; c to 9,813,978 bits (2.95M digits), cross-checked by an independent run | data in this folder (regenerate: LOG.md) |
| OEIS, web, ISC | sequence, c digits, 10−c, c(5), parities | orbit = A381677 (root 5, no constant); nothing for c or e; ISC offline | nothing known |
| Integer relations (PARI lindep, 2,000 vs 4,000 digits) | c against π, e, log 2, log 3, log₂3, ζ(3), ζ(5), Catalan, γ, Γ(1/3), Γ(1/4), surds, products; log c multiplicatively; K(3) (Josephus); the constants of 13 other orbits; neighbours | no relation; heights scale with the precision | dead end |
| Algebraic (algdep) | degrees 2–32 | not algebraic of degree ≤ 32 with height < ~10^98 (degree 2: < 10^534) | dead end |
| Mahler/automatic/Sturmian values at 2/3 | Thue–Morse, Rudin–Shapiro, period-doubling, lacunary, Sturmian series | no relation (one artifact explained: the log₂3 Sturmian series is nearly rational because of the partial quotient 23) | dead end |
| Continued fraction of c | 291,373 partial quotients | Gauss–Kuzmin, Khinchin 2.6818, Lochs 1.0296: typical | dead end |
| Balance, runs, random walk | 2^30 terms | like random | none |
| Linear complexity (Berlekamp–Massey, GF(2)) | 2^20 terms | L = n/2 exactly, profile deviation ≤ 9 (control the same) | no LFSR |
| Subword complexity | k ≤ 32 on 2^30 terms, 16 random controls | all words to k = 25; random-like beyond (see lead 3) | not morphic or low-complexity |
| Automaticity / regularity (b-kernels) | b = 2, 3, 5, 6 | all kernel elements distinct, full GF(2) rank (≥ 4,095 for b = 2) | not automatic or regular in any usable sense |
| Correlations | Beatty (log₂3, log₂1.5, golden), digits of log₂3 and π, floor((3/2)^n) mod 2, Thue–Morse family, orbits of 2, 8, 11, 20 (= 3·10) | all \|z\| < 3.6; the one 3.5 vanished on fresh data | none |
| Arithmetic-progression bias, spectrum, leading-digit phase | n mod q (≈530 moduli), Welch periodogram, 64 phase bins | flat | none |
| Compression | xz, zstd, bzip2, gzip, brotli | ≥ 100% of input | incompressible |
| Orbit identities | G = τ⁻¹Hτ, H(a+b), H(3x), negatives | every relation between orbits introduces a new orbit of the same kind; only 0 and 1 have parities in closed form | no help |
| 2-adic side (10 = Σ e_i 2^i/3^(i+1) in Z₂) | written as base-2/3 digit extraction | being small does not help: e_k depends on every bit of 10 mod 2^(k+1) (math/), and the digits of 10, 30 = 3·10, 20 = 2·10 are mutually uncorrelated | no help |
| Machine side | `check/rules_check.py` rerun; equivalent forms | e_m = [x_(m−1) mod 4 ∈ {1,2}] = x_(m+1) mod 3; every round asks the same orbit at a new index | no easier quantity |
| Cost ceiling of any c-formula | `ceiling_bench.c` | see lead 1 | a formula would be worth < 2× |

## Why I believe it cannot be done with what is known

- **Through c:** c is fixed, but e_m depends on all of its first 0.585m bits, mixed by a multiplication by 3^m, a
  power that does not match the base. So any c-route costs at least one full-size multiplication. The Hydra recursion
  already costs about as much as computing a classical constant (O(M(n) log n)), so a closed form, even one in
  familiar constants, would buy at most the log factor (measured: ≤ 1.7× at 2^28, and only if c were algebraic). The
  measurements say c is none of the things tested: not low-degree algebraic, not a small combination of classical
  constants or of other orbit constants, and a typical real number in its continued fraction. Even its irrationality
  is open, as it is for the Josephus constant K(3) (asked by Wang and Washburn; open since 1977 per Stephan 2026).
- **Without c:** a sublinear way to e_m would mean e_m follows from the ~47 bits of m by a fast rule. Every class of
  sequence with a known fast n-th-term method fails a test here: eventually periodic (proved impossible, math/),
  linear recurrent over GF(2) (BM: complexity n/2), automatic or regular in bases 2, 3, 5, 6 (kernels full rank),
  P-recursive (Stephan 2026, for the ceiling orbit; lit/), Sturmian or Beatty (proved impossible for every tail here;
  correlations nil), morphic with low complexity (full subword complexity), and anything a general compressor sees.
  Statistically, e is indistinguishable from fair coin flips across every test run on 2^30–2^31 terms.
- **What cannot be shown:** that no fast algorithm exists. That is a circuit lower bound for an explicit function,
  beyond current techniques (as math/ says). The evidence is the strongest available of its kind, and it all points
  one way: the bit has to be computed.

## Files

Scripts: `hydra_par.c`, `make_c.py`, `relations.py`, `relations2.py`, `algdep.py`, `contfrac.py`, `seqtests.c`,
`subword.c`, `serial.c`, `repdist.c`, `kernel.py`, `corr.py`, `spectral.py`, `repbound.py`, `ceiling_bench.c`.
Outputs: `*_out.txt`, `seqtests_*.txt`, `repdist_*.txt`. Kept in git: `c_10k_digits.txt`,
`parity_first_65536_hex.txt`. Regenerable and kept out of git: `par_2e24.bits`, `par_2e30.bits`, `par_2e31.bits`,
`x_2e24.raw`, `c_dec.txt`, `c_fixed.hex`, `venv/` (commands in `LOG.md`).
