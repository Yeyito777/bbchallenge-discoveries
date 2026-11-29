#!/usr/bin/env bash
set -euo pipefail
cd ~/engine-turbo
echo "=== INSTALL FFTW3 & BUILD ==="
sudo apt-get update -qq && sudo apt-get install -y -qq libfftw3-dev >/dev/null
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled >/dev/null
make clean >/dev/null 2>&1 || true
make -j32 USE_FFTW=1 bin/hydra bin/oocbench
gcc -O3 -march=native -fopenmp -DUSE_FFTW=1 -Ideps/flint/include -Ifftp \
    bench/graviton_turbo.c bin/pipe.o bin/kernels.o bin/pbp_fft.o bin/pbp_ifft.o bin/hp_rfft.o \
    -Ldeps/flint/lib -Wl,-rpath,$(pwd)/deps/flint/lib -lflint -lgmp -lfftw3 -lpthread -lmpfr -lm \
    -o bin/graviton_turbo

echo "=== CPU & THP ==="
lscpu | grep -E "Model name|CPU\(s\):|L1d|L2|L3"
cat /sys/kernel/mm/transparent_hugepage/enabled

echo "=== PART 1-3: LEAVES, PIPELINE c=16/20/24, HP_PBP_MUL (1t/4t/8t/16t) ==="
./bin/graviton_turbo

echo ""
echo "=== PART 4: OOCBENCH DEFAULT vs OOC_PBP=2 (online-CRT) vs OOC_PBP=3 (stream-Cl) ==="
mkdir -p /tmp/ooc_t
echo "--- Default ooc.c (8-prime tiled) ---"
./bin/oocbench 4000000 7000000 -d /tmp/ooc_t -t 16 -bhat 2 -prime 2305843009213693951
echo "--- OOC_PBP=2 (1-prime online-CRT, 1.0 B/B write) ---"
OOC_PBP=2 ./bin/oocbench 4000000 7000000 -d /tmp/ooc_t -t 16 -bhat 2 -prime 2305843009213693951
echo "--- OOC_PBP=3 (1-prime stream-Cl, 3.28 B/B write) ---"
OOC_PBP=3 ./bin/oocbench 4000000 7000000 -d /tmp/ooc_t -t 16 -bhat 2 -prime 2305843009213693951
rm -rf /tmp/ooc_t

echo ""
echo "=== PART 5: END-TO-END CERTIFIED HYDRA 2^34 ON 64 GRAVITON4 CORES ==="
COMMON="-t 64 -b 1 -Z 2 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -UW 1 -TK 4096 5 -PI 1000"
echo "--- A. Baseline (cores: B(r,256) c=16, 26 stages, teams of 6) ---"
./bin/hydra 34 $COMMON -PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -w 5 2>&1 | grep -E "N=|certificate:|processor:|pipeline:|waits for|cpus |team sizes"
echo "--- B. Turbo + RFFT (-RF 1024, frees 10-15 pinned team cores!) ---"
./bin/hydra 34 $COMMON -PK 256 -PC 16 -k 256 -TL 256 -RF 1024 -w 5 2>&1 | grep -E "N=|certificate:|processor:|pipeline:|waits for|cpus |team sizes"
echo "--- C. Turbo + RFFT + c=24 B(r,264) (only 18 stages!) ---"
./bin/hydra 34 $COMMON -PK 264 -PC 24 -k 256 -TL 256 -RF 1024 -w 5 2>&1 | grep -E "N=|certificate:|processor:|pipeline:|waits for|cpus |team sizes"
echo "--- D. Turbo + RFFT + c=24 B(r,528) (only 35 stages vs 51 for c=16!) ---"
./bin/hydra 34 $COMMON -PK 528 -PC 24 -k 256 -TL 256 -RF 1024 -w 5 2>&1 | grep -E "N=|certificate:|processor:|pipeline:|waits for|cpus |team sizes"
echo "--- E. Turbo Low-RAM (+ -PBP 65536: compare Peak RSS vs 27 GB!) ---"
./bin/hydra 34 $COMMON -PK 264 -PC 24 -k 256 -TL 256 -RF 1024 -PBP 65536 -m 512 -w 5 2>&1 | grep -E "N=|certificate:|processor:|pipeline:|waits for|cpus |team sizes"

echo ""
echo "=== PART 6: HYDRA 2^35 MEMORY PROOF (Baseline FLINT vs PBP Low-RAM) ==="
echo "--- 2^35 Baseline FLINT ---"
./bin/hydra 35 $COMMON -PK 264 -PC 24 -k 256 -TL 256 -RF 1024 -w 5 2>&1 | grep -E "N=|certificate:|processor:|waits for"
echo "--- 2^35 Turbo PBP Low-RAM (-PBP 262144 -m 2048) ---"
./bin/hydra 35 $COMMON -PK 264 -PC 24 -k 256 -TL 256 -RF 1024 -PBP 262144 -m 2048 -w 5 2>&1 | grep -E "N=|certificate:|processor:|waits for"

echo "GRAVITON_SUITE_ALL_OK"
