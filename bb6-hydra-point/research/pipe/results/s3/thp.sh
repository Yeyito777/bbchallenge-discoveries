#!/usr/bin/env bash
# add-on: the same runs with transparent huge pages always (as the run box sessions use)
cd ~/w; H=$(hostname); PG=results/progress.txt
while ! grep -q "SESSION DONE" $PG; do sleep 2; done
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
echo "$(date -u +%H:%M:%S) THP: $(cat /sys/kernel/mm/transparent_hugepage/enabled)" >> $PG
P512="-PK 512 -PC 16 -TF 1 8 -PI 1000"
run() { local tag=$1; shift; echo "== $tag: $*"; "$@" 2>&1 | grep -vE "^ *$"; }
{
  run "THP E=34 base" engine-base/bin/hydra 34 -t 192 -v
  run "THP E=34 B(r,512)" engine-pipe/bin/hydra 34 -t 192 -v $P512
  run "THP E=36 B(r,512)" engine-pipe/bin/hydra 36 -t 192 -v $P512
} > results/s3thp-$H.txt 2>&1
echo "$(date -u +%H:%M:%S) THP runs done: $(grep -o "time=[0-9.]*" results/s3thp-$H.txt | tr "\n" " ")" >> $PG
echo "$(date -u +%H:%M:%S) THP DONE" >> $PG
