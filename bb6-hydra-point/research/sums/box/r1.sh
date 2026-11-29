#!/usr/bin/env bash
# Run-box session 1 (i8ge.48xlarge, 192 Graviton4 cores, THP always), ~20-25 min with the bootstrap. Lead's plan:
# B(r,512) as in pipe/REPORT.md (-PK 512 -PC 16 -TF 1 8 -PI 1000), test.sh first; then 2^34 and 2^36, off / -SM 1 /
# -SM 1 -SMF 1, and -SM 1 -SMW 0 (the session-4 waits: the team products' 8% question) in one session, -v (per-depth waits and sum times), /usr/bin/time; one more 2^36 off at the end (noise).
#   launch (whale): BOX=sums BOX_TYPES=i8ge.48xlarge BOX_ARCH=arm64 BOX_MAX_PRICE=3.00 SAFETY_HOURS=1 box.sh up
#   then sums/box/push.sh; on the box: nohup bash sbox/r1.sh > results/r1.log 2>&1 < /dev/null &
cd ~/w; mkdir -p results tmp; H=$(hostname); PG=results/progress.txt; log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-sums && make -j64 bin/hydra bin/hydra_ref bin/fusetest > ../results/buildr1.log 2>&1) || { log "r1 build failed"; exit 1; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
{ lscpu | grep -E "Model name|^CPU\(s\)|NUMA node|L3"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; echo "physical cores $NC"; free -g | head -2; } > results/r1-machine.txt
BASE="-PK 512 -PC 16 -TF 1 8 -PI 1000"
T=results/r1test.txt; : > $T
for t in 8 16; do engine-sums/bin/fusetest 100 $t >> $T 2>&1; done
echo "== test.sh PIPE=$BASE -SM 1 SMCONFIGS='' (every standard config): $(cd engine-sums && PIPE="$BASE -SM 1" SMCONFIGS="" TMO=300 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -3)" >> $T
echo "== test.sh PIPE=$BASE -SM 1 -SMF 1 CONFIGS='-l 1' (and the SM block): $(cd engine-sums && PIPE="$BASE -SM 1 -SMF 1" CONFIGS="-l 1" TMO=300 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -3)" >> $T
log "r1 tests: $(grep -c ' 0 bad\| 0 failures' $T) of 4 clean: $(tr '\n' ' ' < $T | cut -c1-300)"
grep -q "FAIL\|[1-9][0-9]* bad" $T && { log "r1 tests failed: no timings"; log "SESSION DONE"; exit 1; }
R=results/r1time.txt; : > $R
run() { echo "== E=$1 $BASE $2" >> $R; /usr/bin/time -f "TIME wall %e s user %U s sys %S s maxrss %M KB" engine-sums/bin/hydra $1 -t $NC $BASE $2 -v >> $R 2>&1
        log "E=$1 [$2]: $(grep -o 'N=.*' $R | tail -1) $(grep '^TIME' $R | tail -1)"; }
for P in "" "-SM 1" "-SM 1 -SMW 0" "-SM 1 -SMF 1"; do run 34 "$P"; done
for P in "" "-SM 1" "-SM 1 -SMW 0" "-SM 1 -SMF 1" ""; do run 36 "$P"; done
log "SESSION DONE"
