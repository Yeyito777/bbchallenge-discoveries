#!/usr/bin/env bash
# Session 4 (new dev box after session 2's box was reclaimed, engine 3de0773): build; fusetest; the 2^36 pair (off,
# -SM 1) in one session; 2^34 in the B(r,128) team layout (off, -SM 1, -SMTS 128, -SMF 1); then the tests lost with
# session 2 (test_disk.sh and test_cert.sh with -SM) and the team tests (test.sh SM block with teams, -SMTS, -SMF).
#   nohup bash sbox/s4.sh > results/s4.log 2>&1 < /dev/null &
cd ~/w; mkdir -p results tmp; PG=results/progress.txt; log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
(cd engine-sums && make -j16 bin/hydra bin/hydra_ref bin/fusetest > ../results/build4.log 2>&1) || { log "s4 build failed"; exit 1; }
T=results/s4test.txt; : > $T
for t in 2 4 8 12; do engine-sums/bin/fusetest 100 $t >> $T 2>&1; done
log "s4 fusetest: $(grep -c ' 0 bad' $T) of 4 at 0 bad"
TAG=s4 STEPS=time ES=36 PSET="|-SM 1" bash sbox/s1.sh
TAG=s4 STEPS=time ES=34 BASE="-PK 128 -PC 16 -k 128 -TL 128 -TF 2 6 -T 4 -PI 1000" PSET="|-SM 1|-SM 1 -SMTS 128|-SM 1 -SMF 1" bash sbox/s1.sh
SC="-PK 64 -PC 16 -SM 1 -SMTS 16 -T 4 -TL 64 -TH 100000 -k 64|-PK 128 -PC 16 -SM 1 -SMF 1 -SMS 1 -T 3 -TL 128 -TH 100000 -k 128 -Z 2|-PK 64 -PC 16 -SM 1 -SMF 1 -TF 2 6 -TL 64 -k 64 -a 0.37|-PK 64 -PC 16 -SM 1 -SMF 1 -SMTS 16 -T 8 -TL 64 -TH 100000 -k 64 -SMB 2"
echo "== test.sh SM block with teams, -SMTS, -SMF: $(cd engine-sums && SMCONFIGS="$SC" CONFIGS="-l 1" TMO=600 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -5)" >> $T
log "s4 test.sh teams: $(tail -c 200 $T)"
for c in "-PK 64 -PC 16 -SM 1 -SMTS 16 -T 4 -TL 64 -TH 100000 -k 64" "-PK 64 -PC 16 -SM 1 -SMF 1 -T 4 -TL 64 -TH 100000 -k 64"; do
  engine-sums/bin/hydra -n 67108864 $c -v 2>&1 | awk -v c="$c" '/teams [0-9]/{t=$0} /team_sums/{f=1;next} f&&NF>10{s+=$14; u+=$15} /^N=/{n=$0} END{print "[" c "] " n " | " t " | team sums " s ", fused " u}' >> $T
done
log "s4 use: $(tail -n 2 $T | cut -c1-300 | tr '\n' ' ')"
# (test_disk.sh and test_cert.sh with -SM moved to whale: the quota was needed by DISK, lead 08:41Z)
log "SESSION DONE"
