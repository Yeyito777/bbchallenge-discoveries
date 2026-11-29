# Method: how `H^m(10) mod 2` was computed

`H(n) = floor(3n/2)`, `m = 114,817,814,715,809`. [`PROOF.md`](PROOF.md) explains why the result proves that the
machine halts. This page explains how the number was obtained: the mathematics the program rests on, the program,
the certificate it produced, the machine it ran on, and the run itself, including everything that went wrong.

## 1. From the machine to one bit

The machine `1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF` follows Racheline's rules. Write
`A(a, n) = 0^∞ 1^a (01)^(n−9) 0 A> 0^∞`. The rules are:

```
A(a+4, n)  -> A(a, H(n))          A(2, n)  -> halt
A(1, 2n)   -> A(6n−23, 10)        A(3, n)  -> A(2 H(n) − 20, 10)
```

From the blank tape the run passes through `B(1) → B(7) → B(24) → B(301) → B(459271258863235)`, where
`B(c) = A(c, 10)`. Then:
- `459271258863235 = 4m − 1`, so the fifth round applies the +4 rule m−1 times, then the counter-3 rule.
- That lands on `B(2 H^m(10) − 20)`.
- If `H^m(10)` is odd, that counter is 2 mod 4, and the round ends in `A(2, _)`: a halt.
- If it is even, the machine moves to a sixth round that is far out of reach.

The research checked this three ways:
- by simulation, in [`research/check/`](research/check/);
- by rwst's Lean file;
- by a closed Rocq proof from the raw transition table: [`research/proof/REPORT.md`](research/proof/REPORT.md),
  theorem `hydra_point_halts`.

## 2. The mathematics of computing `H^m(10)`

`H^m(10)` has about 6.7×10¹³ bits (8.4 TB). No shortcut is known for its parity.
- [`research/math/`](research/math/), [`research/lit/`](research/lit/) and [`research/formula/`](research/formula/)
  looked for closed forms, periodicity, automata and BBP-style digit formulas, and found none.
- The literature's best method for such orbits is the same halving recursion we use (Elsenhans 2025). Odlyzko and
  Wilf (1991) and Knuth (2022) pose the question as open.
- [`research/breakthrough/REPORT.md`](research/breakthrough/REPORT.md) shows that the steps cannot be run in
  parallel. A block of K steps passes exactly 0.585·K fresh bits to everything after it, so guessing ahead L steps
  costs 1.5^L candidates.

**The recursion.** Everything rests on one identity, `halving` in `Certificate.v`:

$$H^k(2^k q + r) = 3^k q + H^k(r).$$

To run K·64 steps on x, split x into its low K limbs r and the rest q. The result is `q·3^(64K)` plus the result of
running r. For r, the K·64 steps split in two halves, each a recursive call. The work is O(M(n) log n), where M(n)
is the cost of multiplying n-bit numbers. Every product is by a fixed power `3^(64K)`, so each power's FFT is
computed once and reused at every node of its depth.

**Only the low bits are needed.** By `locality`, `H^k(x) mod 2^w` depends only on `x mod 2^(k+w)`. So the run
carries only the low part of each value along the right edge of the recursion. This cuts the peak size of the live
number from 8.4 TB to about 4 TB. The engine's option `-b 1` asks for the low 64 bits only.

**The first 33 steps.** The recursion works in limbs of 64 steps. `m = 33 + 64·1794028354934`, so the checker runs
the first 33 steps directly: `H^33(10) = 6153400`. The engine starts from there.

## 3. The program

The engine is [`engine/`](engine/), about 12,000 lines of C with OpenMP. FLINT 3.4.0 provides
the small-prime FFT, which the engine extends. The engine was built over three weeks of research lanes; their notes
are in [`research/`](research/). The main parts:

