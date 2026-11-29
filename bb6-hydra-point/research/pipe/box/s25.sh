#!/usr/bin/env bash
# Session 25 (run box i8ge.48xlarge, 192 Graviton4 cores, THP always, ~25 min with the bootstrap; after DISK's
# rehearsal 3): the chain configuration for the next rehearsal, on next2 (next + sums 95ecbae + pipe 6a7fc93 with the
# team fixes on SUMS's paths; SUMS's r2 defaults). All arms: -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 (+ -TP 1 -v for the tables):
#   a  B(r,512), team 8 at K = 512        b  the same, team 6
#   c  B(r,256), 26 stages, teams of 6 at K = 256 and 512 (25 fewer pinned threads)
#   d  the best of a, b, c with 6 FLINT threads per big product (-w 6)      e  a without -WS 1
#   f  a with bigger teams where -SM still waits (lead, SUMS's r2: +2.4 s at K = 2,048-8,192). Teams of 4 use ~0.70
#      (K = 4,096) and ~0.72 (8,192) of their windows, so a's own waits decide: -TK 8192 4 (teams of 6 back at 4,096)
#      if K = 4,096 waits more than 8,192, else no cap (teams of 6 at both)
# 2^36 each (2^34 for a and c: the fixed cost per run of each shape). Before the arms: crttest (team products against
# flint_mpn_mul, plain and fused, teams to 12), SUMS's fusetest (teams of 8 and 16, every -TQ x -TC) and test.sh with
# a's and c's full option lines (real teams here).
# Abort check: an arm whose K = 512 team did not do its products with the range CRT stops the session.
#   nohup bash pipe/box/s25.sh > results/s25.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt; E=engine-next2
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
(cd $E && make -j64 bin/hydra bin/hydra_ref bin/fusetest > ../results/build25.log 2>&1) || { log "s25 build failed"; tail -5 results/build25.log >> $PG; exit 1; }
mkdir -p pipe/bin; F=$E/deps; gcc -O2 -march=native -DHAVE_TEAM_SUM -I$F/src/flint-3.4.0/src -I$F/flint/include -I$E/fftp -o pipe/bin/crttest_next2 pipe/crttest.c $E/fftp/hp_team.c \
  -L$F/flint/lib -Wl,-rpath,$(readlink -f $F/flint/lib) -lflint -lgmp -lpthread -lm >> results/build25.log 2>&1 || { log "s25 crttest build failed"; exit 1; }
log "s25 built"
T=results/s25test-$H.txt; : > $T
timeout 300 pipe/bin/crttest_next2 12 40 256 512 1024 > results/s25crt-$H.txt 2>&1; CT=$?
echo "== crttest: $(tail -1 results/s25crt-$H.txt) (exit $CT)" >> $T
for tq in 0 1; do for tc in 0 1; do for t in 8 16; do       # SUMS's fusetest: fused and plain team products against GMP
  FUSE_TQ=$tq FUSE_TC=$tc timeout 300 $E/bin/fusetest 100 $t > results/s25fuse.txt 2>&1 || CT=1
  echo "== fusetest TQ $tq TC $tc team $t: $(tail -1 results/s25fuse.txt)" >> $T; done; done; done
C="-UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PI 1000"
A="-PK 512 -PC 16 -TF 1 8 $C"
B="-PK 512 -PC 16 -TF 1 6 $C"
CC="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 $C"
EE="-PK 512 -PC 16 -TF 1 8 -UW 1 -TK 4096 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -PI 1000"
for P in "$A" "$CC"; do echo "== test.sh PIPE=$P: $(cd $E && PIPE="$P" SMCONFIGS="" TMO=300 timeout 600 ./test.sh 2>/dev/null | tail -1)" >> $T; done
NOK=$(grep -c ' 0 failures' $T)
log "s25 tests: crttest and fusetest exit $CT, test.sh $NOK of 2 at 0 failures"
[ $CT = 0 ] && [ "$NOK" = 2 ] || { log "s25 tests failed, stopping"; exit 1; }
R=results/s25-$H.txt
{ lscpu | grep -E "Model name|^CPU\(s\)|Socket|NUMA node"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; echo "engine $(cat $E/.commit 2>/dev/null)"; } > $R
START=$(date +%s); LIMIT=${LIMIT:-900}               # seconds of runs after the tests
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
crt_ok() {   # the K = 512 team's products: all with the range CRT?
  awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} /^== / {f = 0} f && /^team d[0-9]+ K=512 / {
      match($0, /size [0-9]+: [0-9]+ team products/); split(substr($0, RSTART, RLENGTH), a, " "); n = a[3] + 0;
      match($0, /range CRT [0-9]+/); split(substr($0, RSTART, RLENGTH), b, " "); r = b[3] + 0; found = 1 }
    END { exit !(found && n > 0 && r >= 0.9 * n) }' $R; }
declare -A OPTS
run() { local tag=$1 est=$2 Ex=$3; shift 3
  if [ $(( $(date +%s) - START + est )) -gt $LIMIT ]; then log "skipped $tag (time)"; return; fi
  local nc=${NCPU:-192} ts=""; [ "$nc" != 192 ] && ts="taskset -c 0-$((nc - 1))"
  OPTS["$tag"]="$*"
  echo "== $tag: cpus $nc, E=$Ex, $*" >> $R
  /usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" $ts $E/bin/hydra $Ex -t $nc -v -TP 1 "$@" 2>&1 | grep -vE "^ *$" >> $R
  log "s25 $tag: $(t_of "$tag")"
  crt_ok "$tag" || { log "s25 ABORT: $tag's K = 512 products were not on the range CRT"; exit 1; }; }
run "a E34" 40 34 $A
run "a" 100 36 $A
run "c E34" 40 34 $CC
run "c" 110 36 $CC
run "b" 100 36 $B
run "e" 100 36 $EE
TKC=$(python3 -I pipe/box/tab25.py --tk $R)                    # 8192 or none, from a's waits at K = 4,096 / 8,192
case $TKC in 8192) FF="-PK 512 -PC 16 -TF 1 8 -UW 1 -TK 8192 4 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PI 1000";;
             *) TKC=none; FF="-PK 512 -PC 16 -TF 1 8 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PI 1000";; esac
log "s25 f: -TK $TKC (a's waits: $(python3 -I pipe/box/tab25.py --tkw $R))"
run "f (-TK $TKC)" 100 36 $FF
BEST=$(python3 -I pipe/box/tab25.py --best $R)                # a, b or c: the lowest long-run rate
case $BEST in a) D="$A";; b) D="$B";; c) D="$CC";; *) D="$A"; BEST=a;; esac
log "s25 best of a, b, c: $BEST"
run "d ($BEST, -w 6)" 110 36 $D -w 6
# g: the best arm so far, confined to the cpus it would have beside a 52-cpu disk set (lead: rehearsal 3 with -DC 44
# gave the chain side 64 cpus; -DC applies only with disk depths, so taskset 0-139 here: ~59 free beside the pinned)
G=$(python3 -I pipe/box/tab25.py --bestall $R); log "s25 best so far: $G"
[ -n "${OPTS[$G]:-}" ] && NCPU=140 run "g ($G, cpus 0-139)" 110 36 ${OPTS[$G]}
run "a again" 100 36 $A
case $BEST in b) run "b again" 100 36 $B;; c) run "c again" 110 36 $CC;; esac
log "SESSION DONE"
