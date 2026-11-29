# formula/ log

Lane FORMULA: look for a closed form, formula, structure or digit-extraction method for
`c = lim H^n(10) (2/3)^n = 9.50831550984170660144…`, for the orbit `x_n = H^n(10)`, or for the parity sequence
`e_n = x_n mod 2`, that would give `e_m` (m = 114,817,814,715,809) or a big speedup.

Machine for everything below: whale (shared, `nice -n 19`, one thread per job unless noted). Paths are relative to
`formula/`. All numbers are measured unless marked otherwise.

## Regenerating the data (kept out of git)

```
gcc -O2 -march=native -o hydra_par hydra_par.c -lgmp
./hydra_par 1073741824 10 par_2e30.bits             # e_0..e_(2^30-1), 128 MB, 96 s
./hydra_par 16777216 10 par_2e24.bits x_2e24.raw    # 2^24 parities + x_(2^24) (mpz_out_raw), 1 s
python3 make_c.py 16777216 x_2e24.raw               # c_dec.txt (2,954,296 digits), c_fixed.hex (9,813,978 bits)
for r in 2 8 11 20; do ./hydra_par 16777216 $r orb_$r.bits; done   # other orbits, for corr.py
./hydra_par 67108864 8 orb8_26.bits                 # for spectral.py
python3 -m venv venv && venv/bin/pip install cypari2 mpmath numpy   # PARI/GP 2.17 via cypari2
```

Bit `t` of a `.bits` file (LSB-first within each byte) is `e_t`. Small excerpts that are kept in git:
`c_10k_digits.txt` (first 10,000 digits of c) and `parity_first_65536_hex.txt`.

## 2026-11-08

### Data

- `hydra_par.c`: the halving recursion of `naive/hydra_naive.c` with the base case recording each parity in time
  order. Checked: equal to direct iteration of `x -> 3x//2` for N = 1000, 4097, 100003 (byte-identical files).
  At N = 2^30 it reports `bits(xN)=628098706, xN mod 4=0`, the same as `naive/bench_whale.txt`. The 2^24 file is a
  prefix of the 2^30 file (`cmp`).
- c: `0 <= x_N - c (3/2)^N < 1` gives `c = x_N 2^N / 3^N` to `0.585 N` bits. From N = 2^24: 9,813,978 bits,
  2,954,296 decimal digits. Cross-check: c from N = 2^20 (an independent run) agrees on all 184,622 characters.
  `c = 9.5083155098417066014484857784163572881585590624214326657031947273446271902030107988…`

### OEIS and web lookups (lookups only, nothing posted)

- `10,15,22,33,49,73,109,163,244` -> A381677 "a(n) = floor(a(n-1)*3/2) with a(1) = 5" (Minecraft breeding
  comment, Mar 2025). No constant, no formula. Note: 10 = H(H(5)); the orbit's root is 5.
- The digits of c and the parity sequence: OEIS "No results". Web search for `9.508315509841706`,
  `9.50831550984`, `0.49168449015829` (10 − c) and `4.22591800437` (c(5) = 4c/9): no results.
- Related entries read: A061418 (orbit of 2), A061419 (ceiling orbit of 1), A083286 (K(3) = 1.62227050288…, the
  Josephus constant). A083286 records that Wang and Washburn ask whether K(3) is even irrational, still open
  (comment 2026); the analogous question for our c is open too.
- Inverse Symbolic Calculator (`wayback.cecm.sfu.ca/projects/ISC`): no response (connection fails, exit 6). Not
  pursued further; the PARI searches below cover more than ISC's tables did.

### Integer relations (PARI/GP lindep, `relations.py`, output `relations_out.txt`)

Method: each vector is computed at 4,030 digits, then `lindep` is run on it truncated to 2,000 and to 4,000 digits. A
true relation of height H shows up at both with the same coefficients; with no relation the coefficients grow like
10^(0.8 D / n) and change with D.

A first run was wrong: `set_real_precision` does not truncate numbers already computed, so the "2,000-digit" run used
full precision, and one test put five members of the same orbit (2, 3, 4, 6, 9) in one vector (a true trivial
relation, since c(H(n)) = 1.5 c(n)). Fixed with `precision(v, D)` and one start per orbit.

