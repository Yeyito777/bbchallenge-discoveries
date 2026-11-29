#!/usr/bin/env bash
# Run-box session 2 (i8ge.48xlarge; job B, branch sums 1af5488; ~15 min with the bootstrap, only when the lead says):
# the recommended chain line (B(r,512) -UW 1 -TK 4096 4), off / -SM 1 -SMF 1 as in next (-SMP 0 -SMPS 0: no pre-sums,
# no FLINT-thread sums) / -SM 1 -SMF 1 (job B's defaults), 2^34 and 2^36, -v; the aim: main's waits for products
# back to off's (7.5 s at 2^36) and the exit sum gone. test.sh first.
#   launch: BOX=sums BOX_TYPES=i8ge.48xlarge BOX_ARCH=arm64 BOX_MAX_PRICE=3.00 SAFETY_HOURS=1 box.sh up; sums/box/push.sh
#   on the box: nohup bash sbox/r2.sh > results/r2.log 2>&1 < /dev/null &
cd ~/w; mkdir -p results tmp; PG=results/progress.txt; log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-sums && make -j64 bin/hydra bin/hydra_ref bin/fusetest > ../results/buildr2.log 2>&1) || { log "r2 build failed"; exit 1; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
BASE="-PK 512 -PC 16 -TF 1 8 -PI 1000 -UW 1 -TK 4096 4"
T=results/r2test.txt; : > $T
engine-sums/bin/fusetest 100 4 >> $T 2>&1; engine-sums/bin/fusetest 100 8 >> $T 2>&1
echo "== test.sh PIPE=$BASE -SM 1 -SMF 1 (standard configs + SM block): $(cd engine-sums && PIPE="$BASE -SM 1 -SMF 1" TMO=300 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -3)" >> $T
log "r2 tests: $(tr '\n' ' ' < $T | cut -c1-300)"
grep -q "FAIL\|[1-9][0-9]* bad" $T && { log "r2 tests failed: no timings"; log "SESSION DONE"; exit 1; }
R=results/r2time.txt; : > $R
run() { echo "== E=$1 $BASE $2" >> $R; /usr/bin/time -f "TIME wall %e s user %U s sys %S s maxrss %M KB" engine-sums/bin/hydra $1 -t $NC $BASE $2 -v >> $R 2>&1
        log "E=$1 [$2]: $(grep -o 'N=.*' $R | tail -1) $(grep '^TIME' $R | tail -1)"; }
for P in "" "-SM 1 -SMF 1 -SMP 0 -SMPS 0" "-SM 1 -SMF 1"; do run 34 "$P"; done
for P in "" "-SM 1 -SMF 1 -SMP 0 -SMPS 0" "-SM 1 -SMF 1" ""; do run 36 "$P"; done
log "SESSION DONE"
