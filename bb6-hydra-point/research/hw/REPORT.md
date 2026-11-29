# HARDWARE lane report: prior art, out-of-core and GPU, AWS setups

2026-11-08. Labels: **[M]** measured by us, **[P]** published or read from code, **[G]** my estimate (model stated).
Prices are from `aws ec2 describe-spot-price-history` (last 2 days, best AZ) and the AWS pricing API, saved in `prices/`.

## Bottom line

- The job is I/O-bound on any box that holds the data on NVMe, by roughly 5x over CPU. GPUs do not help.
- No existing program can do it. y-cruncher does this class of work every year but cannot express our map. FLINT's
  in-RAM multiply needs 7.5x the product size in scratch **[M]**, so an 8 TB x 8 TB product needs ~150 TB of RAM.
  ENGINE has to write a chunked, out-of-core multiply (y-cruncher style, 2 passes) whatever the hardware.
- **Best setup:** one `i8ge.48xlarge` spot box in eu-north-1: 192 Graviton4 cores, 1.5 TB RAM, 120 TB local NVMe,
  $2.39/h. About 6 to 16 days (central ~10) for 70 full-size 8 TB multiplies, **about $350 to $900**, plus S3 checkpoints.
  It fits the spot quota we already have (192 vCPU in eu-north-1). `i7ie.48xlarge` (Intel, AVX-512) is the same
  shape at $3.2–3.5/h. Four of them over 300 Gbps EFA would cost about the same and take a quarter of the time, but need a
  distributed version of the multiply and 768 vCPU of quota.

## (a) Prior art

| Code | What it does | Measured | Limit / lesson |
|---|---|---|---|
| Shawn Ligocki `misc/hydra_map.py` (private corpus), algorithm by Greg Kuperberg / "member D" | `accel_pow(n,e)`: 2^e steps as two halves, `n = 3^t (n>>t) + accel_pow(n mod 2^t, e-1)` twice, t = 2^(e-1); top level walks the binary digits of the step count; only `3^(2^i)` used (lru_cache) | Python: 2^36 steps in 6.7 h on 32 GB, killed at ~10 h **[P]** | The same recursion as our naive code. Shawn: "best plan is the biggest machine we can get" |
| Katelyn `Laturas/sisyphus_tm_accelerator` (`HYDRA.c`, `sumhydra.c`, last commit 2025-09-02) | C/GMP port; one shared `p3t` squared on the way up instead of a cache; `mpz_mod_2exp` truncation ("only keep the last b bits") | ~1e9 steps/min on a laptop; 3.4e10 steps in ~20 min, ~20 GB **[P]** | Single thread, mpz |
| tjligocki C port of `hydra_fast` | as above | 2^38 steps in ~30 h, 1 core, 128 GB used **[P]** | 2^39 dies: `gmp: overflow in mpz type` (mpz limb count is an int) |
| `archbirdplus/burn-hydra` (OpenMPI + FLINT fmpz, last commit 2025-09-29) | Number cut by significance into fixed blocks (2^8..2^28 bits), one chain of MPI ranks; each tick of t <= 2^28 steps every block multiplies itself by 3^t, sends low bits down, carry up (`recursive_burn`, `funnel_until` in `src/segment_burn.cpp`); leaf uses a table `x = (x>>b)·3^b + T[x mod 2^b]` | 2^30 steps in 35.4 s on 6 ranks (sisyphus 1:46; our naive 85.6 s on whale) **[P]** | Tick size is capped by the block size, so work ~ (N/B)^2 · M(B): ~5e10 block multiplies at our N, thousands of core-years **[G]**. No checkpoints. Borrow only the table leaf and the metrics |
| "-d"'s FLINT-based BMO12 simulator (#bb-fractran, Oct 2026; Hydra-like 8/3 walk, AI-written, code not public) | Block-wise walk with `block=2^32` | 2^38 steps, x = 3.89e11 bits (48.6 GB), 145,571 s (40.4 h), 62–67 GB RSS; ran on to 4.1e11 steps **[P]** | Largest Hydra-style run so far; first to get past the mpz limit |