Result: no relation in any of 16 tests. Coefficient size doubles with the precision in every case, so there is no
relation of height below about 10^(0.8·2000/n). Tested: (c,1); (c,1,π); (c,1,e); (c,1,log 2,log 3); (c,1,log₂3);
(c,1,K(3)); (c,1,K(3),K(3)²,c·K(3)); (c,1,π,e,log 2,log 3,ζ(3),Catalan,γ); (c,1,√2,√3,√5,∛2,∛3);
(c,1,π²,ζ(3),ζ(5),log²2,log²3,log 2 log 3); (c,1,Γ(1/3),Γ(1/4),π log 2); multiplicative: (log c, log 2, log 3,
log 5, log 7, log π), (log c, log 2, log 3, log K(3)), (log(10−c), log 2, log 3, log 5, log 7); against the
constants of 13 other orbits, roots 2, 8, 11, …, 41 (c(r) = lim H^n(r)(2/3)^n; every orbit has a unique root
r ≡ 2 mod 3 because H misses exactly those); against the neighbours c(20), c(11), c(9), c(21).

Verdict: dead end. c is not a small-height combination of any of these.

### Algebraic? (`algdep.py`, `algdep_out.txt`)

`algdep(c, d)` at 2,000 and 4,000 digits, d = 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32. Height found is always about
10^(0.8·D/(d+1)) and doubles with D (deg 2: 534 -> 1068 digits; deg 32: 49 -> 98).

Verdict: c is not algebraic of degree ≤ 32 with height below about 10^98 (degree 2: below 10^534).

### Mahler/automatic/Sturmian series at 2/3 (`relations2.py`, `relations2_out.txt`)

Since `c = 10 − (1/3) Σ e_n (2/3)^n`, a structured e would make c a value at z = 2/3 of a structured power series.
Tested c against Thue–Morse, Rudin–Shapiro, period-doubling, Σ z^(2^k), Σ z^(3^k), and the Sturmian series of slopes
log₂3 and the golden ratio, all at z = 2/3, singly and all seven together. No relation.

