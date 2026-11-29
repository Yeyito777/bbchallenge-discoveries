# Lane MATH: is there a faster way to get the parity of H^m(10)?

H(n) = floor(3n/2), m = 114,817,814,715,809, N stands for the number of steps. e_i = H^i(10) mod 2. M(n) = cost of
multiplying n-bit numbers. All timings are on whale (shared, `nice -n 19`, one thread, GMP mpz).

**Short answer.** I found no asymptotic speedup, and none is known in the literature. Using the fact that only the
last bit is needed saves a provable but small amount of time (5–13% measured, shrinking like 1/log N, probably ~3% at
full size) and about a third of peak memory (measured, a constant ratio). The structure of the problem is a
rational-base (2-adic base 2/3) radix conversion. For ordinary radix conversion, O(M(n) log n) has been the best known
bound since Schönhage, and nobody has improved it.

Files in this folder:
- `tm_sim.py`: raw TM simulator and rule checker.
- `hydra_trunc.c`: truncated recursion, which computes H^k(x) mod 2^w.
- `bench_trunc_whale.txt`: timings.

## 1. Reduction check (independent of `check/rules_check.py`)

- **Raw machine** (`tm_sim.py`, its own transition-table parser).
  - From a blank tape, state A, the first config of the form `0^inf 1^m (01)^(n-9) 0 A> 0^inf` is reached after
    15 steps and is A(1,10).
  - Each rule was checked by simulating from A(m,n) to the first A-config or halt: 3,300 cases (m < 30,
    10 ≤ n < 120), plus 1,320 cases with a looser detector that also catches A-configs whose right side was visited
    and then cleared. 0 mismatches.
  - One subtlety: A(0,n) and A(1,n−1) are the same tape (the leading 0 merges into the blank). So A(4,n) shows up
    as A(1,H(n)−1). That is consistent with every rule (A(0,even) and A(1,odd) both halt; A(0,2n+1) and A(1,2n)
    both give A(6n−23,10)).
  - The raw run of 1.05e8 steps visits, in order: A(1,10), A(7,10), A(3,15), A(24,10), A(20,15) … A(4,73),
    A(0,109)=A(1,108), A(301,10), A(297,15) … A(233,9369). That is B(1)→B(7)→B(24)→B(301), followed by 17 Hydra
    steps (10, 15, 22, …, 9369) of the B(301) round.
- **Lean** (rwst/bbchallenge, `machine.lean`, 2,979 lines, downloaded):
  - No `sorry`, `admit` or `axiom`.
  - `tm_halt_iff_math` states that the TM halts from blank iff `∃k, fIter k (1,1) = none`, where Lean's
    A(m,n) is Racheline's A(m,n+9).
  - I checked every case of Lean's `f` against Racheline's rules under n_Lean = n − 9. Example: m≥5 with n_Lean
    even gives 3(n/2)+4 = H(n+9) − 9. All cases match, including the m=4 cases that land on A(1,·).
  - I did not compile the Lean (it needs the BusyLean toolchain).
- **Chain arithmetic** (by hand from the rules). Write c = 4j + r and x = H^j(10). Then:
  - r=0: B(3x−26) if x is odd, otherwise halt.
  - r=1: B(3x−23) if x is even, otherwise halt.
  - r=2: halt.
  - r=3: B(3x−20) if x is even, B(3x−21) if x is odd. In both cases this is 2·H(x) − 20.

  This gives 1 → 7 → 24 → 301 → 459,271,258,863,235, with H^75(10) = 153,090,419,621,086 (even). The last counter
  is 3 mod 4, so (c+1)/4 = 114,817,814,715,809 = m. The next counter is 2·H^m(10) − 20 ≡ 2·(H^m(10) mod 2) (mod 4).
  It falls in the halting class 2 mod 4 iff H^m(10) is odd. H^(m−1)(10) mod 4 ∈ {1,2} ⇔ H^m(10) odd (checked
  case by case).
- **Verdict.** No discrepancy. Strictly speaking: if H^m(10) is odd, the machine halts in the next round. If it
  is even, the counter is 0 mod 4 and the run continues into a round that is out of reach, so the machine is not
  shown non-halting (the BRIEF already says this).

## 2. The directions

### 2a. Information flow: which bits does e_N need?

Facts (all proved or checked here):

1. **Locality.** H^k(x) mod 2^w depends only on x mod 2^(k+w). Proof: write x = 2^(k+w)·q + r. The halving
   identity gives H^k(x) = 3^k·2^w·q + H^k(r).

   So e_N needs only x_t mod 2^(N−t+1) at any time t. The needed width is min(0.585t, N−t). It is the full number
   up to t* = N/log2(3) ≈ 0.631N, peaks there at 0.369N bits, and then shrinks.
