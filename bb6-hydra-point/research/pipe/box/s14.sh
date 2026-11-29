#!/usr/bin/env bash
# Session 14: the Intel run box (i7ie.48xlarge, Xeon 8559C, 96 cores / 192 threads, 2 sockets), THP always, ~25 min
# of runs. Engine c3971f1. 1. test.sh twice. 2. 2^34: baseline, B(r,512) one stage per core / on SMT sibling pairs
# (-PH) / pairs with whole cores for main and teams (-PH -PX) / team of 6 or 4 at K = 512 / 4 FLINT threads, B(r,256)
# one per core and -PH -PX. 3. 2^36: baseline, B(r,512) one per core, the best B(r,512) SMT layout, the best B(r,256).
# 4. M3 at 2^36 on the fastest: -M3 4 / -M3 5 (-M3K 4096), -M3 4 -M3S 1. 5. One thread, no workers, 2^32 (per depth).
#   nohup bash pipe/box/s14.sh > results/s14.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j64 bin/hydra bin/hydra_ref > ../results/build14.log 2>&1) || { log "s14 build failed"; tail -5 results/build14.log >> $PG; exit 1; }
B5="-PK 512 -PC 16 -PI 1000"; B2="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000"
declare -A CFG=(
  [base]=""
  [B5a]="$B5 -TF 1 8" [B5b]="$B5 -TF 1 8 -PH" [B5c]="$B5 -TF 1 8 -PH -PX" [B5d]="$B5 -TF 1 6 -PH -PX"
  [B5e]="$B5 -TF 1 4 -PH -PX" [B5f]="$B5 -TF 1 8 -PH -PX -w 4"
  [B2a]="$B2" [B2b]="$B2 -PH -PX"
)
T=results/s14test-$H.txt; : > $T
for k in B5c B2a; do echo "== test.sh PIPE=${CFG[$k]}: $(cd engine-pipe && PIPE="${CFG[$k]}" ./test.sh 2>/dev/null | tail -1)" >> $T; done
log "s14 test.sh: $(grep -c ' 0 failures' $T) of 2 at 0 failures"
[ "$(grep -c ' 0 failures' $T)" = 2 ] || { log "s14 test.sh failed, stopping"; exit 1; }
R=results/s14-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|Thread\(s\) per core|Socket|NUMA node|L3"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; } > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
best() { local E=$1; shift; for k in "$@"; do echo "$(t_of "E=$E $k") $k"; done | sort -n | head -1 | awk '{print $2}'; }
for k in base B5a B5b B5c B5d B5e B5f B2a B2b; do run "E=34 $k" engine-pipe/bin/hydra 34 -t 192 -v ${CFG[$k]}; done
log "s14 2^34: $(for k in base B5a B5b B5c B5d B5e B5f B2a B2b; do echo -n "$k $(t_of "E=34 $k") "; done)"
b5=$(best 34 B5b B5c B5d B5e B5f); b2=$(best 34 B2a B2b)
for k in base B5a $b5 $b2; do run "E=36 $k" engine-pipe/bin/hydra 36 -t 192 -v ${CFG[$k]}; done
log "s14 2^36: $(for k in base B5a $b5 $b2; do echo -n "$k $(t_of "E=36 $k") "; done)"
w=$(best 36 B5a $b5 $b2)
run "E=36 $w M3 4" engine-pipe/bin/hydra 36 -t 192 -v ${CFG[$w]} -M3 4 -M3K 4096
run "E=36 $w M3 5" engine-pipe/bin/hydra 36 -t 192 -v ${CFG[$w]} -M3 5 -M3K 4096
run "E=36 $w M3 4 S" engine-pipe/bin/hydra 36 -t 192 -v ${CFG[$w]} -M3 4 -M3K 4096 -M3S 1
log "s14 M3 on $w: off $(t_of "E=36 $w") M3 4 $(t_of "E=36 $w M3 4") M3 5 $(t_of "E=36 $w M3 5") M3 4 S $(t_of "E=36 $w M3 4 S")"
run "E=32 one thread" env OMP_WAIT_POLICY=PASSIVE taskset -c 0 engine-pipe/bin/hydra 32 -v -B -P -T 1 -w 1 -PF 1 -t 1 -p 1000000000
log "s14 one thread 2^32: $(t_of 'E=32 one thread')"
log "SESSION DONE"
