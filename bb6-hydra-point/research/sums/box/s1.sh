#!/usr/bin/env bash
# Session 1 (dev box, 48 Graviton4 cores, THP always): build; tests with -SM 1 (test.sh with the pipeline, test.sh with
# -SM 1 on every standard config, test_disk.sh and test_cert.sh with -SM 1); then 2^34 and 2^36, -SM off and on, in
# the B(r,256) configuration, with -v (per-depth profile) and /usr/bin/time (wall, processor time).
#   nohup bash sbox/s1.sh > results/s1.log 2>&1 &        (STEPS="tests time" by default; ES sizes, PSET "|"-separated
#   option sets, TAG names the timing file)
set -u
cd ~/w; mkdir -p results tmp; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-sums && make -j16 bin/hydra bin/hydra_ref > ../results/build1.log 2>&1) || { log "build failed"; exit 1; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)
{ lscpu | grep -E "Model name|^CPU\(s\)|NUMA node|L3"; echo "THP $(cat /sys/kernel/mm/transparent_hugepage/enabled)"; echo "physical cores $NC"; free -g | head -2; } > results/s1-machine.txt
log "built; $NC cores"
BASE=${BASE:-"-PK 256 -PC 16 -k 256 -TL 256 -PI 1000"}
for step in ${STEPS:-tests time}; do case $step in
tests)
  T=results/s1test.txt; : > $T
  echo "== test.sh PIPE=-PK 256 -PC 16 (standard configs with the pipeline, plus the SM block): $(cd engine-sums && PIPE="-PK 256 -PC 16" TMO=600 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -5)" >> $T
  log "test.sh pipe: $(tail -c 200 $T)"
  echo "== test.sh PIPE=-PK 256 -PC 16 -SM 1 (every standard config with -SM 1): $(cd engine-sums && PIPE="-PK 256 -PC 16 -SM 1" SMCONFIGS="" TMO=600 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -5)" >> $T
  log "test.sh SM: $(tail -c 200 $T)"
  echo "== test_disk.sh PIPE=-PK 256 -PC 16 -SM 1: $(cd engine-sums && PIPE="-PK 256 -PC 16 -SM 1" DISKDIR=$HOME/w/tmp TMO=600 ./test_disk.sh 2>&1 | grep -E 'FAIL|LEAK|checks' | tail -5)" >> $T
  log "test_disk SM: $(tail -c 200 $T)"
  echo "== test_cert.sh (its -SM configs; PIPE=-PK 256 -PC 16):" >> $T
  (cd engine-sums && PIPE="-PK 256 -PC 16" DISKDIR=$HOME/w/tmp TMO=600 ./test_cert.sh 2>&1 | grep -E 'BAD|MISSED|^[123]\.' ) >> $T
  log "test_cert: $(tail -n 3 $T | tr '\n' ' ' | cut -c1-300)"
  ;;
time)
  R=results/${TAG:-s1}time.txt; touch $R
  IFS='|' read -ra PL <<< "${PSET-|-SM 1}"; [ ${#PL[@]} = 0 ] && PL=("")
  for E in ${ES:-34 36}; do for P in "${PL[@]}"; do
    echo "== E=$E $BASE $P" >> $R
    /usr/bin/time -f "TIME wall %e s user %U s sys %S s maxrss %M KB" engine-sums/bin/hydra $E -t $NC $BASE $P -v >> $R 2>&1
    log "E=$E [$P]: $(grep -o 'N=.*' $R | tail -1) $(grep '^TIME' $R | tail -1)"
  done; done
  ;;
esac; done
log "SESSION DONE"
