# LOWLEVEL log

Assembly, SIMD and systems tuning for the engine. Dated, newest last. "Box" = AWS c7a.8xlarge spot in eu-north-1
(32 Zen 4 cores, AMD EPYC 9R14, one socket, 4 CCDs of 8 cores with 32 MB L3 each, AVX-512 incl. IFMA, ~3.3 GHz
under load), launched with `aws/box.sh up` (default mode, `BOX_BOOT=bootstrap-hydra.sh`). Whale is shared and was at
load ~30, so whale timings below are only for correctness.

## 2026-11-08

### Setup
- `hydra_ll.c` is generated: `python3 mkll.py` takes ENGINE's committed `engine/hydra.c` (git HEAD) and adds hooks
  (`-L` bottom kernel, `-T/-TL/-TH` product teams, main-thread timers). `eng/` gets the matching `hp_mul.c/h` and
  `hydra_ref.c`. Re-run after every ENGINE commit so comparisons are against current ENGINE code.
  (My first copy picked up ENGINE's uncommitted work in progress, which already had pinning; switched to git HEAD.)
- `test_ll.sh` = `engine/test.sh` pointed at `bin/hydra_ll` with extra configs (`-L`, `-T`), and the truncated
  `-b` runs also use `-L 8`. Same sizes as ENGINE's (1 .. 25,000,001 steps), sha256 of the full value vs the naive
  reference.
- Box FLINT: bootstrap builds FLINT 3.4.0 into `~/deps`; on the box `engine/deps/{flint,src/flint-3.4.0}` are symlinks.

### Where the main thread's time goes (engine 555b6e2, from ENGINE's own 128-core run, m7a.32xlarge 2 sockets)
- 2^30 steps, `-t 128 -p 32`: 4.55 s. Per 64-step leaf: ~143 ns of adds of worker results at depths <= 19
  (5-8 ns per limb: the data sits in another core's cache, often on the other socket), ~43 ns of inline small
  products (K = 4..16), ~54 ns of leaf work and recursion overhead. With `-p 512` (no hand-off below K=512) the same
  adds cost 10x less, so the add cost is the cross-core transfer, not the add.
- ENGINE added pinning itself (commit b9ef008). I did not duplicate it.

### Bottom kernel: K <= 16 limbs of steps in one routine (`ll_kern2.h`)
- Idea: for small K, skip the recursion and run 64K steps as passes over the whole number,
  `x <- (x >> k) * 3^k + H^k(x mod 2^k)`, exact by the halving identity.
- v0 (`ll_kern.h`): 64-step passes, multiplier 3^64 (2 limbs), u128 leaf with a 2^TB table. Correct (4,710 checks vs
  mpz iteration); box: K=8 0.59 ns/step, K=16 0.94.
- v1 (`ll_kern40.h`): 40-step passes, multiplier 3^40 (fits one word, 3^40 < 2^64), leaf in 64-bit words
  (H^40(r) < 2^63.4 for r < 2^40) with a 4 KB table (TB=10). First C version was slower than v0: gcc kept the carry in
  a register with setc/addb per limb and vectorised the normalisation loop. u128 mul_1 form: K=16 1.01 us/call.
  perf: 3.3 GHz, IPC 3.1; ~15 instructions per limb, so the next pass's leaf could not overlap the current pass.
- v2 (`ll_kern2.h`): no per-limb shift. Keep x = R >> off with a sliding bit offset; a pass clears the bits below the
  new offset, multiplies R in place by 3^k and adds h << off; 64K steps move the offset by exactly K limbs, so the
  result ends aligned. Inner loop is MULX (memory operand) + one ADC chain, 2 limbs per iteration (lea/mov/mulx/dec
  leave CF alone). The next pass's leaf needs only the two lowest new limbs, so it is computed before the rest of
  the pass and overlaps the multiply loop. arm64 path: MUL/UMULH + ADDS/ADCS (not yet run on arm64).
  - `bin/mbench`: the loop runs at 1.65 cycles/limb on Zen 4 (GMP mpn_mul_1: 2.07-2.5 incl. call).
  - `bin/kb2 64` on the box (ns per Hydra step, random inputs of 1.6K+1 limbs):
    K=1 0.555, 2 0.476, 4 0.411, 8 0.403, 16 0.561, 32 0.983, 64 1.793. Portable C (`-DLL2_PORTABLE`) is 5-20% slower.
  - In the engine (`-L`): bit-exact (test_ll.sh, 204-238 checks, 0 failures). 2^30 steps, `-t 32 -p 32`, engine
    a49654f: main thread 3.45 s; `-L 16`: ll2 takes 0.82 s of it (the old v1 kernel took 1.72 s, the engine's own
    bottom about the same), but total time is unchanged (3.40 s): main then waits on the depth 15-17 workers.
  - Verdict: the bottom is ~2-4x faster, but it is not binding while the mid-depth products are. Keep for later.

### Mid-depth products are the binding stream
- `engine/bin/precompbench 5 14 1` on the box (q x 3^(64K), 1 thread, us; flint / ENGINE's cached transform):
  K=2^7 9.3/9.6, 2^8 22.0/16.5, 2^9 63.5/54.0, 2^10 89.8/65.7, 2^11 186/136, 2^12 415/300, 2^13 814/586,
  2^14 1740/1274. Per depth that is T(K)/(64K) = 1.0-1.65 ns per Hydra step of serial work on that depth's worker,
  about the same at every depth from K=128 up: the floor of the one-worker-per-depth design.
- `engine/bin/mulbench2 7 15` (FLINT's own threads, K x K shapes): no gain below K=2^11; at 2^13 8 threads 255 us
  (3.2x), and it stops at 8 threads.

### AVX-512 IFMA NTT vs fft_small on Zen 4: no
- FLINT 3.4 fft_small has no AVX-512 code (`vec8d` is two `__m256d`).
- Intel HEXL (github.com/intel/hexl, built on the box with cmake) vs FLINT `sd_fft_trunc+sd_ifft_trunc`, one ~50-bit
  prime, one thread, `ntt/nttbench` (C part in `ntt/flint_ntt.c`, FLINT's header needs C11 atomics):
  - prime < 2^50 (HEXL's IFMA path): N=2^12 3.69 vs 3.65 ns/point: a tie.
  - prime >= 2^50 (HEXL's AVX512DQ path): 1.7x slower than FLINT at every N from 2^10 to 2^20.
- Reason: Zen 4 runs 512-bit ops as two 256-bit halves; IFMA gives 8 52-bit lanes per cycle, as many as FLINT's two
  256-bit FMA pipes, and an integer mulmod needs as many ops as FLINT's double-precision one. Both use ~50-bit primes,
  so the prime counts are the same. Verdict: not worth writing an IFMA NTT for Zen 4. On hardware with full-width
  512-bit units (Intel Sapphire/Emerald Rapids, Zen 5) it could be different; not measured.

### Product teams (`pmul/hp_team.c`)
- `hp_mul_precomp_team`: ENGINE's `hp_mul_precomp` with the same three phases (residues by coefficient range, FFT and
  pointwise product by prime, CRT by coefficient range plus overhang carries), but run on a small team of pinned
  helper threads that spin on a generation counter (then sleep on a futex after ~2^16 pauses) instead of FLINT's
  thread pool. It includes `eng/hp_mul.c` verbatim to reach its static internals.
- `bin/teambench 6 15 8 1.0` on the box (an = bn; us; 1 thread -> team):
  K=2^8 17.3 -> 8.3 (5 thr), 2^9 55.0 -> 18.6 (6), 2^10 115 -> 23.7 (6), 2^11 140 -> 32.9 (8),
  2^12 279 -> 61.6 (8), 2^13 616 -> 118 (8), 2^14 1327 -> 232 (8), 2^15 2711 -> 480 (8). Bit-exact everywhere.
  With 5 threads (= np): 2^12 68.8, 2^13 145, 2^14 277.
- Mistake caught: with `an_max = 0.8 bn` hp_pick chooses 8 primes (2x slower); the engine passes `an_max = bn + 8`.
  The bench now uses the engine's value.
- Side finding for ENGINE: at K=2^9..2^10 hp_pick picks 6 primes, and the cached transform is slower than plain
  flint_mpn_mul (K=2^10: 115 vs 93 us).
- First end-to-end test hung: `-T 5` on 8 depths gave 32 spinning helpers + 13 spinning workers on 32 cores. Helpers
  now sleep after ~2^16 pauses and the leader yields after 4096; test configs keep the thread count under the cores.
- Hang hunt, part 2: gdb showed no deadlock; the run had finished after 324 s. Cause: my team cpu allocation wasted
  slot 0 (the leader's) per team, so 11 helpers ran unpinned among spinning workers. Fix: helpers only, allocated
  after the workers, and a depth gets no team if the cpus run out. `pmul/teamstress.c` (6 teams x 5 threads, forced
  sleeps, ~10^5 products per team) found no lost wake-ups. Its one hang was concurrent `hp_precomp_init` calls (not
  thread-safe; the engine calls it from one thread only).
- ENGINE committed 9d9a55d (split products `-S`, napping spin waits) mid-session; `mkll.py` anchor updated.
  test_ll.sh on 9d9a55d + hooks: 272 checks, 0 failures (`results/c7a-test_ll-9d9a55d.log`).
- End to end, 2^28 and 2^30, `-t 32 -p 32` (s): baseline 0.85 / 3.50; `-L 16` 0.86 / 3.54;
  `-L 16 -T 3 -TL 256 -TH 2048 -k 256` 0.89 / 4.07; `-L 16 -T 3 -TL 512 -TH 4096` 0.96 / 4.11;
  `-S 256 4096` (ENGINE's split) 1.18 / 6.10. Per-depth (`-V`, 2^30): team depths' worker time down 1.4-1.7x,
  their adds 3x up, other depths' products 15-50% slower, binding waits stay at K=128/256 (0.35 + 0.54 s).
  Verdict: on 32 cores the whole machine is busy and the team helpers sit on other CCDs; needs the 128-core box
  with CCX-local helpers. Handed to ENGINE for its next scale session.
- Main thread at 2^28 with `-L 16` (perf + `-V`): 0.83 s = bottom kernel 0.20 + adds 0.25 + waits 0.37
  (K=128-512 workers). The per-depth stream T(K)/(64K) is about 1.2-2.0 ns/step in situ at every depth from
  K=128 up; the chain is roughly max over depths of that plus the adds.
- IFMA throughput on Zen 4 (`ifma/ifmatp.c`): one zmm (or two ymm) VPMADD52 per cycle; MULX one per cycle. Per cycle
  that is 4 full 52x52 products vs one 64x64, 2.6x the bit-products. FLINT's small products run ~1.0 cycle per
  limb^2 (64x64 limbs in 1.25 us), so an IFMA schoolbook by the fixed 3^(64K) for 50-400 limbs could be ~1.5-2x
  after conversions. Not written (x86 only, and not binding until the team depths are fixed). Option for later.
- THP, `bin/hydra_ll 32 -t 32 -p 32` twice each: madvise (Ubuntu default) 15.33 / 15.50 s, always 14.32 / 14.39 s;
  `engine/bin/mulbench2 18 20` 1 thread: K=2^18 39.4 -> 36.3 ms, 2^19 89.7 -> 76.9, 2^20 217 -> 169 (1.28x);
  8 threads unchanged. Verdict: set THP to always on the run box.
- Box torn down (`box.sh down`: no instances or volumes left). Spend so far about $0.5.

## 2026-11-09

### Graviton4 (c8gd.8xlarge, 32 Neoverse V2 cores; spot, reclaimed by AWS after ~25 min)
- `aws/box.sh` got `BOX_ARCH=arm64` (AMI parameter) for Graviton types; `aws/bootstrap-lowlevel.sh` = the hydra
  bootstrap plus fio, liburing, nvme-cli, gdb, cmake.
- ENGINE's code + hooks pass test_ll.sh on arm64: 272 checks, 0 failures (engine 9d9a55d).
- `bin/kb2`: 0/4710 bad; K=8 0.48-0.50 ns/step, K=16 0.65. The arm64 mul_1 loop (MUL/UMULH + ADDS/ADCS chain)
  runs 2.0-2.3 cycles/limb vs GMP's 1.35-1.6; a 4-limb LDP/STP version helped only at 8 limbs. Left as is (not binding).
- FLINT NTT fwd+inv one prime (`bin/flintntt`): 2^10 6.46, 2^12 7.67, 2^16 10.17, 2^20 13.47 ns/point
  (Zen 4: 3.25, 3.65, 4.62, 6.01).
- `engine/bin/precompbench 5 14 1` (cached transform, us, an = bn): K=2^10 110, 2^12 506, 2^14 2274
  (Zen 4: 115, 279, 1327). `mulbench2`: 1 thread K=2^20 333 ms (Zen 4 217); 8 threads K=2^14 526 us (Zen 4 520).
- Engine end to end, `-t 32 -p 32`: 2^30 2.99 s (`-L 16` 3.17, `-L 16 -T 3 -TL 512 -TH 4096` 3.72);
  2^32 13.45 s (`-L 16` 13.41). Zen 4 c7a.8xlarge same settings: 3.50 s and 15.3-15.5 s. Verdict: Graviton4
  1.15x faster end to end, although it multiplies 1.5-1.9x slower per core. The chain is transfer-bound (see below).

### i8ge.6xlarge (24 Neoverse V2 cores, 2 x 7.5 TB instance NVMe)
- `disk/nvme_fio.sh` (fio, io_uring, O_DIRECT, raw drives) -> `results/fio_i8ge6.txt`:
  one drive: sequential read 3.05 GB/s at every block size 128 KB-16 MB and queue depth 4-64; write 1.51 GB/s;
  50/50 mixed 1.51 + 1.51; strided reads (1 MB of every 8 MB, 4 MB of every 32 MB) and random 4 MB reads 3.05;
  CPU 0.8-3% of a core per drive at >= 4 MB blocks, 14% at 128 KB-1 MB. Two drives: 6.10 read, 3.01 write,
  3.00 + 3.01 mixed (linear). Sustained write 4 x 60 s (~360 GB): 1.51 GB/s throughout, no cliff.
  Verdict: the per-drive limits look like fixed caps; access pattern does not matter at >= 1 MB requests.
  [E] 16 drives (i8ge.48xlarge): ~49 GB/s read, ~24 write, ~48 total for balanced traffic, if no instance cap.
- THP on Graviton4, 2^32 `-t 24`: madvise 16.73/16.52 s, always 16.15/16.38 s (~2%, near noise).
- First fio attempt lost: the summary one-liner used backslashes inside an f-string (Python 3.12 rejects it);
  moved to `disk/fiosum.py`. Three times this session `pkill -f`/`pgrep -f` matched my own ssh command and killed
  the session; use exact PIDs or a bracketed pattern (`[n]vme_fio`).
- `xfer/xfer.c` (thread A writes n limbs, thread B adds them, flags both ways): Graviton4 uniform across core pairs:
  flag round trip 256-271 ns, 512 limbs 1.16-1.25 us, 4096 limbs 1.0 ns/limb, 32768 0.8 ns/limb.

### Intel Emerald Rapids (i7ie.6xlarge, Xeon Platinum 8559C, 12 cores / 24 threads)
- `ifma/ifmatp`: zmm VPMADD52 at 0.345 TSC ticks each (two per core cycle, twice Zen 4), MULX 0.6 ticks.
- `ntt/nttbench`, prime < 2^50 (HEXL IFMA path) vs FLINT: 2^10 2.50 vs 3.44 ns/point (1.37x), 2^12 1.13x,
  2^13 1.39x, 2^14 1.44x, 2^15 1.31x, 2^16 1.12x, 2^17 1.04x, 2^18-2^20 0.95-1.00x. 50-bit prime (no IFMA): 0.6x.
  Verdict: on Intel an IFMA NTT is worth 1.1-1.44x per transform at the mid sizes; on Zen 4 nothing. Not built.
- `bin/kb2`: K=8 0.371 ns/step, K=16 0.431 (best of the three machines).
- `bin/teambench 8 14 8 1.0`: K=2^12 313 -> 71 us (7 thr), 2^14 1449 -> 273 (8 thr): same factor as Zen 4.
- `xfer`: other core flag 105-122 ns, 512 limbs 1.38 us (2.7 ns/limb), 4096 2.1 ns/limb; SMT sibling 44 ns, 0.72 ns/limb.
- Engine b0108f1 (ENGINE has integrated hp_team.c and ll_kern2.h, defaults `-L 16 -T 6` for K = 512-8192), 2^30
  `-t 24`: default 12.27 s, `-T 1` 4.13 s, `-T 1 -L 0` 4.15 s. The default teams oversubscribe a 24-vCPU box
  (the per-team cpu check ignores workers placed after it, and SMT siblings count as cpus). Reported to the manager
  for ENGINE.

### Zen 4 transfers (m7a.8xlarge, same EPYC 9R14, ~10 min)
- `xfer`: same CCD (cpu 1 -> 2, 1 -> 7): flag 58-61 ns, 64 limbs 0.20 us, 512 limbs 0.96 us (1.9 ns/limb),
  4096 1.3 ns/limb. Other CCD (1 -> 9, 1 -> 25): flag 389-415 ns, 64 limbs 0.79 us, 512 limbs 3.3 us (6.4 ns/limb),
  4096 4.3-4.4 ns/limb. Verdict: on Zen 4 a cross-CCD hand-off costs 3.4x a same-CCD one; only main + 7 workers fit
  in main's CCD, so the smallest-K workers (most hand-offs) must get those cpus before any team does.
- All boxes torn down (`box.sh down`: nothing left). Total spend for the lane about $0.9.
