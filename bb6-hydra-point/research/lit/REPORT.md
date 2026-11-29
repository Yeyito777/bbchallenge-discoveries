# Lane LIT: is the halving recursion really the state of the art?

Problem: the parity of `H^m(10)`, `H(n) = floor(3n/2)`, `m = 114,817,814,715,809`. Our method is the halving
recursion `H^k(2^k q + r) = 3^k q + H^k(r)`, costing O(M(n) log n) with n ≈ 4e13 to 6.7e13 bits. Notation: M(n) or
I(n) is the cost of multiplying n-bit integers. "Mixed-radix block sum" means `P_k = Σ_{i<k} e_i 2^i 3^(k-1-i)`,
with `e_i = H^i(x) mod 2`. Useful identity: `3^k x = P_k + 2^k H^k(x)`.

Downloads (all from legitimate open sources) are in `dl/`, with `.txt` extractions next to them. Small benchmarks
and checks are in `bench/`. Every timing below was measured on whale, one thread, `nice -n 19`.

## What could beat our method, ranked by expected gain

1. **FFT trading: higher-arity nodes with transforms reused** (van der Hoeven 2010, 2016). This is the only
   asymptotic improvement I found. Integer radix conversion drops from O(I(n) log n) to
   O(I(n) log n / log log n). I believe it carries over to Hydra; that transfer is my own analysis (§1.3, identity
   checked numerically), not anything published. Practical gain: **uncertain, roughly 0.8–2× on the
   multiplication work when in core, about 1.0–1.2× when disk-bound.** It needs a cost model from ENGINE/HW before
   anyone builds it.
2. **Precomputed transforms of the fixed powers of 3.** y-cruncher reports "up to ~30%" on radix conversion, and HW
   counts about 1/6 of a multiply saved per reuse. Engine v2 already does this (`fftp/hp_mul.c`, `-k PREK`). The
   literature confirms it; it is not new.
3. **Table-driven leaves** (`x = (x >> b)·3^b + T[x mod 2^b]`). These are the Collatz-verification k-step tables
   (Oliveira e Silva; Barina; Elsenhans 2025 uses an 8-bit table). They give a constant factor at the leaves only.
   Engine v2 already has them.
4. **Truncation to the bits that matter** (first pass): a few percent of time, about a third of memory. Already
   known and measured.

Nothing else I found helps, not even by a constant factor. That covers BBP and spigots, P-recursive and
baby-step/giant-step methods, automata and transducers, relaxed p-adic arithmetic, the Josephus formulas, and
Collatz range-verification sieves; the sections below give the reason for each. Scaled remainder trees and middle
products give nothing either. Their 2.5× win in y-cruncher comes from removing divisions, and the halving
identity already has none (§1.2).

## Two claims of ours that were wrong

- **"O(M(n) log n) has been the best known radix conversion bound since Schönhage, unimproved"** (math/REPORT.md
  §2b). This is false asymptotically. van der Hoeven (2016, Thm 13) gives (2/3 + o(1)) I(n) log n / log log n in
  both directions. Harvey–van der Hoeven (2021) restate it as O(n log² n / log log n). The gain is a log log n
  factor and needs an NTT-type or complex FFT. Section 1.
- **"A faster way to get our single bit would beat the best known radix conversion bound"** (parent). This is
  false. In integer radix conversion, one digit already costs O(M(n)), a log factor less than all the digits. I
  measured one middle base-3 digit of a 628M-bit number at 11.8 s, against 80.8 s for the full conversion. No
  reduction from full conversion to single digits is known, in either setting. A fast Hydra bit would be a new
  result about base 3/2 and would not touch integer conversion. Section 2.

The evidence that our bit is hard is still real, but it is narrower than "50 years of radix conversion". Odlyzko
and Wilf (1991) ask for an independent way to compute K(3). Akiyama–Frougny–Sakarovitch (2008) say their method
does not give one. Knuth (2022) explicitly asks for an asymptotically faster way to get the n-th digit of the
analogous base −3/2 word. Stephan (2026) proves the orbit is not P-recursive. Nobody reports any shortcut.

---

## 1. Integer radix conversion complexity today

### 1.1 What is known

