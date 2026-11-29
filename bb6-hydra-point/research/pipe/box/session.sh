#!/usr/bin/env bash
# box side: one chained session so the box is never idle. Results in ~/w/results/<step>-<host>.txt, a line per step
# in ~/w/results/progress.txt.   nohup bash pipe/box/session.sh "tests bench engtest engtime" > results/session.log 2>&1 &
set -u
cd ~/w; mkdir -p results; H=$(hostname)
for step in ${1:-tests bench engtest engtime}; do
  echo "$(date -u +%H:%M:%S) start $step" >> results/progress.txt
  case $step in
    tests) bash pipe/box/tests.sh > results/tests-$H.txt 2>&1 ;;
    bench) bash pipe/box/bench.sh > results/bench-$H.txt 2>&1 ;;
    engtest) bash pipe/box/engine.sh tests > results/engtest-$H.txt 2>&1 ;;
    engtime) bash pipe/box/engine.sh time "${ENGE:-30 32}" > results/engtime-$H.txt 2>&1 ;;
  esac
  echo "$(date -u +%H:%M:%S) done $step" >> results/progress.txt
done
echo "$(date -u +%H:%M:%S) SESSION DONE" >> results/progress.txt
