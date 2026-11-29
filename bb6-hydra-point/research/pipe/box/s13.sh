#!/usr/bin/env bash
# Session 13 (scaling, either box): processor time per step against the thread count when nobody spins.
# Baseline path of engine-pipe 025c35f: pipeline off, teams off (-T 1), workers blocking (-B), 1 FLINT thread per
# product (-w 1), OpenMP threads passive, no pinning (-P: every thread floats inside the taskset mask; pinned, the
# workers without a core of their own inherited main's one-core mask); C cores via taskset, one per physical core.
# C = 1: no workers at all (-p 10^9, as the old one-thread result). C >= 2: workers at K >= PARK (1024).
#   nohup bash pipe/box/s13.sh TAG > results/s13-TAG.log 2>&1 &
set -u
cd ~/w; mkdir -p results; T=${1:-box}; PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-pipe && make -j32 bin/hydra bin/hydra_ref > ../results/build13-$T.log 2>&1) || { log "s13 build failed"; exit 1; }
CORES=($(for c in $(seq 0 $(( $(nproc) - 1 ))); do f=$(cut -d, -f1 /sys/devices/system/cpu/cpu$c/topology/thread_siblings_list | cut -d- -f1); [ "$f" = "$c" ] && echo $c; done))
NCORE=${#CORES[@]}
cl() { echo "${CORES[@]:0:$1}" | tr ' ' ','; }
export OMP_WAIT_POLICY=PASSIVE
R=results/s13-$T.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|Thread\(s\) per core|NUMA node|L3"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; echo "physical cores $NCORE"; } > $R
run() { local tag=$1 C=$2 E=$3; shift 3; local o; if [ "$C" = 1 ]; then o="-t 1 -p 1000000000"; else o="-t $C -p 1024"; fi
  echo "== $tag: C=$C E=$E taskset -c $(cl $C) hydra $E -v -B -P -T 1 -w 1 -PF 1 $o $*" >> $R
  taskset -c $(cl $C) engine-pipe/bin/hydra $E -v -B -P -T 1 -w 1 -PF 1 $o "$@" 2>&1 | grep -vE "^ *$" >> $R; }
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
CS=""; for C in 1 2 4 8 16 24 32 48; do [ $C -le $NCORE ] && CS="$CS $C"; done
for C in $CS; do [ "$C" = 1 ] && [ -n "${SKIP1:-}" ] && continue; run "C$C E32" $C 32; done
log "s13 $T 2^32: $(for C in $CS; do echo -n "C$C $(t_of "C$C E32") "; done)"
run "C8 E32 p256" 8 32 -p 256
run "C32 E32 p256" 32 32 -p 256
for C in $CS; do
  t=$(t_of "C$C E32"); if awk -v t="$t" 'BEGIN { exit !(t * 4.6 < 330) }'; then run "C$C E34" $C 34; fi
done
log "s13 $T 2^34: $(for C in $CS; do echo -n "C$C $(t_of "C$C E34") "; done)"
run "C32 E34 w4" 32 34 -w 4
run "C16 E34 repeat" 16 34
run "C32 E34 repeat" 32 34
log "s13 $T extra: C8p256 $(t_of 'C8 E32 p256') C32p256 $(t_of 'C32 E32 p256') C32w4 $(t_of 'C32 E34 w4') rep16 $(t_of 'C16 E34 repeat') rep32 $(t_of 'C32 E34 repeat')"
log "SESSION DONE $T"
