#!/usr/bin/env bash
# box side, from ~/w: engine suites with the pipeline off and on, then chain timings with the per-depth profile.
#   bash pipe/box/engine.sh tests > results/engtest-$(hostname).txt 2>&1
#   bash pipe/box/engine.sh time "30 32 34 36" > results/engtime-$(hostname).txt 2>&1
set -u
cd ~/w
for e in engine-base engine-pipe; do (cd $e && make -j8 bin/hydra bin/hydra_ref > ../build-$e.log 2>&1) || { echo "build $e failed"; exit 1; }; done
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)   # physical cores (stages never share a core)
if [ "$1" = tests ]; then
  echo "== engine-base test.sh"; (cd engine-base && ./test.sh | tail -2)
  echo "== engine-pipe test.sh (pipeline off)"; (cd engine-pipe && ./test.sh | tail -2)
  IFS='|' read -ra TS <<< "${TCFGS:--PK 256 -PC 16 -PM 1|-PK 128 -PC 16 -PM 2|-PK 128 -PC 8 -PU 16 -PM 0|-PK 512 -PC 32 -PM 2|-PK 128 -PC 16 -PM 1 -PA -PS 26}"
  for P in "${TS[@]}"; do
    echo "== engine-pipe test.sh PIPE=$P"; (cd engine-pipe && PIPE="$P" ./test.sh | tail -2)
  done
  echo "== engine-pipe test_disk.sh (off)"; (cd engine-pipe && ./test_disk.sh | tail -2)
  echo "== engine-pipe test_disk.sh PIPE=-PK 256"; (cd engine-pipe && PIPE="-PK 256 -PC 16" ./test_disk.sh | tail -2)
fi
if [ "$1" = time ]; then
  IFS='|' read -ra PS <<< "${CFGS:--PT 256|-PT 512|-PK 256 -PC 16 -PM 1|-PK 256 -PC 16 -PM 2|-PK 256 -PC 16 -PM 1 -k 256 -TL 256|-PK 128 -PC 16 -PM 1 -PA -PS 26|-PK 512 -PC 32 -PM 1|-PK 128 -PC 16 -PM 1}"
  for E in $2; do
    echo "== E=$E base"; engine-base/bin/hydra $E -t $NC -v 2>&1 | grep -vE "^ *$"
    for P in "${PS[@]}"; do echo "== E=$E pipe $P"; engine-pipe/bin/hydra $E -t $NC $P -v 2>&1 | grep -vE "^ *$"; done
  done
fi
echo DONE
