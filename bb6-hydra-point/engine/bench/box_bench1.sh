#!/usr/bin/env bash
# First box pass: correctness, mul latency vs threads, engine scaling. Writes results/<host>-bench1.txt
cd ~/engine && make -s all bin/mulbench2 >/dev/null
out=results/$(hostname)-bench1.txt; mkdir -p results; : > $out
lscpu | grep -E "Model name|^CPU\(s\)" >> $out
./test.sh >> $out 2>&1
bin/mulbench2 6 22 >> $out 2>&1
bin/mulbench 26 1 >> $out 2>&1
for e in 30 32 34; do
  bin/hydra $e -p 1000000000 -v >> $out 2>&1                       # 1 thread, no workers
  for p in 16384 1024; do for w in 1 4 8; do bin/hydra $e -p $p -t 128 -w $w >> $out 2>&1; done; done
done
echo DONE >> $out