Community estimates: "a few weeks with ~10 TB" (Dec 2025), "around $200 of compute" (Dec 2025), 70 days single
thread (Sep 2025), peak 4.2 TB number at the halfway point. The Perlmutter plan needed checkpoint/restart and was never run.
Nobody wrote an out-of-core or distributed big multiply. Corpus: `discord/programming/chat/2025-08-17..`, `2025-08-20`,
`2025-08-31..09-05`; `discord/meta/chat/2025-10-27--2025-12-16.md`; `forum-general/threads/2025-12-11-Machines-at-the-Edge-*`;
`discord/bb-fractran/chat/2026-09-06--2026-11-04.md`.

Truncation (also in `FOR-ENGINE.md`): after j steps only the low m-j+2 bits matter, so the live number peaks at
0.369m bits = 5.3 TB (at j = 0.631m), not 8.4 TB. If ENGINE's 60–80 multiply count uses full sizes, truncation
cuts the I/O figures below by about 0.63x.

## (b) Out-of-core multiplication and GPUs

**y-cruncher records** (numberworld.org/y-cruncher, internals/multiplication.html) **[P]**:

| Run | Hardware | Time | Disk I/O | Note |
|---|---|---|---|---|
| Pi 100T (Iwao, 2022) | GCP n2-highmem-128 (128 vCPU, 864 GB) + 32 storage nodes over iSCSI, 663 TB | 158 d | 82 PB (≈6 GB/s average) | "storage speed was the bottleneck"; final 100T x 100T-digit multiply (41.5 TB operands) took 46 h |
| Pi 300T (Linus Media Group/KIOXIA, 2025) | 2x EPYC 9684X, 3 TB, 2 PB Weka flash | 225 d (175 d without downtime) | — | power/cooling outages |
| Pi 314T (StorageReview, Dec 2025) | Dell R7725, 2x EPYC 9965 (384 cores), 1.5 TB, 34x 61.44 TB Gen5 NVMe as JBOD swap | 110 d, no restarts | 132 PiB read + 112 PiB written (≈30 GB/s average vs 107–127 GiB/s sequential benchmark) | 1,600 W, 4,305 kWh; peak 1.43 PiB on disk |

