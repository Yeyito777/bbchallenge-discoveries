#!/usr/bin/env bash
cd ~/engine && make -s all >/dev/null
out=results/$(hostname)-exp5.txt; : > $out
for e in 30 32 34; do for c in "-t 128" "-t 128 -p 64" "-t 128 -p 16"; do
  echo "== E=$e $c" >> $out; bin/hydra $e ${c} -v >> $out 2>&1; done; done
echo DONE >> $out
