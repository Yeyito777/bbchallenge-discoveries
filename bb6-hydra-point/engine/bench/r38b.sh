#!/usr/bin/env bash
# 2^38 forced disk again after the alignment fix (compare 670 s before; 574 s in RAM)
cd ~/engine; DA=$(ls -d /mnt/d* | tr '\n' ',' | sed 's/,$//')
bin/hydra 38 -t $(nproc) -M 268435456 -D $DA -v -o /mnt/d0/o38 > /tmp/r38b.txt 2>&1
sha256sum < /mnt/d0/o38 >> /tmp/r38b.txt; rm -f /mnt/d0/o38; echo DONE >> /tmp/r38b.txt
