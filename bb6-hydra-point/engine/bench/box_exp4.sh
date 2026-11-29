#!/usr/bin/env bash
cd ~/engine && make -s all >/dev/null
out=results/$(hostname)-exp4.txt; : > $out
for c in "-t 128" "-t 1 -w 1" "-t 128 -s 1" "-t 64" "-t 128 -p 100000000"; do
  echo "== E=32 $c" >> $out; bin/hydra 32 ${c} -v 2>&1 | grep -E "main thread|^N=" >> $out; done
echo DONE >> $out
