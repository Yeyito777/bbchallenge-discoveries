#!/usr/bin/env bash
# Session 27 (run box i8ge.48xlarge, ~18 min with the bootstrap; for the next shared session): the chain side as it
# would be beside a 52-cpu disk set (taskset 0-139, -t 140: s25's g / DISK's confined_bc), b and c with and without
# per-depth threads per big product (-WA 1.05 from session 26's measured table, pipe/box/cores_table.txt: 5 threads at
# 2^14..2^24, 6 at 2^25-2^26, 8 at 2^27; uncached products keep 8), c with teams of 5 at K = 4,096 / 8,192 too
# (-TK 4096 5: np 5 there, s26: 0.50 / 0.62 of the window against 0.82 / 0.91 on 4). The plan for rehearsal 5 is
# that arm (the pool with -WA, plus -TK 4096 5); napping teams of 5 above 8,192 (-TB 16384 16777216) replace the pool
# only if they beat it here, run both flat (-TBQ 1: barriers spin, so a descheduled helper stalls its team) and hub
# (-TBQ 0); on a tie, the pool. Engine: the cores branch (next2 + -WD / -WA / -WAF / -TB / -TBQ).
#   nohup bash pipe/box/s27.sh > results/s27.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt; E=engine-cores; TAB=pipe/box/cores_table.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
[ -f $TAB ] || { log "s27: no $TAB (session 26's table)"; exit 1; }
(cd $E && make -j64 bin/hydra bin/hydra_ref > ../results/build27.log 2>&1) || { log "s27 build failed"; tail -5 results/build27.log >> $PG; exit 1; }
log "s27 built"
B="-PK 512 -PC 16 -TF 1 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1"
C="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1"
WA="-WA 1.05 $(readlink -f $TAB)"; TBO="-TB ${TB:-16384 16777216}"; C5=${C/-TK 4096 4/-TK 4096 5}
T=results/s27test-$H.txt; : > $T
for P in "$B $WA" "$C5 $WA $TBO -TBQ 0"; do echo "== test.sh PIPE=$P: $(cd $E && PIPE="$P" SMCONFIGS="" TMO=300 timeout 600 ./test.sh 2>/dev/null | tail -1)" >> $T; done
NOK=$(grep -c ' 0 failures' $T); log "s27 test.sh: $NOK of 2 at 0 failures"
[ "$NOK" = 2 ] || { log "s27 tests failed, stopping"; exit 1; }
R=results/s27-$H.txt; { lscpu | grep -E "Model name|^CPU\(s\)"; echo "engine $(cat $E/.commit 2>/dev/null)"; } > $R
run() { local tag=$1; shift
  echo "== $tag: cpus 140, E=36, $*" >> $R
  /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" taskset -c 0-139 $E/bin/hydra 36 -t 140 -v -TP 1 "$@" 2>&1 | grep -vE "^ *$" >> $R
  log "s27 $tag: $(tail -40 $R | grep -o 'time=[0-9.]*' | tail -1)"; }
run "b" $B
run "b per-depth" $B $WA
run "c" $C
run "c per-depth" $C $WA
run "c per-depth, teams of 5 at 4096-8192" $C5 $WA
run "c per-depth, teams of 5, napping teams above 8192, flat" $C5 $WA $TBO -TBQ 1
run "c per-depth, teams of 5, napping teams above 8192, hub" $C5 $WA $TBO -TBQ 0
run "c again" $C
log "SESSION DONE"
