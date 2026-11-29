# Research: the hydra point

**Settled (2026-11-29): `H^m(10)` is odd, so the machine halts.** See [`../README.md`](../README.md),
[`../PROOF.md`](../PROOF.md) and [`../METHOD.md`](../METHOD.md). This folder is the research record as it stood; status
lines below are from before the run. The engine lanes' working copies (`engine*/`) are not in this repository: the
engine that ran is [`../engine/`](../engine/), and the git history of every engine branch is in release v4.

Our knowledge base for computing the parity of `H^m(10)`, `H(n) = floor(3n/2)`, `m = 114,817,814,715,809`, which
decides whether `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` halts. Read this page and FINDINGS.md before starting
new work, so nothing gets done twice.

## Start here

- [`FINDINGS.md`](FINDINGS.md): what is established, what has been ruled out and why, corrected claims, open leads.
- [`ESTIMATE.md`](ESTIMATE.md): the time-to-answer ledger, newest first.
- [`BRIEF.md`](BRIEF.md): the task brief and the rules the research lanes work under.

## Lanes

Each lane has a folder. `REPORT.md` is the lane's current summary; `LOG.md` is its dated history.

| Folder | Question | Status |
|---|---|---|
| `check/` | Does the reduction hold? | done: halts iff `H^m(10)` is odd |
| `naive/` | Simplest correct program, the baseline for every check | done |
| `math/` | First math pass: is there a shortcut? | done: none found |
| `hw/` | Prior art, hardware, costs | done |
| `lit/` | Thorough literature check | done |
| `formula/` | Closed form or structure for the constant and the parity sequence | done: none found |
| `opt/` | Algorithm-level savings | done |
| `../engine/` | The fast program, the disk path, checkpoints, `RUNBOOK.md` | ran: certificate OK, 2026-11-29 |
| `lowlevel/` | Assembly, SIMD and systems tuning | done |
| `breakthrough/` | Math speedup hunt; end-to-end certificate (Rocq identity, libcert) | certificate built, engine integration in progress |
| `proof/` | Rocq proof that the bit decides halting (busycoq) | done: odd bit -> halts, no axioms |
| `speed/`, `pipe/`, `disk/` | Speed program (breakthrough lane owns it) | running |

## How to log

- Log as you go in your lane's `LOG.md`: the date, what you tried, the exact command or code, the result, and a
  verdict. Keep failures and dead ends. They save the most time for whoever comes next.
- Mark every number as measured (with machine and size), published (with source) or extrapolated (with the model).
- Before starting something, search this folder for it (`grep -ri`).
- When a lane finishes or learns something that changes the picture, update `FINDINGS.md` (or tell the manager).
- This folder may be published later. Write no absolute paths, user names or private details. Refer to files by
  paths relative to this folder.
- Builds, dependencies, downloaded papers and big regenerable data are kept out of git (see `../.gitignore`).
  Say how to regenerate them instead. Cite papers rather than storing them.
- Lanes don't commit or push. The manager handles git.
