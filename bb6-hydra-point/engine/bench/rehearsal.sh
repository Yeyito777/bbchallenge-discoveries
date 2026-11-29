#!/usr/bin/env bash
# Dress rehearsal on i8ge.48xlarge (drives /mnt/d*). results/<type>-rehearsal.txt
#  1. test suites; 2. 2^38 in RAM (checks on and off) vs forced disk (4 disk depths), full bytes;
#  3. 2^40 with real disk depths (RAMK 2^30: RAM part ~ a 2^38 run), with checkpoints; killed mid-run, resumed;
#  4. 2^40 again with RAMK 2^29 (5 disk depths), no kill: must give the same bytes.
cd ~/engine && mkdir -p results
T=$(cat /sys/devices/virtual/dmi/id/product_name 2>/dev/null | tr -d ' '); out=results/$T-rehearsal.txt; : > $out
log() { echo "== $(date -u +%H:%M:%S) $*" >> $out; }
NP=$(nproc); DA=$(ls -d /mnt/d* | tr '\n' ',' | sed 's/,$//'); O=/mnt/d0/out
clean() { for d in ${DA//,/ }; do find $d -maxdepth 1 -type f ! -name 'out*' -delete; done; }
log "test"; ./test.sh 75 100003 3333333 25000001 2>&1 | tail -1 >> $out
log "test_disk"; DISKS=$DA ./test_disk.sh 1000037 25000001 2>&1 | tail -1 >> $out; clean
exec 9>/tmp/hydra-disk-test.lock; flock -n 9 || { echo "another disk test is running"; exit 1; }
DD_=""; for d in ${DA//,/ }; do DD_="$DD_ -d $d"; done
log "ooc 2^33^2, new fix-up (was 109.9 s, 22.0x)"; bin/oocbench 8589934592 8589934592 -t $NP -mem 4 $DD_ -direct -nocheck -prime 2305843009213693951 >> $out 2>&1
log "ooc 2^33^2, + cached B transform (2nd product timed)"; bin/oocbench 8589934592 8589934592 -t $NP -mem 4 $DD_ -direct -nocheck -bhat 2 -prime 2305843009213693951 >> $out 2>&1
log "2^38 in RAM, checks off"; bin/hydra 38 -t $NP -Q 1 -v 2>&1 | grep -E "^N=" >> $out
log "2^38 in RAM, checks on"; bin/hydra 38 -t $NP -v -o $O.38ram 2>&1 | grep -E "^N=|checked" >> $out; sha256sum < $O.38ram | cut -c1-64 >> $out
log "2^38 disk, RAMK 2^28"; bin/hydra 38 -t $NP -M 268435456 -D $DA -C -G results/$T-r38.log -v -o $O.38disk 2>&1 | grep -E "^N=|checked|disk depths|FAIL" >> $out
sha256sum < $O.38disk | cut -c1-64 >> $out; cmp -s $O.38ram $O.38disk && echo "  2^38 MATCH" >> $out || echo "  2^38 DIFFER" >> $out; rm -f $O.38ram $O.38disk; clean
log "2^40 disk, RAMK 2^30, checkpoints, kill after 1500 s"
timeout -s KILL 1500 bin/hydra 40 -t $NP -M 1073741824 -D $DA -C -G results/$T-r40a.log -v -o $O.40a > results/$T-r40a.out 2>&1
log "  killed rc=$? after $(grep -c ckpt results/$T-r40a.log) checkpoints, $(ls /mnt/d0 | wc -l) files on d0"
log "2^40 resume"; bin/hydra 40 -t $NP -M 1073741824 -D $DA -r -G results/$T-r40a.log -v -o $O.40a 2>&1 | grep -E "^N=|checked|disk depths|FAIL" >> $out
sha256sum < $O.40a | cut -c1-64 >> $out; clean
log "2^40 disk, RAMK 2^29, no kill"; bin/hydra 40 -t $NP -M 536870912 -D $DA -C -G results/$T-r40b.log -v -o $O.40b 2>&1 | grep -E "^N=|checked|disk depths|FAIL" >> $out
sha256sum < $O.40b | cut -c1-64 >> $out; cmp -s $O.40a $O.40b && echo "  2^40 MATCH" >> $out || echo "  2^40 DIFFER" >> $out
rm -f $O.40a $O.40b; clean
echo DONE >> $out
