# Draft for review: RUNBOOK changes for the candidate engine (next2)

DISK lane, 2026-11-12. Not in the engine tree yet. It lists what the RUNBOOK (`engine-next2/RUNBOOK.md`) must say
for the candidate engine, against the current text. Sections not named here stay as they are (the certificate,
checkpoints and the off-box copy, failures, collecting the bit).

Basis:
- Rehearsal 4 [M]: 2^41 from disk in 45.6 min, certificate OK, the same hash as rehearsals 1-3; REPORT "The 2^41
  rehearsals".
- PIPE's session 25 and its confined b/c test.

## Engine

`next2` at e0ed91d or later. It already holds integration's defaults (sums at the disk depths, the store-file pool),
the cpu split `-DC` and the tile floor `-XT` (DISK), PIPE's arm-c options and SUMS's `-SM`.

## 1. Launch: the safety timer

- **`SAFETY_HOURS` must cover the whole session, extensions included.** In session 10 a 3 h timer set at launch
  powered the box off 33 min into the third rehearsal after the session had been extended; nothing could be copied
  afterwards.
  - For the run: the estimate (1.6-2.2 days [E]) plus restarts and the end-of-run checks, so keep 120.
  - Check `box.sh status` before any extension.
- `SAFETY_HOURS` takes whole hours only (`2.5` fails in box.sh's arithmetic).
- Sync `breakthrough/cert/cert.[ch]` as now. The engine tree is `engine-next2`.

## 2. Before the start: tests with the run's own option line

After `bench/devbox.sh` (THP `always`, drives mounted):

```
cd engine && CH="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -DC 52"
PIPE="$CH" ./test.sh | tail -2                                  # 527 checks, 0 failures on the run box, ~1 min
DISKS=/mnt/d0,/mnt/d1 PIPE="$CH" ./test_disk.sh 1000003 | tail -1
```

- Both must report 0 failures.
- test.sh with the full line is the first test where the real teams form (`-TK`, `-SMF`); on whale they never do.

## 2. Start: the option line

```
OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0 bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 3 \
  -U 60 -H 12000 -HK 5 $CH -G ~/run.log -o ~/result.bin -v
```

The same line plus `-plan` first, as now; it must end with `0 shapes outside the limits`.

New rows for the option table:

| option | why |
|---|---|
| `-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6` | PIPE's arm c: pipeline B(r,256), 26 stages, teams of 6 at K = 256 and 512; 60 pinned threads. Confined to 140 cpus it ran 2^36 in 80.8 s against arm b's 91.7 [M]: under the split its 21 fewer pinned threads matter more than its 5% unconfined cost. |
| `-PI 1000 -UW 1 -TK 4096 4` | PIPE: the pipeline's idle naps, workers without a core of their own float on the free cpus, team cap at K = 4,096 (teams of 4). |
| `-SM 1 -SMF 1` | SUMS: values above the pipeline stay sums of addends; the range sums are fused into the products. Up to one more product buffer per RAM depth: +40-60 GB of peak RAM at full size [E], not counted by the `-XB` budget. |
| `-TQ 1 -TC 1 -WS 1` | PIPE: flat teams, range CRT, spin-only waits for threads with a core of their own. |
| `-DC 52` | DISK: the disk products, their OpenMP teams and the I/O pool on the highest 52 free cpus (137-188 on the run box), the chain side on the other free cpus. Without it each disk product in flight slowed the chain by 0.25-0.29 ns/step [M, rehearsals 1-2]; with it 0.015 [M, rehearsal 4]. With 44 the disk side was full and main waited 117 s for products; with 52, 25 s [M]. |
| env `OOC_IOQ=16 OOC_IOTH=128` | DISK: one I/O queue per drive, 8 threads per drive. Products 17% faster and 34.6 GB/s in aggregate against 30.4 with one shared queue [M session 10]. Not yet the engine's default. |
| env `OOC_POOL_GB=0` | DISK: the store-file pool off. Its default cap is 5% of the drives (~5.5 TB) on top of a modelled 91-95 TB peak. With the engine's 200 KB tiles it gained nothing measurable (43.4 against 42.6 s per product [M]); it only pays with small tiles. |
| (default) sums at the disk depths | DISK: a node's value stays its product plus its subtree's addends; no add passes (663 TB of drive traffic and ~0.20 days of main-thread adds at full size [E]). `-NOSUM` turns it off; a resume must use the same setting (the engine refuses otherwise). |
| (default) `-O` | Threads per disk product: an eighth of the cores (24), lowered by the startup check if `-XB` needs it. |
| `-XT KB` | Unchanged meaning, new name (was `-TK`, which PIPE's team option now uses). Default 256; `-XT 64` only if RAM is short. |

## 2. THP

As now: `always`, checked in the start command. Unchanged.

## 3. Monitor

- **Per-minute sampler** beside the run:

  ```
  tmux new -d -s samp "bash ~/engine/bench/samp.sh $(pgrep -x hydra) ~/run.log ~/samp.txt"
  ```

  It logs, every minute:
  - busy cores (pinned threads / the others, user / kernel);
  - RSS, drive GB/s, disk used;
  - disk products in flight, and RAM subtrees done.

  The run log has one line per disk product (start, end, GB) and per RAM subtree (steps, seconds).
  `model/rehana.py` and `model/fitwait.py` read it (chain rate, products in flight, the chain's slow-down per
  product).
- **Copy logs off the box every few minutes**, not only at the end: run.log, run.err, samp.txt and the manifest
  (already in the off-box copy).
- What to watch:
  - main's waits per depth: the `-v` sums table at the end, `main_wait_s(n)`;
  - the subtree lines' ns/step. Rehearsal 4: 1.13 ns/step with no disk product in flight, 1.22 with several [M].

## 5. Resume

- Same option line.
- The engine refuses a resume with a different sums setting.
- `-DC` and the `OOC_*` environment may change between resumes; they hold no state.

## Open before the run (for the lead)

1. **The chain's base rate for full-size RAM subtrees under the split** (2^37.7 steps; the rehearsals had 2^34).
   - Cheapest measurement: `hydra 39 -M 2^30` with this line, ~11-12 min plus bootstrap, ~$1. Its last two RAM
     subtrees are 2^37 steps on full-size inputs.
   - Model: 1.12-1.20 ns/step [E].
2. **Peak disk with sums at the disk depths is not modelled.** Held values (first children on the right edge,
   values waiting for their consumer) are now lists: the product and its subtree's addends instead of one sum.
   - The rehearsals peaked at 1.65-2.89 TB, but have no run without sums to compare with.
   - `model/diskplan.py` needs the lists before `-U 60 -H 12000 -HK 5` is kept.
3. **`-U`, `-H`, `-HK` unchanged** from the current RUNBOOK. REPORT's earlier recommendation (`-U 40`, `-HK 3`) came
   from the old drive model and should be redone with item 2.
4. **Peak RAM ~1.1-1.2 TB [E]** (in-RAM levels ~820 GB, products ~277, `-SM` +40-60) of 1.5 TB. Not measured at
   full size.
5. **`OOC_IOQ` / `OOC_IOTH` as defaults:** after the review, make them the engine's default on integration and
   next2, to take the environment out of the start command.
