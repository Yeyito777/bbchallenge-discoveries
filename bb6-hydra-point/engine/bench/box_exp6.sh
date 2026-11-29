#!/usr/bin/env bash
cd ~/engine && make -s all >/dev/null
out=results/$(hostname)-exp6.txt; : > $out
for e in 32 34; do for c in "-t 128 -A 2048" "-t 128 -A 8192" "-t 128 -A 32768" "-t 128 -A 8192 -P"; do
  echo "== E=$e $c" >> $out; bin/hydra $e ${c} -v >> $out 2>&1; done; done
echo DONE >> $out
