#!/bin/bash
# Hydra Point full run (BOX=hpa, i8ge.48xlarge). Add -r as $1 to resume.
grep -q "\[always\]" /sys/kernel/mm/transparent_hugepage/enabled || { echo "THP NOT always"; exit 1; }
ulimit -n 1048576 || exit 1
cd ~/engine
D=$(ls -d /mnt/d* | sort -V | paste -sd,)
CH="-PK 256 -PC 16 -k 192 -TL 192 -TF 2 6 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PBP 2000000"
export OOC_PBP=1 OOC_PBP_GB=250 OOC_PBP_TOTAL_GB=500 OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0
exec bin/hydra -n 114817814715809 -b 1 -t 192 -D "$D" -M 60000000 -C -Z 3 \
  -U 40 -H 12000 -HK 5 -O 20 -XB 650 -DC 64 $CH \
  -G ~/run.log -o ~/result.bin -v ${1:-} > ~/run.out 2>> ~/run.err
