# Proof lane: from the bit to the halt, in Rocq

**Status: done.** A closed Rocq theorem (Coq 8.20.1, no axioms) that if `H^m(10)` is odd, the machine
`1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` halts from the blank tape. If the bit is even, nothing is claimed.

## The theorem

From `proof/rocq/HydraPoint.v`:

```coq
Theorem hydra_point_halts : Z.odd (Certificate.Hn Certificate.m 10) = true -> halts tm c0.

Corollary hydra_point_halts_str :
  Z.odd (Certificate.Hn Certificate.m 10) = true ->
  halts (TM_from_str "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"%string) c0.
```

`Print Assumptions` on both: `Closed under the global context`.

What the names mean:
- `Certificate.H`, `Certificate.Hn`, `Certificate.m` are those of `breakthrough/rocq/Certificate.v`, which is
  required, not copied: `H x = 3 * x / 2` on Z, `Hn n x = H^n(x)`, `m = Z.to_nat 114817814715809`. So this theorem
  and the certificate theorems there talk about the same `Hn m 10`.
- `halts`, `c0` and the step relation are busycoq's (`TM.v`, the subset in `../../bb6-holdout/rocq/bb6/busycoq`,
  from ccz181078/busycoq branch BB6, MIT): `halts tm c = exists n, exists c', c -[tm]->> n / c' /\ halted tm c'`,
  where `halted` means the (state, symbol) pair has no transition; `c0` is state A on the all-zero tape. These are
  the same definitions as the holdout proof's `halts tm c0` (`bb6-holdout/rocq/bb6/theories/Statement.v`).
