# Proof lane log

## 2026-11-11

**Goal.** A Rocq proof (Coq 8.20.1) of: if `H^m(10)` is odd, `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` halts
from the blank tape, using `H`, `Hn`, `m` from `breakthrough/rocq/Certificate.v` and busycoq's semantics.

**Read first.** `README.md`, `BRIEF.md`, `FINDINGS.md`, `check/rules_check.py`, `math/tm_sim.py`, `math/REPORT.md`
section 1, the wiki page of the machine (public corpus), rwst's Lean file (private corpus; read for orientation
only, nothing copied), busycoq `TM.v`, `Individual.v`, `Individual62.v`, and the holdout proof in
`../../bb6-holdout/rocq/bb6/` (its `Rules.v` and `Statement.v` show how this repo states a single machine's halt).

**Machine dynamics, by tracing in Python** (a throwaway run-length tracer, not kept). From
A(a, k+9) = `0^inf 1^a (01)^k 0 A> 0^inf`:
- 3 steps: `1^a (01)^k A> 0 11`.
- Inner pass (verified by hand on the trace, then in Rocq): `X 0101 A> 0 1^(2s+2)` becomes `X A> 0 1^(2s+8)`.
  Two `01` pairs are eaten and six 1s appear: this is the 3/2. A writes 1, B/D step back, E/A zigzag right over the
  1s, E and F write at the right end, D/B zigzag left turning `01` into `11`, and B, C put A on the next pair.
- After floor(k/2) passes, 0 or 1 pair is left (the parity of k). The end phase zigzags right and left once or twice
  more and eats ones from the `1^a` block: 4 of them when a >= 4, giving A(a-4, H(k+9)). With a < 4 the head falls
  off the block: a = 2 always reaches C on a blank (halt); a = 1 with k odd and a = 3 run F to the right end and
  build `1^c 010 A>`, i.e. A(c, 10).

**Rocq, step by step** (all compiles on whale, a few seconds each, in a temp dir):
1. Built the busycoq subset (13 files, copied from the holdout folder) in a temp dir: 12 s.
2. Shift lemmas `Sh_A`, `Sh_E`, `Sh_F`, `Sh_B` with busycoq's `shift_rule` tactic: first try.
3. Inner pass `I1`: `execute` ran past the target (it only stops on syntactic equality). Wrote `cexec`, which tries
   at each step to close the goal after normalising tape expressions (`teq`: move concrete 1s out of `[1;1]^^n`,
   rotate `[0;1]^^n *> 0` to `0 >> [1;0]^^n`, shift `1 0` out of `[1;0]^^n`). Then `I1` went through.
4. Left-moving sweeps: stating them so they start in state B (`l <* [1;0]^^t <{{B}} r`) matches the stuck
   configuration busycoq's `step` leaves behind (`tl`/`hd` of a power), so `follow` unifies without help.
5. End phases `End4E`, `End4O` (a >= 4), `End2E`, `End2O` (halts), `End1O`, `End3E`, `End3O` (resets): each is
   `cexec` plus 2 to 6 `follow`s. The halting ones run to a configuration with no transition and check `halted`.
6. Whole rules (`RuleE`, `RuleO`, `Rule1`, `Rule3E`, `Rule3O`, `Rule2`), `A0_A1` (A(0, k+1) and A(1, k) are equal
   streams) and `start` (blank tape to A(1,10) by execution). `Machine.v`: about 9 s.
7. Z level (`HydraPoint.v`): `AZ a n` = A(a, n) for n >= 9, `BZ c` = A(c, 10), the +4 rule over Z with
   `H n = 3n/2`, `round j` by induction on j, the resets, the chain, the last round, the theorem.
   - `lia` does not do `3 * (2i+9) / 2 = 3i+13` alone ("Cannot find witness"); adding `Z.div_mod` and
     `Z.mod_pos_bound` for that term (as Certificate.v does) fixes it.
   - `lia` proves `Z.to_nat 459271258863235 = 3 + 4 * (Z.to_nat 114817814715809 - 1)` instantly, symbolically.
   - Name clash: `Local Notation H := Certificate.H` collides with hypothesis names that `pose proof` invents.
     Used `Certificate.H` in full.

**Three hangs, all from m being evaluated in unary** (each killed within 60 s; none ran long):
- `rewrite <- m_eq` with `m_eq : m = S (m - 1)`: rewrite tries to unify `S (m - 1)` with every subterm headed by
  `S`, including the numeral `1`, which forces `m - 1` to normal form. Replaced by
  `f_equal (fun k => Hn k 10) m_eq`, which needs no unification against other subterms.
- A `lia` whose context held `Z.odd (Hn m 10) = true` and `Z.odd (H (Hn (m-1) 10)) = true` did not finish (cause not
  pinned down; probably its preprocessing compared the two atoms by conversion). Moved the bound into a lemma
  (`Hge`) with a clean context and cleared the hypothesis on `Hn m 10` before the chain.
- `discriminate` on a leftover `0 <= Hn (m-1) 10` (my mistake) evaluates `Hn (m-1) 10`. Replaced by `Hge10`.
Rule kept: no tactic that computes or unifies up to conversion may see `m` next to a numeral; facts about m come
only from `lia` on Z literals and from explicit terms.

**Result.** `hydra_point_halts : Z.odd (Hn m 10) = true -> halts tm c0`, plus `hydra_point_halts_str` with
`TM_from_str "1RB1RE_..."`. `Print Assumptions`: "Closed under the global context" for both. Clean build with
`proof/build.sh` (temp dir, removed on exit): 21.6 s on whale (busycoq 12 s, Certificate.v 1.5 s, Machine.v 8 s,
HydraPoint.v 1 s).

**Mutation check.** Changed F's 1-transition from `1RF` to `0RF` in a temp copy: the build fails in `Sh_F`
("Attempt to save an incomplete proof"). So the proof really depends on the transition table.

**Verdict.** Done. No `Admitted`, no axioms.