| Part | What it does | Where |
|---|---|---|
| Leaf kernel | 1,024 steps at a time on the low 16 limbs, with a 13-bit lookup table, in C. A hand-written aarch64 assembly variant exists, but this run did not use it. | `fftp/ll_kern2.h`, `fftp/pipe.c` |
| Pipeline | The bottom of the recursion, up to 256 limbs, as a 26-stage pipeline. Stage 0 runs the leaf. Each other stage owns a 16-limb chunk of the working number, multiplies it by `3^1024` once per block and trades the overflow with its neighbours, so the leaf never waits for a product. | `fftp/pipe.c` |
| Products in RAM | Cached transforms of `3^(64K)` per depth (`-k 192`). Six-thread spinning teams for mid-size products (`-TL 192`). A pool of FLINT FFT workers, prime-by-prime online CRT (`-PBP`) for the largest in-RAM products. | `fftp/hp_mul.c`, `fftp/hp_team.c`, `fftp/hp_pbp.c` |
| Deferred additions | A node's value is kept as a list of addends, added once where it is next read (`-SM 1`). This takes the additions off the critical path. | `sums.c` |
| Disk depths | The top 15 depths, whose numbers are up to 6 TB, live on 16 NVMe drives, striped and read with `O_DIRECT`. | `dlevel.c` |
| Out-of-core multiply | A four-step NTT over the FFT primes. One prime at a time is held in RAM, with an online CRT (`OOC_PBP=1`). The transform of each disk power is cached on disk. The products run concurrently on 64 dedicated cores under a RAM budget (`-XB 650`, `OOC_PBP_TOTAL_GB=500`). | `ooc/ooc.c`, `ooc/ooc_pbp.c` |
| Integrity | Every stored number carries its residue modulo a random 61-bit prime, checked on each read, on each product, and on resume. | `fftp/resid.h`, `dlevel.c` |
| Checkpoints | After every finished disk-depth value, a manifest is rewritten atomically. It lists every live number with its residue, the certificate records and a running hash. `-r` resumes from it after re-verifying every entry. | `dlevel.c` |
| Certificate | Three checker threads recompute every leaf from its logged input with their own code and keep the certificate sums modulo four random primes (`-Z 3`). Segments are checked as they end, and all of them again at the end (PROOF.md). | [`research/breakthrough/cert/`](research/breakthrough/cert/), `dlevel.c` |
| Off-box copy | Each new checkpoint is uploaded to S3 as objects of at most 4 GiB, each with its sha256, through presigned URLs, so no credentials are on the box. A replacement machine can restore it and resume. | `engine/bench/ckpt_store.py`, [`infra/`](infra/) |

**Tests**, all bit for bit against [`engine/ref/hydra_ref.c`](engine/ref/), the naive reference, on the run machine
before the run:

