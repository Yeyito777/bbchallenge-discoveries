# Hydra point

This folder is our knowledge base for this computation (it lives in the discoveries repo under
`bb6-hydra-point/research/`). Read `README.md` (how to log) and `FINDINGS.md` (what is known and ruled out) first.

Decide one bit: is `H^m(10)` odd, where `H(n) = floor(3n/2)` and `m = 114,817,814,715,809`?

If it is odd, the BB(6) machine `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` provably halts. It is on the wiki's
official cryptid list ("Cryptids at the Edge", Racheline, Jul 2024, probviously halting), and no listed cryptid has
ever been settled. If it is even, the machine goes into a round that is out of reach and stays open. Under the usual
randomness assumption the odds are 50/50.

Equivalent form (Katelyn, Aug 2025): halts iff `H^(m-1)(10) mod 4` is 1 or 2.

## What is already established

- The reduction is from Racheline's rules on the wiki page of the machine (formalized in Lean by rwst:
  github.com/rwst/bbchallenge, folder of the machine). `check/rules_check.py` replays the rules: rounds
  1 -> 7 -> 24 -> 301 -> 459,271,258,863,235, then `B(4m-1) -> B(2*H^m(10) - 20)` with m = 114,817,814,715,809,
  and the next counter is 2 mod 4 (the halting class) exactly when `H^m(10)` is odd. `H^75(10) = 153090419621086` as on the wiki.
- The halving identity, valid for every r >= 0: `H^k(2^k q + r) = 3^k q + H^k(r)`, and `H^k = H^(k-j) o H^j`.
- Scale: `H^m(10)` has about 6.72e13 bits (8.4 TB, 2.02e13 decimal digits). m is about 2^46.71.
- Community record: 2^38 steps, about 30 h on one core and 128 GB (tjligocki, C port of Shawn Ligocki's
  `hydra_fast.py`, Sep 2025). GMP's mpz stores the limb count in a 32-bit int, so one mpz caps at 2^38 bits (34 GB);
  the mpn layer has no such cap. burn-hydra (archbirdplus/burn-hydra, OpenMPI, blocks plus carries, no checkpoints)
  did 2^30 steps in 35 s on 6 processes. Laturas/sisyphus_tm_accelerator is Katelyn's C/GMP accelerator.
  Shawn's Python is in the private corpus: `~/Workspace/research/bbchallenge-corpus/sources/github/external/sligocki__busy-beaver/misc/hydra_map.py`.
- Our naive baseline: `naive/hydra_naive.c` (plain mpz, one thread, halving recursion, 3^k cached). Checked against
  direct iteration up to N = 300,000. Timings on whale in `naive/bench_whale.txt` (2^30 steps: 85.6 s). Fitted
  T ~ N * log(N)^2.85, it extrapolates to about 374 days on one core (455 days at a constant 2.18x per doubling),
  and plain mpz could not hold the numbers past about 2^38.5 steps anyway.

## Corpus pointers

Public corpus: `~/Workspace/research/bbchallenge-corpus-public/knowledge/`.
- `discord/programming/chat/2025-08-17--2025-08-18.md`, `2025-08-20--2025-08-20.md`, `2025-08-31--2025-09-05.md`:
  the 2025 attempt (hydra_fast, GMP limit, burn-hydra, memory estimates, "Consistent Collatz" mention).
- `discord/meta/chat/2025-10-27--2025-12-16.md`, `discord/forum-general/threads/2025-12-11-Machines-at-the-Edge-*`:
  "few weeks with ~10 TB" estimate; `wiki/pages/User/User%3ARobinCodes%2FMachines_at_the_Edge.wiki`.
- `wiki/pages/Main/Hydra.wiki`, `Antihydra.wiki`, `Hydra_function.wiki`, and the page of the machine.

## Rules for everyone on this

- Nothing leaves whale or our AWS boxes: no posts, PRs, issues, or messages to the community. The owner decides
  what gets published and when.
- Heavy compute runs on AWS spot, not whale. Whale is fine for builds, unit tests and runs under a few core-minutes.
  Tooling: `~/Workspace/research/bbchallenge-discoveries/aws/box.sh` (read `aws/COMPUTE.md`). Tear boxes down when
  idle; never leave one up unattended. Ask the parent before spending more than your lane's budget.
- Correctness first: every fast method must reproduce the naive baseline's full value (sha256 of the bytes) at
  several sizes before its timings count. A wrong bit at the end is worthless.
- Estimates name the hardware, the measured sizes, and the extrapolation model. Mark measured vs extrapolated.
- Report each new best estimate to the parent as soon as you have it (one line: method, machine, time, cost).
- Public commits, if any, as `Yeyito <98875808+Yeyito777@users.noreply.github.com>`; there is no remote for this
  folder, so commit locally only.
