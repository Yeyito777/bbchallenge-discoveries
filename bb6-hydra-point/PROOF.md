# Why `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` halts

This page is the argument. [`METHOD.md`](METHOD.md) describes how the number was computed, and [`VERIFY.md`](VERIFY.md)
gives the commands to check every step below.

## 1. The claim

The six-state machine `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF`, started on the blank tape, halts.

It is one of the BB(6) "cryptids" on the bbchallenge wiki (Racheline's Hydra-like machines). Its run follows
Racheline's rules. After four rounds it reaches a fifth round whose outcome is decided by a single bit:
it halts if and only if `H^m(10)` is odd, where

- `H(n) = floor(3n/2)`, and
- `m = 114,817,814,715,809`.

We computed that bit. **`H^m(10)` is odd.** Its lowest 64 bits are `0x09fe79b53711fae7`.

## 2. The chain of reasoning

```
  machine halts
      ^   Rocq: HydraPoint.hydra_point_halts            (proved, no axioms)
  H^m(10) is odd
      ^   Rocq: Run.hydra_point_from_run                 (proved, no axioms)
  H^m(10) mod 2^64 = 0x09fe79b53711fae7
      ^   hypotheses of hydra_point_from_run: integer identities about the run's numbers
  the run: every identity checked modulo 4 random 61-bit primes, all checks passed
      ^   error bound (section 4): a false identity passes with probability < 2.7e-17
```

The top two arrows are machine-checked theorems. The bottom arrow is a computation. It is not a proof term, and
it cannot be one (section 6), but it is a computation whose output is checked against identities proved in Rocq.

## 3. The theorems (Rocq 8.20.1, all closed: `Print Assumptions` reports no axioms)

### 3.1 The bit decides halting: `research/proof/rocq/HydraPoint.v`, `Machine.v`

```coq
Theorem hydra_point_halts : Z.odd (Certificate.Hn Certificate.m 10) = true -> halts tm c0.
Corollary hydra_point_halts_str : Z.odd (Certificate.Hn Certificate.m 10) = true ->
  halts (TM_from_str "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"%string) c0.
```

- `halts`, `c0` and the step relation are busycoq's (`TM.v`, the same files the repository's BB(6) holdout
  proofs use).
- `Machine.v` proves Racheline's rules from the raw transition table: the shift rules, the inner pass, the
  end of a step for each counter value and parity, and the reset and halt rules.
- `HydraPoint.v` chains the rounds `B(1) -> B(7) -> B(24) -> B(301) -> B(459271258863235) -> B(2 H^m(10) - 20)`.
  It shows that the last configuration halts when `H^m(10)` is odd.
- The step count m is a symbol throughout and is never computed.
- Details: [`research/proof/REPORT.md`](research/proof/REPORT.md).

### 3.2 A certificate pins down a run: `research/breakthrough/rocq/Certificate.v`

For a run of N steps from x₀, the parity bits `e_i` and the end value X satisfy one integer identity:

$$2^N X + \sum_{i<N} e_i\, 2^i\, 3^{N-1-i} = 3^N x_0 .$$

- **`certificate`:** any bits in {0,1} and any integer X that satisfy it are the true parities, and
  `X = H^N(x₀)`. Nothing about how they were produced is assumed.
- **`log_certificate`:** the same for the form the checker sums, a list of leaf inputs. Each leaf adds
  `3^K R − 2^K H^K(R)`.
- **`halving`:** `H^k(2^k q + r) = 3^k q + H^k(r)`. This is the identity the engine's whole recursion is built on.
- **`locality`:** `H^k(x) mod 2^w` depends only on `x mod 2^(k+w)`. This is why a run may carry only the low bits
  of a value.
- **`bad_primes_bound`:** if k distinct primes, each at least `2^b`, all divide `D ≠ 0`, then `2^(bk) ≤ |D|`.
- **`start_value`, `hydra_point_start`:** `H^33(10) = 6153400`, and `H^m(10) = H^(m−33)(6153400)`.

### 3.3 The run's final check is sound: `research/proof/rocq/Run.v` (new with this result)

The engine computed only the low 64 bits of the final value (option `-b 1`). It never held `H^m(10)` itself, a
number of about 2×10¹³ digits. So the certificate cannot be checked once against the final value, as in 3.2.
Instead, the run is cut into **segments**, each ending in a number the engine keeps whole.

The cut follows the right edge of the engine's recursion. Node d (d = 0, …, D−1) has an input y_d and n_d steps.
The engine splits the input as `y_d = 2^(n_d)·Y + r_d`, so that by `halving`
`H^(n_d)(y_d) = 3^(n_d)·Y + H^(n_d)(r_d)`.

- **Recorded high limb:** only `Y mod 2^64` matters for the final low bits. That is a 64-bit number `q_d`, which
  the engine records.