- **Schönhage (reported in Knuth, TAOCP vol. 2, 1st ed., 2nd printing 1971, Exercise 4.4–13)**: conversion in
  essentially linear time by a product tree. This is the citation used in Bernstein, *Fast multiplication and its
  applications* (MSRI Publ. 44, 2008), §12.7 (`dl/Bernstein-multapps.pdf`, https://cr.yp.to/lineartime/multapps-20080515.pdf).
  The first pass's "Exercise 14" is probably the 3rd-edition numbering; I did not check the book itself.
- **Brent–Zimmermann, *Modern Computer Arithmetic* §1.7** (`dl/mca.pdf`,
  https://members.loria.fr/PZimmermann/mca/mca-cup-0.5.9.pdf):
  - FastIntegerInput costs ~M(n/4) lg n. Output costs ~D(n/4) lg n, 2–5× slower, and Ex. 1.35 makes it as fast as
    input via Bernstein's scaled remainder tree and the middle product.
  - The summary table lists base conversion at O(M(n) log n), next to GCD and conversion to and from RNS.
  - Commensurable bases (powers of a common integer) convert in O(n) (§1.7 and Ex. 1.33). Bases 2 and 3 are not
    commensurable, and I found nothing specific to them.
- **Bernstein, "Scaled remainder trees"** (2004, `dl/Bernstein-scaledmod.pdf`, https://cr.yp.to/arith/scaledmod-20040820.pdf):
  replaces divisions by multiplications, a constant-factor gain. y-cruncher's page
  (https://www.numberworld.org/y-cruncher/internals/radix-conversion.html, `dl/ycruncher-radix.txt`) reports
  2.5× from switching to the SRT with middle products, and "up to ~30%" from precomputing the forward FFTs of the
  powers. Radix conversion is about 10% of a π record run (`dl/ycruncher-news_2024.txt`) and has been the step
  hardest to checkpoint.
- **van der Hoeven, "Faster Chinese remaindering"** (HAL hal-01403810, 2016, `dl/vdH-faster-chinese-remaindering.pdf`).
  Theorem 13 (§3.8): converting ℓ digits of base b (b < 2^n) in either direction costs
  (2/3 + o(1)) I(ℓn) (log ℓ / log log(nℓ) + O(log log ℓ)), assuming an inborn FFT multiplication (NTT or
  complex, not Schönhage–Strassen).
  - Technique ("FFT trading", from his *Newton's method and FFT trading*, JSC 45 (2010)): use node arity
    k ≈ log n / log log n, transform each block once, do the k² cross products as pointwise multiply-accumulates
    in the frequency domain, and inverse-transform once per output. The number of levels falls by a factor log k.
  - Fixed multiplicands at a level are the same for every node, so their transforms are precomputed once per level.
- **Harvey–van der Hoeven, "Integer multiplication in time O(n log n)"** (Annals of Math. 193 (2021); HAL
  hal-02070778, `dl/HvdH-nlogn.pdf`).
  - M(n) = O(n log n), so conversion is O(n log² n) by the classical method and O(n log² n / log log n) by the
    one above. Page 2 of their paper states the latter, citing [30] = the 2016 preprint.
  - The algorithm is not practical. It works for n ≥ 2^(1729^12), and the authors say they "make no attempt to
    minimise these constants or to otherwise exhibit a practical multiplication algorithm". It only changes theory.
- **Lower bounds.** I found none for radix conversion beyond the trivial Ω(n) on multitape TMs or circuits.
  - Searched cstheory.SE (Jeřábek's answer to Q39577 gives O(M(n) log n) only), the arXiv, and the bounds pages.
  - The closest is Afshani–Freksen–Kamma–Larsen, "Lower bounds for multiplication via network coding" (ICALP
    2019, arXiv:1902.10935). It gives Ω(n log n) for multiplication circuits, conditional on the network coding
    conjecture, and it is about multiplication, not conversion.
  - Parallel complexity: base 3 → 2 conversion is in uniform NC¹, and in fact TC⁰ via Hesse–Allender–Barrington
    2002 (cited by Stérin–Woods, below).
- **Newer conversion results, 2015–2026.** Beyond van der Hoeven 2016 I found nothing that improves conversion
  asymptotically, and nothing that reaches O(M(n)). The 2017–2026 arXiv hits were RNS hardware and radix sort.

### 1.2 Measured calibration on whale (GMP, one thread; `bench/radix_bench.c`, `bench/results_whale.txt`)

| output bits | naive Hydra (2^27..2^30 steps) | GMP binary→base 3 (`get_str`) | GMP base 3→binary (`set_str`) |
|---|---|---|---|
| 78.5M | 7.8 s | 5.4 s | 1.9 s |
| 157M | 17.6 s | 11.3 s | 5.7 s |
| 314M | 39.2 s | 33.1 s | 13.2 s |
| 628M | 85.6 s | 80.8 s | 33.3 s |

- The naive Hydra recursion costs about one GMP binary→base-3 conversion, or about 2.6 base-3→binary conversions,
  of a number the size of its output.
- That is expected. The Hydra node is the multiplication-only, base→binary shape (the split by 2^k is free).
  Counting the products, it does roughly 2–4× the multiplication volume per level of a base→binary product tree.
- So there is no hidden slack of the "scaled remainder tree" kind. The SRT gains by removing divisions, and the
  halving identity already has none.

### 1.3 Does FFT trading carry over to Hydra? (my analysis; not in any paper)

**The node.** Take a node of kL steps on an input y (only y mod 2^(kL) matters, by locality), and split it into k
children of L steps each. Let:
- z_j be the value after jL steps;
- r_j = z_j mod 2^L be child j's input;
- P_j = 3^L r_j − 2^L H^L(r_j) be child j's mixed-radix block sum.

**The identity.** `2^(jL) z_j = 3^(jL) y − Σ_{i<j} 2^(iL) 3^((j−1−i)L) P_i`. It is exact; I checked it on 300
random cases (`bench/knode_check.py`). So child j's input is bits [jL, (j+1)L) of a sum of:
- window products of y's chunks with slices of 3^(jL), and
- window products of each earlier P_i with a slice of 3^((j−1−i)L).

**Why it fits FFT trading.** Every slice is fixed and is the same for every node at that level, which is exactly
van der Hoeven's setting. Per node:
- transform each P_i and each chunk of y once, about 2k forward transforms;
- multiply-accumulate in the frequency domain, about k² pointwise products against the level's precomputed
  slice transforms;
- inverse-transform each child's window just before that child runs, k inverses.

**Carries.** The low jL bits of the sum are known to be zero (exact division by 2^(jL)). So a few guard digits fix
the incoming carry, the same trick as the scaled remainder tree. The sequential order (child j needs P_0..P_(j−1))
is no obstacle: accumulation does not depend on order, and only the inverse transforms wait.

**Result.** The same log k reduction in levels gives O(I(N) log N / log log N) for the Hydra parity, i.e.
O(n log² n / log log n) with Harvey–van der Hoeven. Compare GCD (the half-GCD), the classical problem with the
same sequential D&C shape: there the multipliers are data-dependent, and its O(M(n) log n) has, as far as I
found, not been improved. Hydra's multipliers are fixed powers of 3, which is what lets FFT trading apply.

**Practical value is uncertain.** These are rough counts, not measurements:
- *In core, CPU-bound.* A transform costs about log₂(size) butterfly passes and a pointwise product about one
  multiply pass. With k = 8–16, three levels collapse into one, and the multiplication work might drop 1.5–2×.
- *Against that.* The window products pair a 1.585L-bit P_i with a ~2.6L-bit slice, so the transforms are about
  2.6× longer than in the binary tree. That alone could cancel the gain.
- *Disk-bound* (the HW lane's regime). Every pointwise multiply-accumulate is also a full pass over the data, so
  the pass count improves only about 1.1–1.2× at k = 8, and not at all at k = 16.

**Verdict.** Worth a model in `engine/model/sim.py` before anyone writes code. Engine v2's cached transforms
already take the easy part of this (one transform per level instead of one per product).

### 1.4 Verdict on question 1

- The best known theoretical bound is O(I(n) log n / log log n) (van der Hoeven 2016), not O(M(n) log n). No
  O(M(n)) algorithm and no superlinear lower bound are known.
- Nothing is specific to bases 2 and 3, and Harvey–van der Hoeven only changes theory.
- For us: the log log idea plausibly transfers (§1.3). Its real value at 2^46 is at most a small constant and may
  be zero or negative.

## 2. Single-digit extraction versus full conversion

### 2.1 Integer bases: one digit is cheaper than all digits

- Digit k of an n-bit x in base b is `floor(x / b^k) mod b`.
  - Computing b^(k+1) by repeated squaring costs O(M(n)), since the sizes double each time.
  - One or two Newton divisions cost O(M(n)) (MCA §1.4, division O(M(n))).
  - So one digit costs O(M(n)), against O(M(n) log n) (or the vdH bound) for all of them.
- Measured with GMP (`bench/one_digit.c`): the middle base-3 digit of a 628M-bit number takes **11.8 s**, the full
  `get_str` 80.8 s; at 78.5M bits, 0.99 s against 5.4 s. The digit was checked against `get_str` at 78.5M bits.
- **Why it works:** `floor(floor(x/b^j)/b^i) = floor(x/b^(i+j))`. The low digits enter only through x mod b^k,
  which takes one division.
- **Why Hydra has no such discount.** The analogue of x mod b^k is the block sum
  P_k = 3^k r − 2^k H^k(r), with r = x mod 2^k. Getting it is a full k-step conversion of r. floor(3x/2) has no
  composition law; the halving identity is a partial one, and it is what gives the D&C.
  - The single bit e_k of a (k+1)-bit input costs S(k) ≈ T_full(k/2) + M(k) + S(k/2) = Θ(M(k) log k) by the
    known method. The truncation measurements in math/REPORT.md agree.

### 2.2 BBP, spigots, and other digit-extraction results

- **BBP** (Bailey–Borwein–Plouffe, Math. Comp. 66 (1997); Bailey, "The BBP algorithm for pi", 2006,
  `dl/Bailey-bbp-alg.pdf`).
  - Hex digit d of π costs about d modular exponentiations of O(log d)-bit numbers: O(d log d) word operations,
    O(log d) memory, embarrassingly parallel.
  - Asymptotically that is not faster than computing π in full, O(M(d) log d). The win is memory and parallelism,
    which in practice is large: y-cruncher-scale records verify their hex digits with BBP in days on a desktop.
  - BBP needs a series with known closed-form coefficients and a power-of-the-base factor. Our constant
    c = 10 − Σ e_i 2^i/3^(i+1) (or K(3)) has the unknown parity bits as its coefficients, so there is no
    BBP-type formula.
- **Spigots** (Rabinowitz–Wagon; Gibbons' streaming spigots): quadratic or no faster. Not relevant.
- **Algebraic numbers.** No digit-extraction method faster than full computation is known for any algebraic
  irrational, √2 included. This is widely stated; I did not find a primary statement to cite.
- **Recurrences.**
  - Linear recurrences with constant coefficients: the n-th term mod m comes fast from matrix powering.
  - P-recursive sequences: the n-th term in O~(√n) ring operations (Bostan–Gaudry–Schost 2007, baby-step/giant-step).
  - Stephan 2026 proves the ceiling orbit and its word are not P-recursive (Lean-checked), which closes that route.
    See §4.
- **Powers.** Any digit of b^N in any base costs about one modular exponentiation from the bottom. For position
  k ≈ n that is O(M(n) log N), the same order as computing the power and converting it. Nothing to exploit;
  the first pass already found that 3^N itself is easy.
- **Middle digits.** The middle bit of a product, or the middle product itself (Hanrot–Quercia–Zimmermann 2004;
  Harvey, "The Karatsuba integer middle product", 2012), costs about one multiplication. I found no o(M(n))
  single-middle-bit result.

### 2.3 Verdict on question 2

- The parent's claim is wrong. A single-digit speedup does not imply a full-conversion speedup, and in integer
  bases a single digit is already a log factor cheaper.
- For Hydra the best known single bit equals the best known full computation, minus the few percent from
  truncation.
- Whether it can be cheaper is open. Knuth explicitly asks it for the analogous base −3/2 word, and nobody has an
  answer.

## 3. Rational base numeration: what the papers contain

- **Akiyama–Frougny–Sakarovitch, "Powers of rationals modulo 1 and rational base number systems"** (Israel J.
  Math. 168 (2008) 53–91). Read in full from the authors' revised preprint, Jan 2007, on Sakarovitch's page:
  `dl/AFS2008-RBNS-rev.pdf` (https://perso.telecom-paristech.fr/jsaka/PUB/Files/RBNS-rev.pdf). The Springer PDF is
  also listed openly; I did not compare the two versions.
  - Digits come from the Modified Division algorithm, qN_i = pN_(i+1) + a_i (§3.1): one digit per division,
    quadratic in total. No complexity analysis anywhere.
  - Lemma 6 and Prop. 10: the last k digits depend on N mod p^k = 3^k. This is a 3-adic locality, the mirror of
    our 2-adic one.
  - The language L_(3/2) of expansions is not regular (Cor. 7) and not context-free (Cor. 9).
  - Addition and digit-set conversion inside base p/q are finite letter-to-letter right sequential transducers
    (Prop. 13; §3.3).
  - §4.4: ω_(3/2) = K(3) of Odlyzko–Wilf. "Our method does not yield an 'independent' way of computing this
    constant, as was called for in [17], but [...] gives at least an easy algorithm". The easy algorithm (Remark 32)
    is the orbit G_(k+1) = ⌈(3/2)G_k⌉ itself.
- **Consequence I derived: no finite-state conversion exists.**
  - Rational relations are closed under inverse, and the image of a regular language under one is regular.
  - So a finite transducer between binary and base-3/2 expansions, in either direction, would make L_(3/2)
    regular, contradicting AFS Cor. 7.
  - A pushdown transducer from binary to base 3/2 would make L_(3/2) context-free, contradicting Cor. 9.
  - So no linear-time automaton route exists.
- **How our problem sits in AFS terms** (conjugation checked by hand): `H^n(10) = G^n(9) + 1` with
  G(x) = ⌈3x/2⌉, since ⌈3(x−1)/2⌉ = ⌊3x/2⌋ − 1. So our bit is 1 − (G^m(9) mod 2), the Dubickas/AFS word of the
  ceiling orbit from x₀ = 9.
- **Frougny–Klouda, "Rational base number systems for p-adic numbers"** (RAIRO ITA 46 (2012) 87–106,
  `dl/FrougnyKlouda2012.pdf`). AFS extended to Z_p, with finite transducers between four rational-base systems,
  plus finite and periodic representations. The only algorithm is MD (digit by digit), and nothing converts to
  base 2.
- **Victor Marsault, *Énumération et numération*** (PhD, Télécom ParisTech 2015, HAL tel-01544698,
  `dl/Marsault-thesis.pdf`). Trees, signatures, and regular abstract numeration systems.
  - Thm VIII: conversion between T-equivalent regular systems is a finite letter-to-letter transducer. That does
    not apply here, because base 3/2 is not regular.
  - §4.3: the adder and normaliser in base 3/2 are finite transducers.
  - Its complexity results are about automata, not arithmetic.
- **Morgenbesser–Steiner–Thuswaldner, "Patterns in rational base number systems"** (JFAA 2013, arXiv:1203.4919):
  digit patterns are uniformly distributed. No algorithm.
- **Akiyama, "Mahler's Z-number and 3/2 number systems"** (UDT 3 (2008) 91–99, `dl/Akiyama2008-UDT.pdf`): multiple
  expansions and Z-numbers. Its only computations are searches ("as far as we computed").
- **Andrieu–Eliahou–Vivion, "A normality conjecture on rational base number systems"** (arXiv:2510.11723, 2025):
  conjectures that minimal words are normal. Their experiments iterate the map in Python ("the most
  time-consuming step [...] large integers"), which is quadratic.
- **Rigo–Stipulanti** (arXiv:2103.16966, 2021): regular sequences in rational base. No conversion algorithm.

**Verdict on question 3.** No paper in the rational-base literature has a subquadratic binary↔base-3/2 conversion,
let alone one beating O(M(n) log n). Their algorithms are digit-by-digit. The halving-identity D&C exists only in
the bbchallenge community and in Elsenhans 2025 (for Collatz, §4); the numeration papers do not have it. The
theory does rule out finite-state and pushdown shortcuts.

## 4. Problems with the same structure

- **Josephus, q = 3, and the Odlyzko–Wilf constant.**
  - Odlyzko–Wilf, "Functional iteration and the Josephus problem" (Glasgow Math. J. 33 (1991) 235–240,
    `dl/OdlyzkoWilf1991.pdf`). §5(i): the explicit formula for J₃(n) "is not a dramatic improvement [...] because
    the computation of K(3) requires the D_k's. This situation could change if some independent method were found
    to calculate K(3) with high precision." §5(ii) asks whether c(α) can be evaluated "quite independent of the
    algorithm". Both are still open.
  - Halbeisen–Hungerbühler, "The Josephus problem" (JTNB 9 (1997) 303–318, `dl/HalbeisenHungerbuhler1997.pdf`).
    Their "explicit" formulas use the constant α, computed by iteration. Their fast algorithm is for j(n,k,i) at
    ordinary n, with the orbit length O(log n), the same as ours.
  - OEIS A083286: 100,000 decimal digits of K(3) (Smeets), by plain iteration.
  - A061419 (ceiling orbit) and A061418 (floor orbit from 2) are our orbit shape. The OEIS notes add nothing
    algorithmic.
- **Mahler's 3/2 problem and Z-numbers.** Mahler 1968 (J. Austral. Math. Soc. 8); Flatto–Lagarias–Pollington 1995
  (Acta Arith. 70); Dubickas 2006 and 2009 (Glasgow Math. J. 51); AFS Cor. 4. All are existential or
  distributional, with no algorithms.
- **Ralf Stephan, 2026** (three papers, AI-assisted, Lean-formalized):
  - "Ceiling orbits of rational bases are not P-recursive" (ResearchGate DOI 10.13140/RG.2.2.10727.82081;
    `dl/Stephan-ceiling-Precursive.pdf`). §7.3 says plainly that this rules out the O(√n) baby-step/giant-step
    method of Bostan–Gaudry–Schost, and that it is "an exclusion of a method and not a complexity lower bound".
  - "Transcendence criteria for the minimal word of the rational base 3/2" (arXiv:2609.19007): if w is automatic
    then K is transcendental; either the complexity of w is superlinear or K is irrational. §6.3 also has a
    computation: for x₀ = 1 the orbit meets every residue mod 2^m for m ≤ 16, at coupon-collector rate. 2-adically
    it behaves like a random sequence, so no structure is visible to exploit.
  - "Aperiodicity and subword complexity in the binary expansion of powers of three" (arXiv:2607.14774):
    structural.
- **Knuth, "Ambidextrous numbers"** (preprint, Sep 2022, `dl/Knuth-ambidextrous.pdf`). §7 computes the extreme-path
  digits of the base −3/2 tree with a recurrence of the same kind (b_(n+1) = −(3/2)(b_n + a_n)). He notes it takes
  order n² steps and asks: "Is there an asymptotically faster way to compute a_n, given n, without necessarily
  knowing any of the digits a_k for k < n?" That is our question, posed as open in 2022.
- **Collatz parity vectors.**
  - Lagarias 1985; Bernstein 1994; Bernstein–Lagarias, "The 3x+1 conjugacy map" (Canad. J. Math. 48 (1996),
    `dl/BernsteinLagarias1996.pdf`). Structural (conjugacy, solenoidal maps), with no algorithms.
  - Stérin–Woods, "The Collatz process embeds a base conversion algorithm" (arXiv:2007.06979, RP 2020): the Collatz
    space-time diagram computes base 3 → 2 in its columns. Their Open Problem 3.1 (the complexity of the "lower
    rectangle", i.e. the next n steps of an n-bit input) is stated as in P and not in AC⁰. They do not mention
    the D&C, which would put it in NC²/TC¹.
  - **Elsenhans, "Numerical verification of the Collatz conjecture for billion digit random numbers"**
    (arXiv:2502.16743, ANTS XVII; `dl/Elsenhans-2502.16743.pdf`).
    - This is exactly our recursion, called "Collatz polynomials": C_(k+l,r) = C_(k,·) ∘ C_(l,r), binary
      splitting, an 8-bit leaf table, and steps of log₂(n)/2 at a time, in Magma.
    - 10^10 decimal digits (3.3e10 bits, 1.6e11 steps) took 14 h on one i7-12700 core. He calls the cost
      empirically O(N^(1+ε)).
    - This is the published state of the art for huge single Collatz-type orbits, and it is our method.
  - Verification codes: Oliveira e Silva (Math. Comp. 68 (1999); chapter in Lagarias (ed.), *The Ultimate Challenge*, 2010), Barina (J. Supercomput. 2021, 2025),
    Angeltveit (arXiv:2602.10466, 2026). They are range checks (sieves over residue classes, k-step lookup tables,
    GPU, 128-bit words). Only the k-step table transfers, as our leaf. Getachew–Assefa (IEEE Access 2025) is
    a 28% micro-optimization for small numbers.
- **Consistent Collatz (ais523, bbchallenge wiki,** `wiki/pages/Main/Consistent_Collatz.wiki` in the corpus**).**
  - It keeps w_n = x_n mod m^(f(n)) and j_n = m^(f(n)) x_n − r^(f(n)) x_(n−f(n)). This is the same D&C as a stream,
    stated as quasilinear amortized: O(f log f) multiplications.
  - Its own remarks: it is a proof of concept with poor constants; for m ≠ 2 it needs a non-binary bignum library;
    and "every w′_n is a multiple of m^(f(n)) [...] might provide some sort of shortcut, details unclear".
  - That last idea is the exact-division and middle-product trick. The halving identity already uses it (the
    split product is (|x| − k) × 1.585k bits, the same length the wrap-around would give), so there is nothing
    more to gain from it.
- **Relaxed (online) p-adic arithmetic** (Berthomieu–van der Hoeven–Lecerf, JTNB 2011; van der Hoeven, "Faster
  relaxed multiplication", ISSAC 2014).
  - Over Z₂, the parity vector is the base-(2/3) digit expansion: 10 = Σ e_i 2^i 3^(−i−1).
  - So the hard direction costs the same as the easy direction done online. The easy direction is the mixed-radix
    sum, which is shaped like a radix conversion and costs O(M(n) log n) even offline.
  - Relaxed methods can only match the offline cost, so they give nothing beyond §1.3.

**Verdict on question 4.** Every related problem is computed by direct iteration or by the same D&C. Two
authorities, Odlyzko–Wilf and Knuth, explicitly list a faster or independent method as open.

## 5. Anything else

- **Power-series analogue (my own observation).** Replacing 2 by a variable t and 3 by 1 + t turns the conversion
  into composition with the Möbius map t/(1+t). In characteristic 0 that costs O(M(n)) via the Taylor-shift
  trick (Aho–Steiglitz–Ullman 1975). The trick relies on factorials and needs no carries. It has no integer
  analogue, for the same reason integer radix conversion lacks an O(M(n)) method. A dead end, but it shows where
  any O(M(n)) idea would have to come from.
- **Constant-factor lessons from y-cruncher**, the closest production code at our scale (it converts about 10^15
  bits for π records):
  - precomputed transforms of the powers (~30%);
  - out-of-core "swap mode" with bounded memory;
  - checkpointing inside the conversion (added only in v0.8.4, because the in-place algorithm destroys its input;
    `dl/ycruncher-news_2024.txt`);
  - parallelising it naively costs O(N log p) memory.
  These belong to the engine and HW lanes. The checkpoint point matters for spot boxes.

## Unresolved

- The transfer of FFT trading to Hydra (§1.3) is my analysis. The algebra is checked; the carry handling and the
  cost model are argued, not implemented or reviewed. Its practical gain at 2^46 is unknown and could be negative.
- AFS was read from the authors' revised preprint (Jan 2007), not the journal typesetting. Bernstein cites the
  TAOCP exercise as 4.4–13 in the 1971 printing; I did not check the 3rd-edition numbering.
- "No lower bound" and "no algebraic-number digit extraction" are based on my searches and knowledge; I did not
  survey every venue. The search was in English and French only.