- `tm` is `TM_from_str "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"` (busycoq's parser, `Individual62.v`),
  evaluated once; `Machine.tm_def` and `Machine.tm_str` check that it is that machine.

## What is proved, and how

| Part | Where |
|---|---|
| The blank tape reaches A(1,10) | `Machine.start` (15 steps, by execution) |
| Shift rules: A/E, E/A and F sweep right over `11` blocks, B/D sweep left over `01` blocks | `Machine.Sh_*` |
| Inner pass: `X 0101 A> 0 1^(2s+2)` reaches `X A> 0 1^(2s+8)` | `Machine.I1`, iterated in `Loop` |
| End of an H step for each counter value 1, 2, 3, >= 4 and each parity of the pair count | `Machine.End*` |
| Racheline's rules (below) | `Machine.Rule*`, `HydraPoint.rule4`, `reset1`, `reset3`, `halt2` |
| A(0,n) and A(1,n-1) are the same tape (equal streams) | `Machine.A0_A1`, `HydraPoint.AZ0` |
| j applications of the +4 rule, for any j: A(a+4j, n) reaches A(a, H^j(n)) | `HydraPoint.round` |
| The chain B(1) -> B(7) -> B(24) -> B(301) -> B(459271258863235) | `HydraPoint.round1` .. `round4` |
| B(4m-1) -> B(2 H^m(10) - 20), m symbolic | `HydraPoint.round5` |
| B(2y-20) halts for odd y >= 10 (counter 2 mod 4, ends in A(2,_)) | `HydraPoint.round6` |

A(a, k+9) = `0^inf 1^a (01)^k 0 A> 0^inf` is `Machine.Acfg a k`; over Z, A(a, n) is `AZ a n` and B(c) = A(c, 10)
is `BZ c`. Rules proved (`n` is Racheline's index, k = n - 9 the number of `01` pairs):

```
A(a+4, 2n)   -> A(a, 3n)        A(a+4, 2n+1) -> A(a, 3n+1)     (together: A(a+4, n) -> A(a, H(n)))
A(1, 2n)     -> A(6n-23, 10)    A(2, n)      -> halt
A(3, 2n)     -> A(6n-20, 10)    A(3, 2n+1)   -> A(6n-18, 10)   (together: A(3, n) -> A(2 H(n) - 20, 10))
```

Racheline's A(0, 2n+1) -> A(6n-23, 10) is not needed as a separate rule: A(0, 2n+1) is A(1, 2n) as a tape.
The halting rules A(0, 2n) and A(1, 2n+1) are not needed either: the run does not use them.

The step count `m` is kept symbolic. The only facts about it are `m = S (m - 1)` and
`Z.to_nat 459271258863235 = 3 + 4 * (m - 1)`, both by `lia`, and the general `round` lemma is used with
`j := m - 1`. Small numbers are computed (`Hn 1 10 = 15`, `Hn 6 10 = 109`, `Hn 75 10 = 153090419621086` by
`vm_compute` on Z, instant). Counters are Z throughout and enter the tape only through `Z.to_nat`, which is
never evaluated for the large ones.

## Assumptions and trusted base

No axioms: `Print Assumptions` is empty for both theorems (busycoq's `Flip.v` imports functional extensionality,
but nothing used here depends on it). Trusted: Rocq's kernel, and that busycoq's `TM.v` says what it should (a
standard small-step semantics; the same file the holdout result is stated in). Not proved: an exact step count,
and anything about the even case.

## The run's check: `Run.v` (2026-11-29)

`Run.v` adds the last link, from what the run's final certificate check verified to the machine halting:

- `right_edge`: for any number of nodes D, any split points and any values, the low w bits of the result are
  `(o + sum_d 3^(n_d) q_d) mod 2^w`. Here o is the whole output of the last segment and `q_d` are the recorded high
  limbs of the right-edge inputs, given that each segment's output is H of its input, each segment starts from the
  previous one's output cut to the right length, and the last segment's input is that output cut to `n_D + w` bits.
- `hydra_point_from_run`: at the run's start, `H^33(10) = 6153400` and `m - 33` steps, with the segment identities
  in the certificate form of `Certificate.v`. If the assembled low limb equals `0x09fe79b53711fae7`, then
  `H^m(10) mod 2^64` is that number and `halts tm c0`.

`Print Assumptions` on both: `Closed under the global context`. The step count is never evaluated (`start_small`
shows `6153400 < 2^(m-33)` by monotonicity of powers; a `change` or `lia` that meets `Z.to_nat 114817814715776`
evaluates it in unary). See [`../../PROOF.md`](../../PROOF.md) for how the run established each hypothesis.

## How to build

```
proof/build.sh        # needs coqc 8.20.1 on PATH; about 30 s on whale (Run.v included)
```

It copies the 13 busycoq files, `breakthrough/rocq/Certificate.v` and `proof/rocq/*.v` into a temporary directory,
compiles them there (busycoq 12 s, Certificate.v 1.5 s, Machine.v 8 s, HydraPoint.v 1 s), prints the two
`Print Assumptions` results and deletes the directory. Nothing is written to the source folders.

## Notes on the reduction

- **Parity indexing.** Racheline's rules are stated in n, where A(m, n) has n - 9 pairs. The parity that decides
  the end of a step is that of the pair count, which is the opposite of n's. Easy to get wrong in either direction;
  every rule above was checked against the raw machine in Rocq, so the statements are right as written.
- **No hidden side conditions.** The rules need n >= 9 (at least zero pairs), which holds along the run because
  H^j(10) >= 10. The inner pass needs at least two 1s to its right, which the 3-step start always provides. The
  counter-1 reset needs n even (k odd); the run only reaches A(1, even): B(1) starts at A(1,10), B(24) ends at
  A(0,109) = A(1,108), and B(301) ends at A(1, H^75(10)) with H^75(10) = 153090419621086 even.
- **The last round** needs H^m(10) >= 11 to write the counter 2 H^m(10) - 20 as 2 + 4j with j >= 0; this follows
  from H^j(10) >= 10 and oddness.
- **Proof engineering hazard.** Any tactic that compares a term containing `m` with a numeral up to conversion
  (a `rewrite` of `S (m - 1)`, `discriminate` on `0 <= Hn (m-1) 10`, one `lia` call) tries to evaluate m in unary
  and never returns. Three such hangs happened while writing the proof (`LOG.md`); the final scripts avoid them,
  and the whole build takes 22 s.