- **Segment:** the first a_d steps of `H^(n_d)(r_d)` form a certificate segment. It runs from `r_d` to a whole
  number `c_d`.
- **Next node:** the remaining `n_(d+1) = n_d − a_d` steps are node d+1, whose input is `c_d`.
- **Last segment:** at the last node, the final `n_D` steps run whole, from `c_(D−1)` cut to its low `n_D + 64`
  bits, to a number `o`.

The final low limb is then `(o + Σ_d 3^(n_d)·q_d) mod 2^64`. `Run.v` proves this exactly:

```coq
Theorem right_edge : (* inside Section RightEdge, for any D, splits and values *)
  Hn (n 0) y0 mod 2 ^ w = (o + qsum n q 0 D) mod 2 ^ w.

Theorem hydra_point_from_run :
  forall (D : nat) (n a : nat -> nat) (r c q : nat -> Z) (z o : Z) (e : nat -> nat -> Z) (elast : nat -> Z),
  (1 <= D)%nat ->
  n 0%nat = m_long ->                                                     (* m - 33 steps *)
  (forall d, (d < D)%nat -> n d = (a d + n (S d))%nat) ->                 (* the segments tile the run *)
  r 0%nat = 6153400 ->                                                    (* H^33(10) *)
  q 0%nat = 0 ->
  (forall d, (d < D)%nat ->                                               (* segment certificates *)
     (forall i, (i < a d)%nat -> e d i = 0 \/ e d i = 1) /\
     2 ^ Z.of_nat (a d) * c d + BS (a d) (e d) = 3 ^ Z.of_nat (a d) * r d) ->
  (forall d, (S d < D)%nat -> r (S d) = c d mod 2 ^ Z.of_nat (n (S d))) ->  (* segment links *)
  (forall d, (S d < D)%nat ->                                             (* the recorded high limbs *)
     q (S d) = (c d / 2 ^ Z.of_nat (n (S d))) mod 2 ^ 64) ->
  z = c (D - 1)%nat mod 2 ^ Z.of_nat (n D + 64) ->                        (* last segment's input *)
  (forall i, (i < n D)%nat -> elast i = 0 \/ elast i = 1) ->              (* last segment certificate *)
  2 ^ Z.of_nat (n D) * o + BS (n D) elast = 3 ^ Z.of_nat (n D) * z ->
  (o + qsum n q 0 D) mod 2 ^ 64 = low_limb ->                             (* the final assembly *)
  Hn m 10 mod 2 ^ 64 = low_limb /\ halts tm c0.
```

`low_limb` is `0x09fe79b53711fae7`, which is odd. All of D, the split points and the numbers are variables, so the
theorem holds for whatever the run actually had. The step count is never evaluated.

## 4. How the run established each hypothesis

The run had D = 15 nodes on the right edge, giving 16 segments. The engine's final check is `dcert_final` in
[`engine/dlevel.c`](engine/dlevel.c). It printed

```
certificate: OK (114817814715809 steps: the first 33 by the checker, 114817814715776 certified, 16 segments,
28031693046 leaves, 3 checker threads, chain waited 0 times, residues 2465.6 s, final 0.0 s)
```

| Hypothesis | How the run established it | Kind |
|---|---|---|
| `n 0 = m − 33` and the tiling | The recursion's structure. The final check also adds up the segments' step counts (= 64·K of the root) and checks each segment's leaf sum covers exactly its steps. [`run/check_run.py`](run/check_run.py) re-adds them from the log. | exact |
| `r 0 = 6153400` | The checker computes the first 33 steps itself (`cert_start`) and compares with the engine's stored start. `start_value` proves the number in Rocq. | exact |
| `q 0 = 0` | The root's input, 6153400, is shorter than its step count, so the root has no high part. Proved in `Run.v` (`start_small`). | exact |
| segment identities | Checker threads recomputed the parities of every one of the 28,031,693,046 leaves (4,096 steps each) from the leaf's logged input, using their own code (`cert.c`). They never read the engine's leaf result. They summed the leaves in the `log_certificate` form. Each segment's identity was then checked modulo 4 random primes. | modulo primes |
| links | The residues of each segment's input were compared with those of the previous segment's output, cut to the right length. | modulo primes |
| last segment input `z` | Same as the links, with the cut at `n_D + 64` bits. | modulo primes |
| `q (S d)` | 15 numbers of 64 bits, copied by the engine from the segment output `c_d` at the node's split (manifest line `Q`). | copied (see 5) |
| final assembly | `dcert_final` computes `(o + Σ 3^(n_d) q_d) mod 2^64` exactly with GMP and compares it with the result's low limb. That limb is [`run/result.bin`](run/result.bin). | exact |

**The primes.** At the start of the run, `cert_random_primes` drew 4 distinct primes uniformly from the primes in
[2^60, 2^61), using `/dev/urandom`. They were stored in the checkpoint manifest and reused on every resume. They are
2024463133836111041, 2198926310654678881, 2116452281007334679 and 1375170188922835069.

