#!/usr/bin/env bash
# Session 15: M3 where it was never measured, Graviton4 run box (i8ge.48xlarge, 192 cores), THP always, ~10 min of runs.
# Engine 547e7de. test.sh with -M3 4; B(r,512) at 2^34 and 2^36 with M3 off and -M3 4 -M3K 4096; 2^36 with -M3 5 and
# -M3 4 -M3S 1.
#   nohup bash pipe/box/s15.sh > results/s15.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j64 bin/hydra bin/hydra_ref > ../results/build15.log 2>&1) || { log "s15 build failed"; exit 1; }
B5="-PK 512 -PC 16 -TF 1 8 -PI 1000"; M4="-M3 4 -M3K 4096"
(cd engine-pipe && PIPE="$B5 $M4" ./test.sh 2>/dev/null | tail -1) > results/s15test-$H.txt 2>&1
log "s15 test.sh: $(cat results/s15test-$H.txt)"
grep -q ' 0 failures' results/s15test-$H.txt || { log "s15 test.sh failed, stopping"; exit 1; }
R=results/s15-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|Socket|NUMA node"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; } > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
run "E=34 off" engine-pipe/bin/hydra 34 -t 192 -v $B5
run "E=34 M3 4" engine-pipe/bin/hydra 34 -t 192 -v $B5 $M4
run "E=36 off" engine-pipe/bin/hydra 36 -t 192 -v $B5
run "E=36 M3 4" engine-pipe/bin/hydra 36 -t 192 -v $B5 $M4
run "E=36 M3 5" engine-pipe/bin/hydra 36 -t 192 -v $B5 -M3 5 -M3K 4096
run "E=36 M3 4 S" engine-pipe/bin/hydra 36 -t 192 -v $B5 $M4 -M3S 1
log "s15: 2^34 off $(t_of 'E=34 off') M3 4 $(t_of 'E=34 M3 4'); 2^36 off $(t_of 'E=36 off') M3 4 $(t_of 'E=36 M3 4') M3 5 $(t_of 'E=36 M3 5') M3 4 S $(t_of 'E=36 M3 4 S')"
log "SESSION DONE"
