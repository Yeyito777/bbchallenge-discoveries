# `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` halts: the hydra point

**Result.** This BB(6) cryptid halts from the blank tape. It is one of the wiki's "Cryptids at the Edge"
(Racheline's Hydra-like machines, July 2024).

| | |
|---|---|
| Machine | `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` |
| Decided by | the parity of `H^m(10)`, `H(n) = floor(3n/2)`, `m = 114,817,814,715,809`: odd means it halts |
| Computed | `H^m(10) mod 2^64 = 0x09fe79b53711fae7`, **odd** |
| Proof that the bit decides halting | Rocq, closed, no axioms: `hydra_point_halts` |
| Proof that the run's checked identities give that bit | Rocq, closed, no axioms: `hydra_point_from_run` |
| Check of the computation | an end-to-end certificate over all 114,817,814,715,809 steps, in 16 segments, verified modulo 4 random 61-bit primes. A false run passes with probability below 2.7×10⁻¹⁷. |
| The run | 94 hours on one AWS `i8ge.48xlarge` (192 cores, 1.5 TB RAM, 16 NVMe drives), Nov 25–29 2026, about $295 |

To our knowledge no listed cryptid had been settled before.

## Read

- [`PROOF.md`](PROOF.md): why this proves the machine halts. It covers the theorems, how the run established each
  hypothesis, the error bound, and exactly what is trusted.
- [`METHOD.md`](METHOD.md): how the number was computed. It covers the mathematics, the engine, the machine and the
  run hour by hour, including the four stops and the move to a second machine.
- [`VERIFY.md`](VERIFY.md): the commands to check each piece, from 30 seconds for the proofs to 4 days for the full
  computation.

## Check in one minute

```sh
research/proof/build.sh          # Rocq 8.20.1: four "Closed under the global context"
python3 -I run/check_run.py      # the run's evidence and the error bound: "ALL CHECKS PASSED"
```

## Layout

| Path | Contents |
|---|---|
| `run/` | The result, the engine's certificate log, the run command, the segment table and the check script |
| `engine/` | The program that ran, at the commit that ran, with its history and runbooks |
| `research/proof/` | `Machine.v`, `HydraPoint.v` (the bit decides halting), `Run.v` (the run's check gives the bit) |
| `research/breakthrough/` | `Certificate.v` (the certificate theorems), `cert/` (the checker), the certificate's design |
| `research/` | Three weeks of research lanes: checks of the reduction, literature, math, hardware, speed work |
| `infra/` | AWS launch, monitoring, checkpoint copy and restore scripts |

The full chain log of the second machine and the git history of every engine branch are attached to release
[v4](https://github.com/Yeyito777/bbchallenge-discoveries/releases/tag/v4); see [`../ASSETS.md`](../ASSETS.md).

The work was done by AI agents (Claude), like the rest of this repository. No human has reviewed it yet. The
Rocq theorems need no trust in that. The computation is trusted as far as PROOF.md section 5 says, and no further.