**The bound.** Suppose an identity checked by the run is false.
- Its two sides then differ by an integer `D ≠ 0` with `log2|D|` below about `1.585·S + (input bits)`.
- By `bad_primes_bound` with b = 60, at most `log2|D| / 60` primes in the range can divide D.
- There are at least 2.74×10¹⁶ primes in [2^60, 2^61), by Dusart's bounds on π(x).
- So four primes drawn without replacement all hide the error with probability at most `(log2|D| / 60 / 2.74e16)^4`.

Summed over the 16 segment checks and 15 link checks, this gives

$$P(\text{a false run is accepted}) < 2.7 \times 10^{-17}.$$

`run/check_run.py` computes this bound segment by segment. The largest terms come from the first two segments,
1.1×10⁻¹⁷ and 1.5×10⁻¹⁷. The bound assumes only that the numbers the engine produced do not depend on the four
primes. The engine's arithmetic never uses them; only the checker's residue code does.

**The first segment, re-checked.** The first segment, r0, covers half the run, 57,408,907,357,568 steps. Its check
ran on the first machine, before that machine was replaced (METHOD.md, section 5), and that machine's log was lost
with it. The check's record survived in the checkpoint manifest, which was copied off the box to S3 and restored onto
the second machine. That record holds the segment's leaf sums and the residues of its input and output. Three things
re-checked it:
- the second machine's final check, which redoes every segment's check from the records;
- [`run/check_run.py`](run/check_run.py), which redoes it in Python from [`run/manifest.txt`](run/manifest.txt);
- the original line, which survives in our session transcript:
  `certificate segment r0: OK (57408907357568 steps, 4.20 TB out in 13 addends, residues 279.7 s)`.

## 5. What is trusted, and what is not proved

**Machine-checked:** every statement in section 3.

**Trusted:**

1. **Rocq's kernel**, and busycoq's `TM.v` meaning what it says: a standard small-step semantics, the same file
   the repository's other BB(6) results are stated in.
2. **The checker, `cert.c` (266 lines, plain C).** This covers its leaf recomputation, its sums modulo the primes,
   and its residue code. It is independent of the engine's arithmetic: it shares no code with the engine's leaf
   kernels, FFT multiplication or disk layer. It was tested in several ways:
   - against bit-by-bit iteration on 928 leaf cases;
   - inside the engine on 117 runs whose outputs matched an independent reference program;
   - on 43 injected engine faults, all caught;
   - on the run box before the run: 48 true runs accepted, 22 injected faults caught with none missed, and 4 of 4
     kill-and-resume runs accepted.
3. **The hardware and compiler** that ran the checker, during the run. A hardware fault in the engine is what the
   certificate catches. A fault in the checker that made a false identity look true would have to produce, by
   chance, residues matching modulo four unknown primes.
4. **The 15 recorded high limbs `q_d`.**
   - The engine reads each from a number whose residues the certificate checks (the segment output `c_d`). Then it
     writes the 64 bits into the manifest. The copy itself is not covered by the identity.
   - The engine protects it in two ways. Each stored number carries its own 61-bit residue, which is checked on
     every read and on every resume: 0 bad entries on each of the seven resumes. And the final low limb is computed twice:
     once through the engine's real product and add path, which also consumes `q_d`, and once from the recorded
     `q_d`. The two agreed.
   - An undetected error here would need a corrupted copy of a 64-bit word that both paths read identically.
   - This is the one step of the run not covered by the probability bound of section 4.
5. **The randomness of the primes** (`/dev/urandom` on an AWS Graviton4 instance running Ubuntu 24.04).

**Not proved, and why it cannot be.** No proof assistant can replay 1.1×10¹⁴ steps on numbers of up to 6 TB.
Proving the engine correct is not practical either: about 12,000 lines of C (with a modified copy of FLINT's FFT multiply), hand-written
assembly, thread teams and direct disk I/O. The certificate makes neither necessary. What has to be believed is
only that a 266-line checker ran correctly. Even if it had not, a wrong result would have to pass four independent
random modular checks.

**Not done:** a second, independent run. The certificate was chosen instead of a second run: it checks the run
independently of the engine's code, for a fraction of the compute. A second run would only repeat the same engine.

## 6. If you want to re-derive it independently

- The theorems: [`VERIFY.md`](VERIFY.md), section 1. They build in about 30 s.
- The evidence and the bound: `python3 -I run/check_run.py`.
- The computation: about 94 hours and about $300 on one AWS `i8ge.48xlarge`. [`VERIFY.md`](VERIFY.md), section 4,
  gives the commands. An independent implementation would need only `halving` and an FFT multiply. The reference
  programs in [`engine/ref/`](engine/ref/) and [`research/naive/`](research/naive/) compute the same function at
  small sizes.
