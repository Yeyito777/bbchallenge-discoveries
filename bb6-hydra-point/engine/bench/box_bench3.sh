#!/usr/bin/env bash
cd ~/engine && make -s all >/dev/null
out=results/$(hostname)-bench3.txt; mkdir -p results; : > $out
./test.sh 75 4097 100003 3333333 25000001 >> $out 2>&1
for e in 30 32; do
  for c in "-t 128" "-t 128 -P" "-t 128 -A 1000000000000" "-t 128 -p 128" "-t 128 -W 1000000" "-t 128 -p 64 -W 32768"; do
    echo "== E=$e $c" >> $out; bin/hydra $e ${c} -v >> $out 2>&1; done
done
echo DONE >> $out