2. **Everything in that window matters.** For z mod 2^(k+1), the bit e_k(z) depends on every bit of z. The top
   bit enters as an XOR: e_k = z_k ⊕ f(z_0..z_(k−1)). For a lower bit j, H^j(z + 2^j) = H^j(z) + 3^j. If flipping
   bit j never changed e_k, then e_(k−j) would be periodic with the odd period 3^j mod 2^(k−j+1), and therefore
   constant, which is impossible because it is balanced. Also checked exhaustively for k = 12.

   So reading the input costs Ω(N). No better lower bound exists or is provable with current techniques: for this
   fixed start, e_N is a function of the ~47 bits of N, and superlinear lower bounds for explicit functions are
   out of reach.
3. **Splitting off the top bits does not help.** Write x_t = 2^(N−t)·q + r. Then
   e_N = (bit N−t of x_t) ⊕ e_(N−t)(x_t mod 2^(N−t)).

   The top part of x_t contributes one bit. The top bits of x_N are cheap (they depend only on early parities, see
   2c). The bottom bit is the same hard problem at a smaller size. Neither the top nor the middle of the number can
   be skipped.
4. **Why truncation saves little.** In the halving recursion, a node of block size k only ever touches O(k)-bit
   numbers. The high part of x_t is carried by the parent's multiply by 3^k. So the work is spread evenly over
   time: each level costs about (N/k)·M(ck), and there are log N levels, for Θ(M(N) log N) in total.

   Knowing that only the bit e_N is needed shrinks a node only when its block ends within about 4k steps of N.
   That is O(1) nodes per level, so the saving is at most O(M(N)) out of Θ(M(N) log N).

**Measured** (`hydra_trunc.c`):
- What it computes: H^N(10) mod 2^w, reducing every intermediate result mod 2^(k+w).
- Correctness: it matches direct iteration on 300 random (N ≤ 20,000, w, split) cases and `naive/hydra_naive` on
  N = 1…300,000. The full-value mode (w = full) is the same recursion.
- Results, full value vs mod 4 (time, peak RSS):

  | N | full value | mod 4 only |
  |---|---|---|
  | 2^26 | 3.58 s | 3.35 s |
  | 2^28 | 20.1 s, 160 MB | 17.4 s, 111 MB |
  | 2^30 | 90.5 s, 631 MB | 85.8 s, 430 MB |

- The time saving is 5–13% and noisy on shared whale. It should shrink like 1/log N. At 2^46.7 I extrapolate
  about 3%.
- The memory saving (−32%) is a ratio and should hold at full size. The cause: x_N itself (8.4 TB) never has to
  exist. The largest value that must be fully live is about x_(N/2) (0.29N bits, half of x_N), plus transients
  of about 0.4N bits.
- Putting the top split at t* (0.631) or 0.4 instead of 0.5 was no better.

**Verdict.** Provable but small: about 1.05× in time (a few % at full size, extrapolated) and about 1.45× less peak
memory (measured 2^28–2^30).

### 2b. The 2-adic view and the inverse direction

- In Z_2, 10 = Σ_i e_i·2^i/3^(i+1) (checked to 1,500 bits). In other words, the parity vector is the expansion of
  the 2-adic integer 10 in "base 2/3" with digits {0,1}. This is the Hydra analogue of Bernstein's noniterative
  formula for the 3x+1 conjugacy map (Bernstein 1994; Bernstein–Lagarias, Canad. J. Math. 48 (1996)).
- The easy direction (parity vector → number) is the mixed-radix sum Σ 3^(N−1−i)·2^i·e_i, which itself takes
  O(M(n) log n) by product-tree evaluation. The hard direction (number → parity vector) is our problem.
- The known D&C is exactly the radix-conversion recursion, with divisions replaced by shifts. That makes it already
  cheaper per level than integer radix conversion, which needs divisions by 3^k.
- For integer radix conversion, O(M(n) log n) (Schönhage 1971; Knuth TAOCP 4.4 ex. 14; Brent–Zimmermann, *Modern
  Computer Arithmetic* §1.7) is still the best known bound. Bernstein's scaled remainder trees improve only the
  constant, and only for division-based conversion.
- I found no faster algorithm for Collatz-type parity vectors anywhere. "Consistent Collatz" (ais523, bbchallenge
  wiki, the algorithm referred to in the Sep 2025 thread) is the same D&C arranged as a stream. It keeps
  w_n = x_n mod m^f(n) and j_n = m^f(n)·x_n − r^f(n)·x_(n−f(n)), where f(n) is the largest power of 2 dividing n,
  and costs O(Σ f(n) log f(n)…) = O(M(n) log n). It does output every parity on the way. Note that its j at
  n = 2^46 has about 1.585·2^46 bits, so it is not a memory win.