What this says for us:
- A full pi run does ~2,000x its final operand size in disk I/O (100T: 82 PB / 41.5 TB; 314T: 275 PB / 130 TB), and
  the 100T run took ~82 "final multiplies" of wall time. So **one full-size multiply costs about 25n bytes of I/O**
  (y-cruncher: a squaring is "about 2 read/write passes over the FFT domain data, plus 1 read of input and 1 write of
  output"). Our 70 multiplies of 8 TB ≈ 70 x 25 x 8 TB ≈ **14 PB of I/O** (range 10–22 PB), about the I/O of a
  20-trillion-digit pi run.
- Records reach only 25–50% of the array's benchmark bandwidth on average. I use that ratio below.
- Swap mode guidance: JBOD, no RAID (y-cruncher stripes itself), multiple NVMe, disable OS swap; it "can and will
  destroy SSDs" (StorageReview wrote 7.3 PB per drive). On AWS instance store, wear is AWS's problem.

**Can we use y-cruncher?** No. Custom formulas are real-valued constant expressions (Multiply, SeriesHypergeometric,
Invsqrt, AGM, log...), no loops, no floor or integer extraction, results must be near 1.0. The YMP library (BigIntO /
BigIntR, fully parallel) is a 2016 release, Windows/VS2015 only, non-commercial license, no swap mode, trunk not
public. y-cruncher itself is closed source and in maintenance hiatus (v0.8.7, Nov 2025).

**Other libraries:**
- FLINT 3.4 `fft_small` (`flint_mpn_mul`): in-RAM only, AVX2 or NEON. Whale [M] (Ryzen 3600XT, 1 thread):
  2^26 x 2^26 limbs (512 MB each) in 12.6 s, 2.9x GMP `mpn_mul` (36.1 s), 94 ns per output limb. Peak scratch:
  **7.50x the output bytes for a product, 4.50x for a squaring** (measured at 2^22–2^25 limbs, `hw/bench/rss.c`).
  At 1.5 TB RAM the largest in-RAM product is ~74 GB per operand. Use it as the in-core kernel only.
- GMP mpn: no size cap at the mpn layer, ~3x slower than FLINT at these sizes; also in-RAM only.
- Apfloat (Java/C++) has a disk-backed mode; I expect it to be far slower than the above [G], not benchmarked.
- Distributed NTT: nothing maintained and public found (Takahashi's 2009 2.5T pi ran on a cluster, "640 cores" per the
  corpus; code not public). burn-hydra is not an NTT.

**Compute vs I/O per 8 TB multiply** [G]: extrapolating whale's 94 ns per output limb with an FFT log factor
(~140 ns at 2^41 output limbs) gives ~85 Zen 2 core-hours per 8 TB x 8 TB multiply, about 0.6 h on 192 Graviton4 or
96 Emerald Rapids cores. The I/O for the same multiply (~200 TB at 15–25 GB/s achieved) is 2–4 h. **I/O-bound by
3–6x**, so the figure that matters is disk bandwidth per dollar.

**GPUs** [P/G]: no published TB-scale (or even GB-scale) GPU integer multiply exists. The largest public CUDA bignum
NTTs stop at ~2^24 limbs (TACHYON-3.14159 issue #2: its 500M-digit GPU run was slower than CPU, 1800 s vs 362 s);
academic work stops at ~10^5–10^7 bits (Emmart & Weems 2011, Oancea & Watt 2024); y-cruncher has no GPU path.
Bandwidth argument: an H100 does in-HBM FFTs at ~3.35 TB/s, but an 8 TB multiply's data lives on NVMe or host RAM and
must cross PCIe Gen5 (~50 GB/s per GPU) at least 2–3 times. p5/p5en have 2 TB RAM and only 30 TB NVMe (too small for the
~80 TB FFT domain plus live numbers). The GPU speeds up the part that is already 3–6x faster than the disk.
Per dollar: p5.48xlarge spot $18–21/h, p5en $6.77 (eu-north-1), p6-b200 $22–80, vs i8ge $2.39. **GPUs lose**, and our
P-instance quota is 0 everywhere.

## (c) Setups

Workload: 70 full-size multiplies (8 TB operands), ~14 PB I/O (10–22 PB), ~6,000 Zen 2 core-hours of NTT.
Achieved disk bandwidth assumed at 15–25 GB/s per 16-drive box [G]. AWS gives only 4 KiB IOPS for these boxes
(5.2M read / 4.16M write, i.e. ≥21 / 17 GB/s at 4 KiB) [P]. Spot placement scores for these types are only 1–3 out of 10,
so expect interruptions: instance-store data dies with the box, so checkpoint to S3 (8 TB ≈ $190/month, ~10 min to upload).

| # | Setup | RAM / disk | Bottleneck | Wall-clock [G] | Cost [G, prices P] | Blockers |
|---|---|---|---|---|---|---|
| 1 | **1x i8ge.48xlarge spot, eu-north-1** (192 Graviton4 cores) | 1.5 TB / 120 TB NVMe (16x7.5 TB), 300 Gbps | NVMe | 6–16 d (central ~10 d) | **$350–900** at $2.39/h (on-demand $23.89/h: $3.4–9K) | Out-of-core NTT (ENGINE). FLINT NEON path. Quota OK (192 vCPU) |
| 1b | 1x i7ie.48xlarge spot (96 Emerald Rapids cores, AVX-512) | 1.5 TB / 120 TB, 200 Gbps | NVMe | same as 1 | $500–1,350 at $3.2–3.5/h (eu-north-1) | Same; x86 is easier for FLINT and burn-in |
| 2 | 4x i8ge.48xlarge spot + EFA | 6 TB / 480 TB, 300 Gbps each | NVMe + network (37.5 GB/s/node ≈ disk) | 2–4 d | $460–920 | Distributed out-of-core NTT (hard); quota 768 vCPU; 4x interruption risk |
| 3 | 16x x8i.96xlarge spot (6 TB each) + 100 Gbps EFA, all in RAM | 96 TB RAM | network all-to-all (~200 GB/s aggregate) | 1–2 d | $2–4K at ~$5.2/h each | Distributed NTT + MPI; X spot quota 0 (needs 6,144 vCPU); 16-node spot risk |
| 4 | 1x u7in-32tb.224xlarge on-demand (448 SPR cores), all in RAM | 32 TB RAM, no local disk | RAM bandwidth/compute; RAM too small for a monolithic multiply, still needs a chunked multiply | 1.5–3 d | $13–26K at $361/h (u7in-24tb: $271/h) | High-memory quota 0; no spot; truncation needed to fit |
| 5 | p5.48xlarge / p5en (8x H100/H200) | 2 TB / 30 TB | NVMe (too small) and PCIe | no better than 1 | $6.8–21/h spot, $55/h on-demand | P quota 0; no GPU bignum code. Not recommended |

Scaling notes: if truncation brings the multiply work to ~0.63x, every time and cost above drops by that factor
(setup 1: ~4–10 d, ~$220–570). Cost per byte of I/O is roughly constant across 1–4 NVMe boxes, so more boxes buy
wall-clock, not savings.

## Proposed benchmark (not run; needs parent OK)

One `i8ge.48xlarge` spot in eu-north-1 for ~1 h, then the same on `i7ie.48xlarge` (~1 h): fio over the 16 raw
drives (sequential and 1–8 MB strided, read/write/mixed, as JBOD), ENGINE's `mulbench` at 2^28–2^32 limbs on all cores
(FLINT NEON vs AVX2), and an S3 multipart upload of 1 TB for checkpoint speed. **~$6–8 total.** It settles the two
numbers the table rests on: achieved disk bandwidth (the bottleneck) and multi-core NTT speed at large sizes.

## Sources

- y-cruncher records and swap mode: https://www.numberworld.org/y-cruncher/ ,
  https://www.numberworld.org/y-cruncher/guides/swapmode.html ,
  https://www.numberworld.org/y-cruncher/internals/multiplication.html ,
  https://numberworld.org/y-cruncher/guides/custom_formulas.html , https://www.numberworld.org/ymp/trunk
- 314T run: https://www.storagereview.com/review/storagereview-sets-new-pi-record-314-trillion-digits-on-a-dell-poweredge-r7725
- 100T run: https://cloud.google.com/blog/products/compute/calculating-100-trillion-digits-of-pi-on-google-cloud
- 300T run: https://www.techradar.com/pro/its-2025-and-another-tech-publisher-has-broken-the-pi-calculation-world-record-with-300-trillion-digits
- FLINT fft_small: https://fredrikj.net/blog/2023/04/flint-furnished-with-faster-fft/
- GPU: https://github.com/appatalks/TACHYON-3.14159/issues/2 , https://arxiv.org/abs/2405.14642 ,
  https://scispace.com/papers/high-precision-integer-multiplication-with-a-gpu-using-38pm119d6z
- AWS instance store IOPS: https://docs.aws.amazon.com/ec2/latest/instancetypes/so.html
- Code read: `hw/ext/burn-hydra`, `hw/ext/sisyphus_tm_accelerator` (shallow clones), Shawn's `hydra_map.py` in the private corpus.
