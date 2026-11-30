# BB(6) cryptids: which conjecture settles which

**[hydra-density.pdf](hydra-density.pdf)** (7 pages, LaTeX source in [`hydra-density.tex`](hydra-density.tex)).

**This settles no machine.** It is a map of what would settle each one.

- **The Hydra Density Conjecture.** Iterate H(n) = ⌊3n/2⌋ from a fixed integer. Past an explicit N₀, the share of odd values stays between δ and 1−δ.
  - With δ > 1/3 and N₀ inside the simulated range, it proves that Antihydra, the BB(6) Hydra variant and Hydra (BB(2,5)) never halt.
  - Its base-4/3 form covers the two BB(6) 4/3 random walks, Bigfoot (BB(3,3)) and the Bonus Cryptid (BB(2,5)).
- **A ladder of weaker statements.** Each rung says what it proves about the cryptids or why it is a stepping stone, from the known c·log n bound up to the Andrieu–Eliahou–Vivion equidistribution conjecture.
- **Two elementary facts, with proofs.**
  - Odd and even runs of the orbit have lengths v₂(x−1) and v₂(x).
  - Two-place identity: the parity word sums to x₀ in ℤ₂ and to x₀ − c in ℝ, with x_n = ⌈c(3/2)^n⌉.
- **A one-page table of all 19 listed BB(6) cryptid entries** (37 machines with equivalents), grouped by the statement that would settle each, strongest first:
  - sparse-index digit control;
  - every pattern occurs;
  - the density bound;
  - exact power-of-2 avoidance;
  - fast digit extraction;
  - brute computation, where the [hydra point](../bb6-hydra-point/README.md) sits, solved;
  - no known problem.

Machine rules, frontiers and distances are from the machines' pages on [wiki.bbchallenge.org](https://wiki.bbchallenge.org/wiki/Cryptids) (retrieved 30 Nov 2026). We rechecked two distances that the wiki's "Machines at the Edge" page states differently:
- `1RB1LE_0LC0LB…` is about 10^1137 iterations out (its reset value has 1139 digits).
- `1RB0LC_0LC0RF…` is about 2^1481 ≈ 10^446 iterations out.

Written with AI assistance (Claude Opus) and not yet reviewed by a human mathematician. The proofs in it are short; please check them.

Build: `pdflatex hydra-density.tex` (twice).
