#!/usr/bin/env bash
# v2 scaling pass. Writes results/<host>-bench2.txt
cd ~/engine && make -s all >/dev/null
out=results/$(hostname)-bench2.txt; mkdir -p results; : > $out
./test.sh >> $out 2>&1
for e in 30 32; do
  echo "== E=$e 1 thread" >> $out; bin/hydra $e -p 1000000000 -v >> $out 2>&1
  for c in "-t 128 -p 32" "-t 128 -p 128" "-t 128 -p 512" "-t 128 -p 32 -l 2" "-t 128 -p 32 -l 4" "-t 128 -p 32 -s 4096"; do
    echo "== E=$e $c" >> $out; bin/hydra $e $c -v >> $out 2>&1; done
done
for e in 34 36; do echo "== E=$e -t 128 -p 32" >> $out; bin/hydra $e -t 128 -p 32 -v >> $out 2>&1; done
echo DONE >> $out
