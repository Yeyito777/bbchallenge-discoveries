#!/usr/bin/env bash
# Hardware session on an NVMe box (i7ie / i8ge): drives, fio, FLINT speed, in-RAM engine, out-of-core multiply.
# Writes results/<type>-hw.txt as it goes.
cd ~/engine
T=$(cat /sys/devices/virtual/dmi/id/product_name 2>/dev/null | tr -d ' ' || hostname); T=${T:-box}
out=results/$T-hw.txt; mkdir -p results; : > $out
log() { echo "== $*" >> $out; }
NP=$(nproc)
log "$(lscpu | grep -E 'Model name|^CPU\(s\)|Thread|L3' | tr -s ' ' | tr '\n' ';')"; free -g | head -2 >> $out
make -s all >/dev/null 2>&1 || { log "BUILD FAILED"; make all >> $out 2>&1; }
log "test"; ./test.sh 75 4097 100003 3333333 25000001 2>&1 | tail -1 >> $out
# drives: instance-store NVMe, one xfs each
DEVS=$(lsblk -dn -o NAME,MODEL | grep -i "instance storage" | awk '{print "/dev/"$1}')
i=0; DIRS=""
for d in $DEVS; do sudo mkfs.xfs -f -q $d && sudo mkdir -p /mnt/d$i && sudo mount -o noatime $d /mnt/d$i && sudo chown $USER /mnt/d$i && DIRS="$DIRS /mnt/d$i"; i=$((i+1)); done
log "drives: $i ($DEVS)"
# fio: all drives at once, one job per drive
fj() { local rw=$1 bs=$2 qd=$3; local args=""; for d in $DIRS; do args="$args --name=$(basename $d) --directory=$d"; done
  fio --rw=$rw --bs=$bs --iodepth=$qd --ioengine=libaio --direct=1 --size=20G --runtime=25 --time_based --group_reporting \
      --numjobs=1 $args 2>&1 | grep -E "READ:|WRITE:" | sed "s/^/  fio $rw $bs qd$qd: /" >> $out; }
log "fio"; fj write 1M 32; fj read 1M 32; fj randread 256k 32; fj randwrite 256k 32; fj randrw 512k 32
for d in $DIRS; do rm -f $d/*; done
# FLINT multiply
log "mulbench 1 thread"; bin/mulbench 24 1 2>&1 | tail -3 >> $out
log "mulbench2 latency vs threads"; bin/mulbench2 9 20 >> $out 2>&1
# in-RAM engine
for e in 32 34 36; do log "hydra E=$e -t $NP"; bin/hydra $e -t $NP -v 2>&1 | grep -E "main thread|^N=" >> $out; done
log "hydra E=32 1 thread"; bin/hydra 32 -p 1000000000 2>&1 | grep "^N=" >> $out
# out-of-core multiply, files striped over all drives, O_DIRECT
DA=""; for d in $DIRS; do DA="$DA -d $d"; done
log "ooc check in RAM"; bin/oocbench 16777216 26591232 -t $NP -l2 14 -M 256 -G 4 >> $out 2>&1
log "ooc check files"; bin/oocbench 268435456 268435456 -t $NP -l2 18 -M 512 -G 8 $DA -direct >> $out 2>&1
for sz in "1073741824 1073741824 -l2 19" "4294967296 4294967296 -l2 20" "4294967296 6807355392 -l2 20" "8589934592 8589934592 -l2 21"; do
  log "ooc $sz"; bin/oocbench ${sz} -t $NP -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1; done
log "ooc 2^32 tile variants"
bin/oocbench 4294967296 4294967296 -l2 20 -t $NP -M 1024 -G 16 $DA -direct -nocheck >> $out 2>&1
bin/oocbench 4294967296 4294967296 -l2 20 -t $((NP*2)) -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1
echo DONE >> $out
