#!/usr/bin/env bash
# Session 12: the half box (i8ge.24xlarge, 96 Graviton4 cores, THP always), ~15 min. Engine 1edeeb6 (layout from the
# affinity mask). Baseline = the same build with the pipeline off; checkers off.
#   1. test.sh once with the expected winner (B(r,256), teams 6 at K 256/512, 4 above)
#   2. 2^34: baseline, B(r,256) in 4 thread budgets, B(r,512) with shrunk teams (2^34 only)
#   3. 2^36: baseline and the two fastest B(r,256) budgets at 2^34
#   4. the fastest at 2^36 again on 64 cores (taskset 0-63: 32 cores left to the disk products), 2^34 and 2^36
#   nohup bash pipe/box/s12.sh > results/s12.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j32 bin/hydra bin/hydra_ref > ../results/build12.log 2>&1) || { log "s12 build failed"; exit 1; }
NC=$(nproc)
P="-PK 256 -PC 16 -k 256 -TL 256 -PI 1000"
declare -A CFG=(
  [A]="$P -TF 2 6"            # teams of 6 at K 256-8192 (session 3's B(r,256))
  [B]="$P -TF 2 6 -T 4"       # 6 at 256/512, 4 above: more cores for the big products
  [C]="$P -TF 2 8 -T 4"       # 8 at 256/512, 4 above: a faster first product
  [D]="$P -TF 2 6 -T 4 -w 4"  # as B, the big products on 4 threads each instead of 8
)
(cd engine-pipe && PIPE="${CFG[B]}" ./test.sh 2>/dev/null | tail -1) > results/s12test-$H.txt 2>&1
log "s12 test.sh B: $(cat results/s12test-$H.txt)"
R=results/s12-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|NUMA node|L3"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; } > $R
run() { local tag=$1; shift; echo "== $tag: $*" >> $R; "$@" 2>&1 | grep -vE "^ *$" >> $R; }
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
run "E=34 base" engine-pipe/bin/hydra 34 -t $NC -v
for k in A B C D; do run "E=34 $k" engine-pipe/bin/hydra 34 -t $NC -v ${CFG[$k]}; done
run "E=34 B512" engine-pipe/bin/hydra 34 -t $NC -v -PK 512 -PC 16 -TF 1 8 -T 4 -PI 1000
log "s12 2^34: base $(t_of 'E=34 base') A $(t_of 'E=34 A') B $(t_of 'E=34 B') C $(t_of 'E=34 C') D $(t_of 'E=34 D') B512 $(t_of 'E=34 B512')"
best=$(for k in A B C D; do echo "$(t_of "E=34 $k") $k"; done | sort -n | head -2 | awk '{print $2}' | tr '\n' ' ')
run "E=36 base" engine-pipe/bin/hydra 36 -t $NC -v
for k in $best; do run "E=36 $k" engine-pipe/bin/hydra 36 -t $NC -v ${CFG[$k]}; done
log "s12 2^36: base $(t_of 'E=36 base') $(for k in $best; do echo -n "$k $(t_of "E=36 $k") "; done)"
w=$(for k in $best; do echo "$(t_of "E=36 $k") $k"; done | sort -n | head -1 | awk '{print $2}')
run "E=34 $w on 64 cores" taskset -c 0-63 engine-pipe/bin/hydra 34 -t 64 -v ${CFG[$w]}
run "E=36 $w on 64 cores" taskset -c 0-63 engine-pipe/bin/hydra 36 -t 64 -v ${CFG[$w]}
log "s12 64 cores ($w): 2^34 $(t_of "E=34 $w on 64 cores") 2^36 $(t_of "E=36 $w on 64 cores")"
log "SESSION DONE"