- Tao (2019/2022) and Lagarias's surveys are distributional (Syracuse random variables mod 3^n) and contain
  nothing algorithmic.
- A provable dead end: the parity vector of 10 is not eventually periodic. A periodic vector would make some
  H^j(10) equal to a 2-adic periodic point, so H^(j+p)(10) = H^j(10). That is impossible because H(n) > n for
  n ≥ 2.

**Verdict.** No speedup.

### 2c. BBP-style digit extraction, (3/2)^N, Mahler

- With c = 10 − Σ e_i·2^i/3^(i+1) = 9.5083155098417066014…, we have x_n = ceil(c·(3/2)^n) (checked for n < 400).
  The reason: x_n − c·(3/2)^n = ½·Σ_(j≥0) (2/3)^(j+1)·e_(n+j) ∈ [0,1).
  - So e_N is the parity of ceil(c·(3/2)^N). This is Mahler's 3/2 setting: {c(3/2)^n} = 1 − tail.
  - It is the same series as in 2b: summed in R it gives 10 − c, summed in Z_2 it gives 10.
- Getting bit 0 of c·(3/2)^N needs c to 0.585N bits. By the series, that is e_0…e_N, so the approach is circular.
- A BBP formula needs a constant with known closed-form series coefficients (Bailey–Borwein–Plouffe 1997). The
  coefficients of c are the unknowns. Also, BBP extraction itself costs Θ(d log d) time; its gain is memory, not
  time. Even if a BBP analogue existed, it would save at most the log factor.
- The binary digits of (3/2)^N itself (those of 3^N) are easy:
  - low bits: 3^N mod 2^j,
  - top bits: from N·log2(3),
  - all bits: O(M(n)).

  The hardness comes entirely from the self-referential constant c.
- Known results on {(3/2)^n} and Z-numbers are existential or distributional: Mahler 1968; Flatto–Lagarias–
  Pollington 1995; Dubickas 2006–2009; Akiyama 2008. Dubickas, "On integer sequences generated by linear maps"
  (Glasgow Math. J., 2009), shows lim inf P(n)/n > 1 for the residue word of x ↦ ⌊3x/2⌋, so it is not Sturmian.
  Nothing rules out or provides an automaton-type shortcut, and nothing computational exists.

**Verdict.** No speedup, and no route to one.

### 2d. Rational base 3/2 (Akiyama–Frougny–Sakarovitch)

- AFS (Israel J. Math. 168 (2008) 53–91): every natural u has a unique representation u = Σ (a_i/2)(3/2)^i with
  a_i ∈ {0,1,2}. The digits come from repeated modified division (2u = 3u' + a).
- Connection to Hydra: for G(n) = ceil(3n/2), rep(G(n)) = rep(n) followed by the digit (n mod 2). So a G-orbit is
  a branch of the AFS tree, and its parities are the digits appended along it. Also H(n) = −G(−n), so the Hydra
  parities from 10 are the G-digits from −10; Frougny–Klouda (RAIRO ITA 46 (2012)) treat all of Z_p.
- So e_N is "the next base-3/2 digit of H^N(10)", which we only have if we already have the number. Converting
  between binary and base 3/2 in either direction has only the digit-by-digit algorithm (quadratic) or the same
  D&C at O(M(n) log n).
- L_(3/2) is not context-free, and Frougny–Klouda's transducers map between rational-base systems, not to base 2.
  Akiyama's θ(3/2) (UDT 3 (2008)) is itself defined by a Hydra-like orbit G_(i+1) = ⌊(3G_i+2)/2⌋, taken as
  given.

**Verdict.** The theory explains the problem well but gives no fast conversion. No speedup.

## 3. Best provable saving over the plain recursion

| Saving | Time | Peak memory | Status |
|---|---|---|---|
| Only the last bit is needed (truncation, `hydra_trunc.c`) | −5..13% at 2^26–2^30; ~−3% at 2^46.7 (extrapolated, O(1/log N)) | −32% (measured 2^28, 2^30; constant ratio) | proved and measured |
| Reuse the transform of 3^k across all N/k nodes of a level, and for both products of a node | ≤ 1/3 of the FFT transform work, so ≤ 1.5× on the multiplication-dominated part | none | standard, but not available through GMP mpz (needs a custom or FLINT-style FFT with cached transforms); not measured |
| Asymptotic (o(M(N) log N)) | none found, none known | — | would imply a new rational-base conversion method; the integer analogue has been open for about 50 years |

**Bottom line for the estimate.** Time stays at whatever the best implementation of the plain recursion gives,
minus a few percent. Peak memory drops by about a third if the parity-only (truncated) recursion is used.
