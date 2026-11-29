# Runbook (Option 1 Hybrid): Zen 5 AVX-512 IFMA52 Stage-0 + CUDA 3-Prime 64-bit NTT

Branch: `opt1-hybrid` (merges `opt1-stage0` + `opt1-cuda-ntt` + `opt1-bridge` atop `turbo`).
Decouples the Hydra Point calculation ($H^m(10) \bmod 2$ for $m = 114{,}817{,}814{,}715{,}809$) into:
1. **Sequential Front-End (Stage 0 + pipeline + ADX bottom sums)**: Native 512-bit AVX-512 IFMA52 on AMD Zen 5 (`EPYC 9R45` Turin or `Ryzen 9 9950X`), with fully unrolled `ifma_pmul_split`, folded `v*P` leaves, and dual-carry ADX `sm_sum`.
2. **Parallel Back-End (Upper-Tree RAM + Out-of-Core Disk NTTs)**: Custom CUDA 3-prime 64-bit Solinas-Montgomery NTT (`cuda/libgpuntt.a`, primes $2^{64} - k\cdot 2^{32} + 1$ with $k \in \{19456, 114688, 147456\}$, 2-adicity $42, 46, 46 \implies N \le 2^{42}$) + exact 192-bit Garner CRT + parallel carry propagation + 4-step Bailey `OOC_GPU=1` disk transforms (**24 B/point** vs FLINT's 37–50 B/point, cutting disk store by ~40%).

---

## Verified Measurements `[M]` on Real Hardware

### 1. Zen 5 Front-End (`AMD EPYC 9R45` Turin, 4.5 GHz, 48 KB L1D, 1 MB L2, 8 cores/CCD)
- **Fully unrolled `ifma_pmul_split`**: **2.5–2.9× faster** (`c=32: 402 → 177 ns`, `c=16: 174 → 66 ns`).
- **ADX dual-carry `sm_sum` (2–4 addends in 1 pass)**: **1.5–1.9× faster** (`sums.c`).
- **Isolated pipeline `[M]`**:
  - `K=512, c=32` (`S=26`, 4 CCDs): `0.386 →` **`0.306 ns/step`** (**`~9.8 h = 0.41 days`** full-run equivalent!).
  - **`K=128, c=32` (`S=7`, single 8-core CCD)**: `0.270 →` **`0.234 ns/step`** (**`~7.5 h = 0.31 days`** full-run equivalent!).
  - Scaling single-CCD `K=128` to a 5.7 GHz Ryzen 9 9950X (`[E]`): **`~0.185 ns/step` (`~5.9 h`)** pipeline, **`~7–8 h` (`~0.30 d`)** end-to-end!
- Verified bit-exact: 20,000/20,000 leaf/product/`sm_sum` checks, `test.sh 3333333` (5 pipeline configs, 0 failures), `test_disk.sh 1000037` (17/17), and certified `2^33` `-Z 4` `certificate: OK`.

### 2. CUDA 3-Prime 64-bit NTT Back-End (Live AWS `g5.xlarge`, NVIDIA A10G 24 GB, CUDA 13.5)
- **318/318 tests bit-exact** against GMP and Bailey reference (`-Werror all-warnings` clean, **0 `compute-sanitizer` memcheck/racecheck errors**), verified up to **`2^28 × (2^28 - 1)` all-ones** (largest product fitting 23 GB VRAM).
- **Throughput `[M]` on A10G (600 GB/s GDDR6, ~13.5 GB/s PCIe Gen3/4 x8)**:

| `an = bn` (limbs) | Uncached (pinned) | Uncached (pageable) | Cached-`b` (`gpu_mul_precomp`) | 1-core FLINT | Speedup |
|---:|---:|---:|---:|---:|---:|
| $2^{20}$ (1M) | `4.3 ms` | `5.0 ms` | **`3.6 ms`** | `152 ms` | **35–42×** |
| $2^{22}$ (4M) | `16.1 ms` | `17.9 ms` | **`13.5 ms`** | `642 ms` | **40–48×** |
| $2^{26}$ (67M) | `268 ms` | `294 ms` | **`221 ms`** (`108 ms` kernels) | `11.8 s` | **44–53×** |

### 3. Full End-to-End Integrated Real-GPU `hydra` Verification (`[M]` on NVIDIA A10G)
- `USE_CUDA=1 bin/hydra` linked against `cuda/libgpuntt.a`:
  - `test.sh 1000037 -GPU 1024`: **`31 checks, 0 failures`**
  - `test_disk.sh 1000037` (`OOC_PBP=1 OOC_GPU=1`): **`17 checks, 0 failures`**
  - **`N = 25,000,001`** (7 disk depths, `-b 1`, `-Z 2`, `-C`, `OOC_PBP=1 OOC_GPU=1 -GPU 1024`): **`certificate: OK`** (8 segments, `chain waited 0 times`), `gpu_ntt: 1241 products, 364 transforms; 0.317 s; 0 declined`, **bit-exact match vs `bin/hydra_ref`**.
  - **`N = 2^27` (`134.2M` steps, 4 disk depths, `-b 1 -Z 2 -C`, `OOC_PBP=1 OOC_GPU=1 -GPU 2048`)**: **`certificate: OK`** (5 segments, `chain waited 0 times`), `gpu_ntt: 2046 products, 37 transforms; 0.556 s (0.418 s kernels); 0 declined`, total time `68.9 s` vs `76.2 s` CPU-only on the 2-physical-core host.
- Non-CUDA default build (`USE_FFTW=0 bin/hydra`) verified locally on non-IFMA x86 (`31/31`, 0 failures, zero CUDA symbols).

---

## Build & Run Commands

### Build CUDA Library + GPU-Enabled `hydra`
```bash
# 1. Build multi-arch CUDA static library (sm_80/86/89/90: A100/A10G/L4/L40S/RTX4090/H100)
make -C cuda -j4 libgpuntt.a

# 2. Build hydra with CUDA offload (auto-enables AVX-512 IFMA52 on Zen 4/5 via -march=native)
make -j16 USE_FFTW=0 USE_CUDA=1 CERT=../breakthrough/cert bin/hydra

# Optional: GPU-less stub build for CI/testing on CPU-only machines
make -j4 USE_FFTW=0 USE_CUDA_STUB=1 bin/hydra
```

### Target Hardware for Sub-0.5-Day (`~7–11 h`) Full Hydra Point Run
- **Option 1A — Desktop / Bare-Metal Zen 5 + GPU (`~7–9 h` `[E]`)**:
  - **Ryzen 9 9950X** (16 Zen 5 cores @ 5.7 GHz, 8 cores/CCD) + **1× RTX 5090 / H100 / L40S** (32–80 GB VRAM, PCIe Gen4/5 x16) + 128–256 GB RAM + 20–24 TB NVMe RAID-0 (3-prime `OOC_GPU=1` cuts peak store from ~26–29 TB down to **~16–18 TB**!).
  - Single-CCD pipeline (`-PK 128 -PC 32 -PE 1`, 7 stages on CCD 0) + `-GPU 4096` + `OOC_PBP=1 OOC_GPU=1`.
- **Option 1B — Pure CPU on 192-Core Zen 5 Turin (`r8a.48xlarge` spot in `us-east-1`, `~$3.05/hr` once quota raised from 32 → 192 vCPUs, `~10–12 h` `[E]`)**:
  - Uses our new `opt1-stage0` Zen 5 improvements (`0.306 ns/step` `K=512` pipeline + ADX `sm_sum`) directly with zero GPU needed!

### Key Runtime Flags (GPU Mode)
- `-GPU <Kmin>`: Offload cached power transforms and big-int multiplies with `K >= Kmin` (or `an + bn >= Kmin`) to GPU (`-GPU 1` defaults to `65536`).
- `-GPU_VRAM <GB>`: Cap VRAM reserved for cached `gpu_precomp_t` transforms (default: 70% of free VRAM; remaining cached powers stream from pinned host RAM).
- `OOC_PBP=1 OOC_GPU=1 OOC_PBP_GB=<GB>`: Enable 3-prime 64-bit Bailey GPU disk multiplies (runs a startup self-test and falls back safely to CPU on any mismatch or OOM).
- Diagnostic fallback toggles (all bit-exact): `PIPE_IFMA_OLDSPLIT=1`, `PIPE_IFMA_OLDLEAF=1`, `SM_OLDSUM=1`.