| Suite | Result |
|---|---|
| `test.sh` (RAM, many configurations, the run's chain flags) | 31 checks, 0 failures |
| `test_disk.sh` (forced out-of-core on the real NVMe drives, truncated mode) | 17 checks, 0 failures |
| `test_cert.sh` (certificate) | 48 true runs accepted; 22 injected faults caught, 0 missed; 4 of 4 kill/resume runs accepted |

The full-size pre-flight (`-plan`) placed every one of the run's 155 disk product shapes within the drive, RAM
and FFT limits. The largest transform store was 28.78 TB.

## 4. The machine and the configuration

- **Machine:** one AWS `i8ge.48xlarge` spot instance in eu-north-1, about $2.40/h. It has 192 Graviton4
  (Neoverse V2) cores, 1.5 TB RAM, 16 local NVMe drives (7.5 TB each, 110 TB in all, XFS) and Ubuntu 24.04.
  Transparent huge pages were set to `always`.
- **The exact command:** [`run/run_hpa.sh`](run/run_hpa.sh), shown below.
- **Built:** with `make USE_FFTW=0 bin/hydra` (GCC 13, `-O3 -march=native`) against FLINT 3.4.0, from the source in
  [`engine/`](engine/). That source is commit `2bf78fb` of branch `opt1-hybrid` in the release's history bundle,
  with two changes: the Makefile's path to the checker, and `results/real-run/` moved to [`run/`](run/). The
  commit adds only the run's outputs to the source that was built. An AWS account number was redacted throughout
  the history.

```
OOC_PBP=1 OOC_PBP_GB=250 OOC_PBP_TOTAL_GB=500 OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0 \
bin/hydra -n 114817814715809 -b 1 -t 192 -D /mnt/d0,...,/mnt/d15 -M 60000000 -C -Z 3 \
  -U 40 -H 12000 -HK 5 -O 20 -XB 650 -DC 64 \
  -PK 256 -PC 16 -k 192 -TL 192 -TF 2 6 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PBP 2000000 \
  -G run.log -o result.bin -v [-r]
```

**Why these flags.**
- `-k 192 -TL 192` are set for this m, not for a power of two. m's bottom depths fall at K = 208/224, 416/432, …
  At the rehearsals' `-k 256 -TL 256`, the 2,097,152 products at K = 208/224 got neither a cached transform nor a
  team. The main thread then waited on almost every one, and the chain ran at 1.70 ns/step, which would have meant
  54 h. With `-k 192 -TL 192` the waits fell tenfold.
- `-M 60000000` keeps each in-RAM subtree at about 7×10⁹ steps, which tested fastest.
- `-U 40` caps scratch space on the drives at 40 TB (section 5).

## 5. The run

All times are UTC. The run used two machines in sequence. Each resume first re-verified every checkpoint entry
against its stored residue.

| When | What |
|---|---|
| Nov 25 21:57 | First machine up. Tests and `-plan` pass. |
| Nov 25 23:58 | Run started with the final flags, after two short starts that found the flag issue above. |
| Nov 26 00:08 | Stopped: "Too many open files". The run opens more than the default 1,024 files. Raised the limit to 1,048,576 and resumed; 50 entries verified, 0 bad. |
| Nov 26 00:18 | Resumed with 20 threads per disk product instead of 12 (`-XB 650`). An A/B test at 03:50 confirmed 20 was faster overall. Resumed twice for it, 0 bad each time. |
| Nov 27 09:46 | The off-box copy ran out of presigned upload slots (12,000) and its rounds began failing. Each failed round left hard links to the files it meant to upload. |
| Nov 27 18:52 | At 57%: stopped, "DISK FULL". The links held about 15 TB. Cleared them, presigned 40,000 slots, made the monitor alarm on failed upload rounds, and resumed: 123 entries (35.8 TB) verified, 0 bad. |
| Nov 28 01:25 | At 62%: stopped, "DISK FULL" again. The checkpoints had grown to about 54 TB, and with up to 28.8 TB of transform store per in-flight product, the 60 TB scratch budget (`-U 60`) no longer fit. Lowered it to `-U 40`, re-ran `-plan` (all shapes fit), and resumed: 142 entries (43.9 TB) verified, 0 bad. Two products about 6 h into their work restarted from scratch. |
| Nov 28 21:57 | At 75%: the first machine shut itself down. Its 72-hour safety stop, set at launch when the run was expected to take about 39 hours, had never been raised. Its drives went with it. |
| Nov 28 22:01–23:22 | Second machine up and built. The checkpoint from 21:44 was restored from S3: 13,184 chunks, 51.7 TB, every sha256 checked, in 34 minutes at 20.9 GB/s. Resumed: 102 entries (51.7 TB) verified, 0 bad. |
| Nov 29 22:22 | Finished. The last segments checked, and then: `certificate: OK (114817814715809 steps ... 16 segments ...)`. The result's low limb is `0x09fe79b53711fae7`. |

**Totals.**
- Wall time from the final start: 94.4 h.
- On the second machine: 88 cores busy on average, peak resident memory 723 GB, and drives up to 96 TB full.
- 28,031,693,046 leaves were certified, and the checker kept up throughout ("chain waited 0 times").

**Cost on AWS.**
- First machine: $175 (72 h, including the 2 h of tuning).
- Second machine: $59 (24.5 h).
- The S3 checkpoint copy: about $60.
- That makes about $295 for the run. All research machines since Nov 8 cost $350 in total.
- Every instance, volume and S3 object has since been deleted.

**Before this run.**
- A Zen 5 attempt on Nov 25 (`c8a.48xlarge`, then `m8a.24xlarge`) was stopped at 2.88% after 9.9 h. Too little RAM
  for the disk products left it on pace for 12 or more days.
- A GPU-hybrid plan on Google Cloud was not possible: the free-trial billing signup was refused.
- The record is in [`research/ESTIMATE.md`](research/ESTIMATE.md) and [`research/FINDINGS.md`](research/FINDINGS.md).

## 6. Files

| Path | Contents |
|---|---|
| [`run/`](run/) | `result.bin` (the 64-bit low limb), `run.err` (the engine's report, with every certificate line of the second machine), `run.out`, `run_hpa.sh`, `segments.tsv`, `manifest.txt` (the primes and the r0 record), `check_run.py`, `SHA256SUMS` |
| [`engine/`](engine/) | The engine at the commit that ran, with its `README.md`, `LOG.md` (dated history) and `RUNBOOK*.md` |
| [`research/proof/`](research/proof/) | `Machine.v`, `HydraPoint.v`, `Run.v`, `build.sh` |
| [`research/breakthrough/`](research/breakthrough/) | `Certificate.v`, the checker library `cert/`, the certificate's design |
| [`research/`](research/) | The research lanes: reduction checks, literature, math, hardware, speed work |
| [`infra/`](infra/) | Launch, monitor, checkpoint-copy and restore scripts for AWS |
| release `v4` | `hydra-run-log.tar.zst` (the second machine's full chain log, 3 MB), `hydra-engine-history.bundle` (git history of every engine branch) |
