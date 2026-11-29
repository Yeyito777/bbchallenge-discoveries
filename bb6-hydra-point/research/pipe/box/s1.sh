#!/usr/bin/env bash
# Session 1, coarse (owner's rule: cheap measurements, a few deciding configurations). Box side, from ~/w, on a
# 32-48 core Graviton4 dev box:   nohup bash pipe/box/s1.sh > results/s1.log 2>&1 &
# Steps (progress in results/progress.txt): builds; brief kernel tests at the shapes used; six standalone pipeline
# configurations for 12 s each; the engine's test.sh with the pipeline off and on; the engine at 2^32 for every
# configuration, then at 2^34 for the baseline and the two fastest, and a repeat of the fastest.
set -u
cd ~/w; mkdir -p results; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
log "start, $NC cores"
(cd pipe && make -j16 all tsan > ../results/build-pipe.log 2>&1) || { log "pipe build failed"; exit 1; }
for e in engine-base engine-pipe; do (cd $e && make -j16 bin/hydra bin/hydra_ref > ../results/build-$e.log 2>&1) || { log "$e build failed"; exit 1; }; done
log built

STEPS=${STEPS:-tests bench engtest engtime}
has() { case " $STEPS " in *" $1 "*) return 0;; esac; return 1; }
T=results/tests-$H.txt
has tests && (
  lscpu | grep -E "Model name|^CPU\(s\)|Thread|NUMA node\(s\)|L3"
  cd pipe
  for m in 0 1 2; do ./bin/pipetest -S 26 -c 16 -K 256 -m $m -n 600 -p 50 -cpu 0; done
  ./bin/pipetest -S 26 -c 16 -K 256 -m 2 -k 0 -pf 2 -n 300 -p 0 -cpu 0
  ./bin/pipetest_relst -S 26 -c 16 -K 256 -m 1 -pf 1 -n 300 -p 0 -cpu 0
  ./bin/pipetest -S 26 -c 32 -K 512 -m 2 -n 400 -p 40 -cpu 0
  ./bin/pipetest -S 26 -c 8 -K 128 -m 2 -n 400 -p 40 -cpu 0
  ./bin/pipetest -S 44 -c 16 -K 448 -m 2 -n 300 -p 30 -cpu 0
  ./bin/pipetest_stress -S 44 -c 16 -K 448 -m 2 -n 150 -p 10 -cpu 0
  ./bin/pipetest_stress -S $((2 * NC)) -c 4 -K 128 -m 1 -n 150 -p 10
  for m in 1 2; do TSAN_OPTIONS=halt_on_error=1 setarch $(uname -m) -R ./bin/pipetest_tsan -S 12 -c 16 -K 128 -m $m -n 60 -p 0 2>&1 | tail -2; done
) > $T 2>&1
has tests && log "tests: $(grep -c ' 0 failures' $T) runs with 0 failures, $(grep -c 'FAIL\|failed\|WARNING' $T) problems"

B=results/bench-$H.txt
has bench && (
  cd pipe
  for a in "-S 26 -c 16 -K 256 -m 2" "-S 26 -c 16 -K 256 -m 1" "-S 26 -c 16 -K 256 -m 0" "-S 26 -c 32 -K 512 -m 2" \
           "-S 26 -c 16 -K 128 -n 331 -m 2" "-S 26 -c 8 -K 128 -m 2"; do
    ./bin/pipebench $a -secs 12 -cpu 0
  done
) > $B 2>&1
has bench && log "bench done"

E=results/engtest-$H.txt
has engtest && {
  echo "== engine-pipe test.sh (pipeline off)"; (cd engine-pipe && ./test.sh | tail -1)
  for P in "-PK 256 -PC 16 -PM 2" "-PK 128 -PC 16 -PM 1 -PA -PS 26" "-PK 512 -PC 32 -PM 2"; do
    echo "== engine-pipe test.sh PIPE=$P"; (cd engine-pipe && PIPE="$P" ./test.sh | tail -1)
  done
} > $E 2>&1
has engtest && log "engine tests: $(grep -c ' 0 failures' $E) of 4 suites at 0 failures"

R=results/engtime-$H.txt
has engtime || { log "SESSION DONE"; exit 0; }
run() { local tag=$1; shift; echo "== $tag: $*"; /usr/bin/time -f "time(1): %e s wall, %U user, %S sys, %M KB maxrss" "$@" 2>&1 | grep -vE "^ *$"; }
CF=("-PK 256 -PC 16 -PM 2" "-PK 256 -PC 16 -PM 2 -k 256 -TL 256 -R 2" "-PK 128 -PC 16 -PM 2 -PA -PS 26" "-PK 512 -PC 32 -PM 2")
{
  run "E=32 base" engine-base/bin/hydra 32 -t $NC -v
  run "E=32 off -PT 256" engine-pipe/bin/hydra 32 -t $NC -v -PT 256
  for P in "${CF[@]}"; do run "E=32 pipe" engine-pipe/bin/hydra 32 -t $NC -v $P; done
} > $R 2>&1
log "engine 2^32 done"
# the two fastest pipeline configurations at 2^32 go on to 2^34
best=$(awk '/^== E=32 pipe:/ { sub(/^== E=32 pipe: engine-pipe\/bin\/hydra 32 -t [0-9]+ -v /, ""); c = $0 } /^N=/ && c != "" { split($0, a, "time="); split(a[2], b, " "); print b[1] "|" c; c = "" }' $R | sort -n | head -2 | cut -d'|' -f2)
{
  run "E=34 base" engine-base/bin/hydra 34 -t $NC -v
  while IFS= read -r P; do [ -n "$P" ] && run "E=34 pipe" engine-pipe/bin/hydra 34 -t $NC -v $P; done <<< "$best"
  P1=$(head -1 <<< "$best"); run "E=34 pipe repeat" engine-pipe/bin/hydra 34 -t $NC -v $P1
} >> $R 2>&1
log "engine 2^34 done"
log "SESSION DONE"
