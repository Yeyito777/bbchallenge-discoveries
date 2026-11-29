#!/usr/bin/env bash
# Decisive session on i8ge.48xlarge: 16 drives, engine at scale with and without teams, out-of-core multiply.
cd ~/engine
T=$(cat /sys/devices/virtual/dmi/id/product_name 2>/dev/null | tr -d ' '); T=${T:-$(hostname)}
out=results/$T-hw3.txt; mkdir -p results; : > $out
log() { echo "== $(date -u +%H:%M:%S) $*" >> $out; }
NP=$(nproc)
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled >/dev/null
log "$(lscpu | grep -E 'Model name|^CPU\(s\)|Thread|L3' | tr -s ' ' | tr '\n' ';') THP=$(cat /sys/kernel/mm/transparent_hugepage/enabled)"
make -s all >/dev/null 2>&1 || { log "BUILD FAILED"; make all >> $out 2>&1; }
log "test"; ./test.sh 2>&1 | tail -1 >> $out
DEVS=$(lsblk -dn -o NAME,MODEL | grep -i "instance storage" | awk '{print "/dev/"$1}')
i=0; DIRS=""; for d in $DEVS; do sudo mkfs.xfs -f -q $d && sudo mkdir -p /mnt/d$i && sudo mount -o noatime $d /mnt/d$i && sudo chown $USER /mnt/d$i && DIRS="$DIRS /mnt/d$i"; i=$((i+1)); done
log "drives: $i"
fj() { local rw=$1 bs=$2 qd=$3 rt=$4; local args=""; for d in $DIRS; do args="$args --name=$(basename $d) --directory=$d"; done
  fio --rw=$rw --bs=$bs --iodepth=$qd --ioengine=libaio --direct=1 --size=20G --runtime=$rt --time_based --group_reporting --numjobs=1 $args 2>&1 | grep -E "READ:|WRITE:" | sed "s/^/  fio $rw $bs qd$qd ${rt}s: /" >> $out; }
log "fio"; fj write 1M 32 25; fj read 1M 32 25; fj randrw 512k 32 25; fj randrw 4M 16 120
for d in $DIRS; do rm -f $d/*; done
for e in 34 36; do for c in "" "-T 1"; do log "hydra E=$e -t $NP $c"; bin/hydra $e -t $NP $c -v 2>&1 | grep -E "cpus|main thread|^N=" >> $out; done; done
log "hydra E=37 -t $NP"; bin/hydra 37 -t $NP -v >> $out 2>&1
DA=""; for d in $DIRS; do DA="$DA -d $d"; done
log "ooc check files"; bin/oocbench 134217728 134217729 -t $NP -l2 17 -M 512 -G 8 $DA -direct >> $out 2>&1
for sz in "4294967296 4294967296 -l2 20" "8589934592 8589934592 -l2 21" "17179869184 17179869184 -l2 21"; do
  log "ooc $sz"; bin/oocbench ${sz} -t $NP -M 512 -G 16 $DA -direct -nocheck >> $out 2>&1; done
log "mulbench 1 thread"; bin/mulbench 24 1 2>&1 | tail -2 >> $out
echo DONE >> $out