Two "stable" hits were artifacts, and both are explained:
- `K3` in that script came out as 0 (PARI's `my()` at top level scoped the loop variable away). `relations.py`
  defines K(3) correctly, so its tests stand; K(3) was dropped here.
- The Sturmian series for slope log₂3 really is, to about 2,700 digits, a rational with a 318-digit denominator
  (checked independently in mpmath: residual 2e−1501 at 1,500 digits). The reason: log₂3 = [1; 1, 1, 2, 2, 3, 1, 5,
  2, 23, …], so its Sturmian word repeats the period-665 block of the convergent 1054/665 for about 23·665 terms,
  and (2/3)^15000 ≈ 10^−2640. It has nothing to do with c.

Verdict: dead end.

### Continued fraction of c (`contfrac.py`, `contfrac_out.txt`)

291,373 partial quotients from 300,000 digits. Starts `[9; 1, 1, 29, 1, 1, 3, 2, 1, 1, 2, 1, 2, 2, 1, 1, 4, …]`.
Gauss–Kuzmin counts match (k=1: 120,950 vs 120,931 expected; k=2: 49,868 vs 49,512; …). Khinchin mean 2.68175
(generic 2.68545). Digits per term 1.02961 (Lochs 1.03064). Largest quotient 620,759 (generic for 291k terms).

Verdict: a typical real number. No quadratic-irrational or e-like pattern.

### Structure tests on e_0..e_(2^30−1) (`seqtests.c`, outputs `seqtests_2e30.txt`, `seqtests_random_control.txt`)

Control: 2^30 bits from `/dev/urandom`, same program.
- Balance: 536,863,518 ones (0.49999311), final walk S_N = −14,788 (sd 32,768), min −32,303. Control: S_N = 3,830.
- Runs: counts of runs of length L match N/2^(L+1) for L = 1..27 (the printed "expected" column is off by a factor
  of 2, a labelling slip in the program; the counts themselves are right). Longest runs: 30 (twice).
- Autocorrelation, lags 1..2048 on 2^28 bits: max |z| = 3.90 (lag 1692), none above 4. Control: 3.79.
- Berlekamp–Massey over GF(2) on the first 2^20 bits: linear complexity 524,288 = n/2, max deviation of the profile
  from (n+1)/2 = 9, mean |deviation| 0.668. Control: 524,288, 9, 0.666. So no LFSR of length < 2^19 generates
  e even over 2^20 terms.
- Subword complexity p(k): all 2^k words occur for k ≤ 25; for k = 26, 27 the count equals the random expectation.
  See below for k = 28..32.

### Automaticity / regularity (`kernel.py`, `kernel_out.txt`)

b-kernel elements `(e_(b^a n + r))_(n<4096)`, a ≤ A. Base 2 (A = 11): 4,095 elements, 4,095 distinct, GF(2) rank
4,095. Base 3 (A = 7): 3,280 / 3,280 / 3,280. Base 5 (A = 5): 3,906 / 3,906 / 3,906. Base 6 (A = 4): 1,555 / 1,555 /
1,555.

Verdict: if e is b-automatic for b ∈ {2,3,5,6}, its minimal automaton (least-significant digit first) has more than
4,094 / 3,279 / 3,905 / 1,554 states, and if b-regular, its kernel has rank above those numbers (rank over Q is at
least the GF(2) rank). Not automatic or regular in any usable sense.

### Correlations (`corr.py`, `corr_out.txt`; `spectral.py`, `spectral_out.txt`)

On the first 2^24 bits, lags as listed, z-scores (random: |z| < ~3 for the max over ~129 lags):
- Beatty sequences (differences and parities of floor(nα)) for α = log₂3, log₂(3/2), 1/log₂(3/2), golden: max |z|
  2.29.
- Binary digits of log₂3 and π (lags ±64): max |z| 2.45, 2.76.
- floor((3/2)^n) mod 2, n < 2^16: max |z| 1.58.
- Thue–Morse, Rudin–Shapiro, period-doubling, paperfolding, v₃(n+1) mod 2: max |z| 2.99.
- Parities of the orbits of 2 (the K(3) orbit), 8, 11 and 20 (20 -> 30 = 3·10, so this is the orbit of 3x for
  x = 10): max |z| 2.77, 3.52, 3.00, 2.92. The 3.52 (orbit 8, lag −40) was rechecked on fresh data (bits 2^24..2^26):
  z = −1.29. Noise.
- Bias along arithmetic progressions, n mod q for q = 2..512, 2^10..2^16, 3^6..3^10, on 2^28 bits: worst chi-square
  z = 2.95 (q = 268) over ~530 moduli. None.
- Welch periodogram (256 segments of 2^20): max 1.334 vs about 1.32 expected for white noise. Flat.
- e_n against the leading-digit phase frac(n log₂1.5 + log₂c), 64 bins, 2^28 bits: chi² = 77.6 on 64 dof
  (p ≈ 0.12). None.

### Compression

`par_2e24.bits` (2,097,152 bytes): xz −9e 2,097,328; zstd −19 −−long=27 2,097,213; bzip2 −9 2,106,776; gzip −9
2,097,504; brotli −q 11 2,097,160. Incompressible.

### A proved constraint: periodic stretches are short (`repbound.py`, `repbound_out.txt`)

Claim: if e_r … e_(r+L−1) has period p (L ≥ p), then `L < log₂ x_r + p log₂ 3 < 0.585 r + 1.585 p + 3.25`.

Proof: let V be the period word and y_V = A_V/(3^p − 2^p), A_V = Σ_(i<p) v_i 2^i 3^(p−1−i), the 2-adic point whose
parity vector is V V V … (sum the base-2/3 series over one period). Parity vectors of length L are in bijection with
residues mod 2^L, so x_r ≡ y_V (mod 2^L), i.e. 2^L divides `x_r (3^p − 2^p) − A_V`. That integer is not 0 (else x_r
would have periodic parities forever, impossible for x_r ≥ 2), and its size is below x_r 3^p. Use
x_r < c(3/2)^r + 1.

Checked on r < 2^22, p ≤ 512: the largest value of L − (log₂x_r + p log₂3) is −1.63 (r = 3: x_3 = 33 ≡ 1 mod 32,
a run of five 1s). Largest initial repetition exponent: 2 (p = 2, prefix 0101), then 1.25 (p = 12).

Consequences:
- The initial critical exponent of e, and of every tail, is at most log₂3 ≈ 1.585. A prefix square of period p
  needs 2p < 1.585p + 3.25, so p ≤ 7. A tail starting at r has no prefix square of period above (0.585r + 3.25)/0.415.
- Every Sturmian sequence begins with infinitely many squares (cited in Berthé–Holton–Zamboni, Acta Arith. 122
  (2006), introduction). So no tail of e is Sturmian. This is an elementary route to (part of) Dubickas' 2009
  non-Sturmian result.

Verdict: true and cheap, but a constraint near the start of each tail, so it says nothing about e_m.

### What a formula for c could buy at most (`ceiling_bench.c`)

Any route through c ends with `e_N = 1 xor (bit N of floor(c·3^N))`, which needs c to 0.585N bits, 3^N, and one
0.585N × 1.585N-bit product. Measured on whale, GMP 6 / MPFR 4, one thread:

| N | 3^N | c·3^N | sqrt (Newton, if c were quadratic) | quadratic-c route total | π to the same bits (MPFR) | log 2 (MPFR) | the whole Hydra recursion (`naive/hydra_naive`) |
|---|---|---|---|---|---|---|---|
| 2^24 | 0.41 s | 0.69 s | 0.29 s | 1.39 s | 9.1 s | 15.1 s | 1.20 s |
| 2^26 | 1.73 s | 2.26 s | 1.92 s | 5.92 s | 43.7 s | 70.4 s | 6.16 s |
| 2^28 | 2.83 s | 3.59 s | 4.18 s | 10.6 s | 189.9 s | 249.8 s | 17.6 s (bench_whale.txt) |

(Times on shared whale are noisy; the 2^28 power/product rows ran when the box was quieter.)

Verdict: even the best possible formula, a quadratic irrational, would save at most about 1.7× at 2^28, and the gap
grows only like log N. A formula in classical constants (π, log 2, ζ, hypergeometric series) would be slower than just
running Hydra: computing such constants costs O(M(n) log n) or O(M(n) log² n), the same order as the recursion, with
larger constants. So finding a closed form for c is not worth much for this question even if one existed. The only
thing that could help is a way to get e_m that does not go through all the bits of c.

### Subword counts for k = 28..32 (`subword.c`, `serial.c`, outputs `subword_out.txt`, `serial_out.txt`)

The first run (`seqtests`) showed fewer distinct k-words than the formula 2^k(1 − e^(−M/2^k)) for k ≥ 28. Since
that formula ignores window overlap, it was redone against random controls.

```
./subword par_2e30.bits 1073741824 28 32          # also counts repeated 40/48/56-bit windows in the first 2^28
./subword CONTROL.bits 1073741824 28 30 skip      # 16 controls, each 2^30 bits from /dev/urandom
./serial par_2e30.bits 1073741824 0 1073741760 8 30   # Good's serial test, k = 8..30
./repdist par_2e30.bits 1073741824 0 36           # distances between equal 36-bit windows
```

Distinct k-words in e_0..e_(2^30−1) against 16 random controls (mean ± sd):

| k | hydra | controls | z |
|---|---|---|---|
| 28 | 263,514,319 | 263,518,406 ± 2,958 | −1.38 |
| 29 | 464,197,911 | 464,211,820 ± 11,895 | −1.17 |
| 30 | 678,696,057 | 678,730,218 ± 13,913 | −2.46 |

Hydra was below all 16 controls at each k (the three counts are strongly correlated, so this is one observation,
not three). Good's serial test agreed: z ≈ 0 for k ≤ 26, then 2.04, 2.15, 2.03, 1.56 for k = 27..30 (controls within
±1.7, one 3.48 at k = 26). Repeated longer windows in the first 2^28 positions were normal: 40 bits 32,541 (random
32,768), 48 bits 114 (128), 56 bits 0 (0.5). The distances between equal 36-bit windows follow the random triangular
law (`repdist_*.txt`; the per-bin z-scores there are inflated for hydra and control alike, because overlapping windows
make repeats come in clusters).

