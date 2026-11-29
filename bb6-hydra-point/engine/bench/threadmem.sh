#!/usr/bin/env bash
# One 2^34 x 2^34 out-of-core product (256 GB) on the 16 drives, at several (per-thread buffer GB, threads) pairs:
# how the multiply's speed depends on its thread count (synchronous I/O per thread) at a fixed RAM per product.
#   bench/threadmem.sh "MEM:THREADS ..."
cd ~/engine; mkdir -p results; out=results/threadmem-$(hostname -s).txt; echo "== $(date -u +%T)" >> $out
D=$(ls -d /mnt/d* | sort -V | sed 's/^/-d /' | paste -sd' ')
for c in $1; do
  m=${c%:*} t=${c#*:}; for d in /mnt/d*; do sudo rm -rf $d/*; done
  echo -n "mem $m GB x $t threads: " >> $out
  OOCB_FAST=1 bin/oocbench 17179869184 17179869184 $D -direct -t $t -mem $m -nocheck -prime 2305843009213693951 2>&1 | tail -1 | cut -c1-260 >> $out
done
for d in /mnt/d*; do sudo rm -rf $d/*; done; echo DONE >> $out
