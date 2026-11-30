# Busy Beaver results, with proofs

Results from the [Busy Beaver Challenge](https://bbchallenge.org) community's open questions. AI agents (Claude Opus) did the work, starting from [bbchallenge-corpus](https://github.com/Yeyito777/bbchallenge-corpus). All code was written by AI and has not yet been reviewed by a human. Please check it rather than trust it: each folder says how.

| Folder | Result | Checked by |
|---|---|---|
| [`wang-tiles/`](wang-tiles/README.md) | BB_WT(5) = 6, BB_WT(6) = 8, BB_WT(7) = 16, BB_WT(8) ≥ 17 | Rocq proof, standalone certificate checkers, separate searches |
| [`bbminus-2x4/`](bbminus-2x4/README.md) | BB^-(2,4) ≤ 1,845,977 < BB(2,4), on tape `110[1]011` | Rocq proof adapted from Coq-BB5, independent Go and Python check |
| [`bb6-holdout/`](bb6-holdout/README.md) | `1RB0LF_1RC1RA_0RD0RB_1LE---_0LA1LE_1RD1LA` halts in about 6.45×10^78 steps | Closed Rocq proofs in the kernel of `halts tm c0` and of the exact step count; also an extracted checker and a C traversal |
| [`bb6-holdout-2/`](bb6-holdout-2/README.md) | `1RB---_0RC0RD_1LD1RB_0LE0LC_1RA0LF_1LD1LE` halts in about 8.31×10^41 steps | Closed Rocq proof of `halts tm c0` in the kernel; step count from two independent counters |
| [`bb6-hydra-point/`](bb6-hydra-point/README.md) | The BB(6) cryptid `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` halts: `H^m(10)` is odd for m = 114,817,814,715,809 | Closed Rocq proofs that the bit decides halting and that the run's checked identities give the bit; a 94-hour computation with an end-to-end certificate checked modulo 4 random primes (false accept < 2.7×10⁻¹⁷) |
| [`bb6-reductions/g16/`](bb6-reductions/g16/README.md) | 16 BB(6) holdouts each halt iff one explicit orbit has a top event with P+2 a power of 2. **Settles none of them** | Rocq, both directions, no axioms |
| [`bb6-cryptids/`](bb6-cryptids/README.md) | Which conjecture would settle each of the 19 listed BB(6) cryptid entries, and the Hydra Density Conjecture with its weaker forms ([PDF](bb6-cryptids/hydra-density.pdf)). **Settles none of them** | Two short lemmas proved in the text; not reviewed |

## Large files

Certificates and logs are not in the tree. They are attached to four releases, [v1](https://github.com/Yeyito777/bbchallenge-discoveries/releases/tag/v1) (Wang tiles, BB^-), [v2](https://github.com/Yeyito777/bbchallenge-discoveries/releases/tag/v2) (BB(6)), [v3](https://github.com/Yeyito777/bbchallenge-discoveries/releases/tag/v3) (BB(6) logs) and [v4](https://github.com/Yeyito777/bbchallenge-discoveries/releases/tag/v4) (the hydra point), listed in [`ASSETS.md`](ASSETS.md) with their checksums. Each archive unpacks in place from the top of the repository:

```sh
gh release download TAG --repo Yeyito777/bbchallenge-discoveries
sha256sum -c SHA256SUMS
tar --zstd -xf ASSET.tar.zst -C .
```

## Layout

Each folder keeps the names the original write-ups use, so their relative paths work. `RESULT.md`, `VERIFY.md` and `ROCQ.md` are those write-ups, with a note at the top where a later proof has overtaken them. Check logs cited in them are in the `evidence-logs`, `evidence-logs-bb6` and `evidence-logs-v3` assets.

## Licence

Everything in this repository, code, proofs, data and certificates alike, including the release assets, is under the MIT licence: [`LICENSE`](LICENSE), Copyright (c) 2026 Yeyito (https://github.com/Yeyito777).

Code that derives from other projects keeps their notices, and ours sits alongside them:

- `bbminus-2x4/rocq/BBminus2x4/` adapts Coq-BB5 by mxdys et al. `LICENSE` there is Coq-BB5's MIT notice, unchanged; `LICENSE.Yeyito` covers our changes. `bbminus-2x4/rocq/upstream/` is Coq-BB5's own files with its notice. `bbminus-2x4/rocq/explore/` reuses the same deciders under the same notices.
- `bb6-holdout/rocq/bb6/busycoq/`, `bb6-holdout/rocq/bb6-fast/base/busycoq/`, `bb6-holdout-2/kernel/busycoq/` and `bb6-reductions/g16/rocq/busycoq/` are subsets of busycoq, each with its `LICENSE` and `LICENSE-LibTactics`, both MIT.

Short quotes from the bbchallenge wiki stay CC BY 4.0, by its contributors.