Retest on fresh data: `./hydra_par 2147483648 10 par_2e31.bits` (344 s, x_(2^31) mod 4 = 2; the first 2^30 bits
equal `par_2e30.bits`), then the same counts on bits [2^30, 2^31): k = 28: 263,522,814 (z = +1.49), k = 29:
464,227,413 (+1.31), k = 30: 678,752,228 (+1.58).

Verdict: noise. The deficit flips sign on fresh data.

### Identities between orbits (checked in Python for |n| < 10^5)

- `G(y) = ceil(3y/2) = H(y+1) − 1`, so ceiling orbits are floor orbits shifted by 1, and every map
  floor((3y+b)/2) is conjugate to H by a shift. The Josephus/Odlyzko–Wilf orbit (ceiling orbit of 1) is the H-orbit of
  2 minus 1, so K(3) = c(2). Akiyama's θ(3/2) orbit is likewise an H-orbit. They are all among the "other roots"
  tested above.
- `H(n) = −G(−n)` gives c(−a) = −c(a+1). Negative starts add nothing.
- `H(a+b) = H(a) + H(b) + [a and b both odd]`, and `H(3x) = 3H(x) + (x mod 2)`. Iterated, the orbit of 3x equals
  3·(orbit of x) + δ_n with δ_(n+1) = e_n + floor((e_n + 3δ_n)/2): a third orbit of the same kind, with no closed form.
  The parity of the orbit of 3·10 (= the orbit of 20, one step in) is uncorrelated with e (above).
- Integer starts whose parities are known in closed form: 0 (all 0) and 1 (all 1), the only integer periodic points.
  Every other integer, negatives included, has a non-eventually-periodic parity sequence (x ≥ 2: math/; x ≤ −1:
  H(x) < x, so the orbit decreases to −∞).
- The halting bit has other equivalent forms, all of the same difficulty: e_m = H^m(10) mod 2 = [H^(m−1)(10) mod 4
  ∈ {1, 2}] = H^(m+1)(10) mod 3 (from 2x_(m+1) = 3x_m − e_m). Every round of the machine asks for the parity of the
  same orbit of 10 at a new index (j = 0, 1, 6, 75, then m), so earlier rounds hold no extra information.
  `check/rules_check.py` rerun: same chain, H^75(10) = 153090419621086.
