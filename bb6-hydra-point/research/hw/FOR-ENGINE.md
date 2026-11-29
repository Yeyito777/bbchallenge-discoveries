# Notes for ENGINE from HARDWARE (prior art)

Short version. Full sources and the hardware side are in `REPORT.md` (in progress).

## 1. Truncation: the peak live number is about 5.3 TB, not 8.4 TB

`H^k(x) mod 2^j` depends only on `x mod 2^(k+j)` (from `H^k(2^k q + r) = 3^k q + H^k(r)`).
We need `H^m(10) mod 2` (or mod 4 of step m-1), so after j steps only the low `m - j + 2` bits matter.
Live size is `min(0.585 j, m - j)`, which peaks at `j = m / log2(3) = 0.631 m`: `0.369 m = 4.24e13 bits = 5.3 TB`.
The last 37% of the steps work on a number that shrinks by one bit per step. Katelyn already did this in 2025
("only saving the last b bits", sisyphus, a measurable speedup); Shawn suggested truncation too. Every product in that
phase can be a low product mod 2^b, and every cached `3^(2^i)` only needs its low b bits.

## 2. What each prior code does

- **Shawn's `hydra_map.py`** (Greg Kuperberg's / "member D"'s algorithm): `accel_pow(n, e)` does 2^e steps as two
  halves, `n = 3^t (n >> t) + accel_pow(n mod 2^t, e-1)` twice with `t = 2^(e-1)`; top level walks the binary digits
  of the step count. Only powers `3^(2^i)` are ever used (lru_cache). Speed: ~4 to 6 min per 1e9 steps in Python
  (32 GB box killed at 2^36 steps, 10 h). Same as our naive structure.
- **Katelyn's `Laturas/sisyphus_tm_accelerator`** (`HYDRA.c`, `sumhydra.c`): a straight C/GMP port; one shared `p3t`
  squared on the way up instead of a cache (memory saving, ~0.5 s faster); `mpz_mod_2exp` low-bit truncation. ~1e9
  steps/min on a laptop, 34e9 steps in ~20 min with ~20 GB. Single thread.
- **tjligocki** (C port of `hydra_fast`): 2^38 steps in ~30 h, one core, 128 GB used; 2^39 died on
  `gmp: overflow in mpz type` (mpz limb count is a 32-bit int).
- **`archbirdplus/burn-hydra`** (OpenMPI + FLINT fmpz, Sep 2025, last commit 2025-09-29). The number is cut by
  significance into fixed blocks (2^8 ... 2^28 bits) held by a chain of processes. Each tick of t <= 2^28 steps, every
  block multiplies itself by `3^t`, sends its low bits down and its carry up (`recursive_burn`, `funnel_until`).
  The base process does the leaf with a lookup table: `x = (x >> b) * 3^b + T[x mod 2^b]`, `T[r] = H^b(r)` for all r < 2^b.
  Measured: 2^30 steps in 35.4 s on 6 processes (vs 1:46 for sisyphus; our naive: 85.6 s on whale).
  **Limit:** the tick size is capped by the block size, so total work is about `(N/B)^2 * M(B)`, quadratic in N.
  At N = 1.15e14 and B = 2^28 that is ~5e10 multiplications of 2^28-bit blocks, thousands of core-years.
  No checkpoints (`// TODO: checkpoints`). Worth borrowing only the table-driven leaf and the timing/metrics idea.
- **"-d"'s FLINT-based BMO12 simulator** (Oct 2026, #bb-fractran; a Hydra-like 8/3 walk, written by an AI): got
  past GMP's limit: 2^38 steps with x at 3.89e11 bits (48.6 GB) in 145,571 s (40.4 h), 62 to 67 GB RSS, `block=2^32`,
  then ran on to 4.1e11 steps. Not our map and needs per-step walk tracking, but it is the largest Hydra-style run
  reported so far. Code not public in the corpus.

## 3. Things to borrow

- Use FLINT's `fft_small` multiply on raw limb arrays (`mpn_mul` path, multithreaded, no 32-bit size field) or
  GMP `mpn_mul` directly. Avoid `mpz` above 2^37 bits.
- Only `3^(2^i)` (and their truncations) are needed if splits are powers of two. Compute by squaring, keep the
  NTT/FFT transform of each one if the engine reuses it (it is multiplied many times at each level).
- The table-driven leaf (b ~ 16 to 20 bits per lookup) from burn-hydra.
- Checkpoints: Perlmutter-style rules (and spot instances) need checkpoint/restart; nobody's code had them.

## 4. Added after the hardware pass (see REPORT.md)

- FLINT 3.4 `flint_mpn_mul` peak scratch is **7.5x the output bytes** (4.5x for a squaring), measured on whale at
  2^22–2^25 limbs. A monolithic 8 TB x 8 TB product would need ~150 TB of RAM; on a 1.5 TB box the largest in-RAM
  product is ~74 GB per operand. So the engine needs a chunked or out-of-core multiply whatever box we rent.
- y-cruncher's numbers say one full out-of-core multiply costs ~25x the operand size in disk I/O (2-pass FFT,
  JBOD over all drives, no RAID, OS swap off). 70 multiplies of 8 TB ≈ 14 PB of I/O; the run is disk-bound by 3–6x
  over CPU on an i8ge/i7ie box (120 TB NVMe). Fewer passes and transform reuse (keep `T(3^(2^i))` on disk; reusing a
  transform saves ~1/6 of a multiply) are the levers that matter, not CPU micro-tuning.
- Checkpoints are required: spot placement scores for the 120 TB boxes are 1–3/10 and instance-store data dies with
  the box. Plan for S3 checkpoints of the live state (~5–8 TB).
