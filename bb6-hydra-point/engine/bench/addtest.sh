#!/usr/bin/env bash
# disk-add speed with and without preallocation, 2^34 forced disk (RAMK 2^22)
cd ~/engine; DA=$(ls -d /mnt/d* | tr '\n' ',' | sed 's/,$//'); out=/tmp/addtest.txt; : > $out
for v in pre nopre pre nopre; do
  if [ $v = nopre ]; then export OOC_NOPREALLOC=1; else unset OOC_NOPREALLOC; fi
  echo "[$v]" >> $out; bin/hydra 34 -t $(nproc) -M 4194304 -D $DA -v -o /mnt/d0/o34 2>&1 | grep -E "^N=|disk depths" | cut -c1-140 >> $out
  sha256sum < /mnt/d0/o34 | cut -c1-16 >> $out; rm -f /mnt/d0/o34
done; echo DONE >> $out
