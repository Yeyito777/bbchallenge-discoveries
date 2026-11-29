#!/usr/bin/env bash
# Branch next on a dev box (c8g.12xlarge, 48 Graviton4 cores; ~15 min): -UW 1 -TK with -SM 1 -SMF 1 where teams really
# form. fusetest; test.sh SM block with teams (-TK caps, -UW 1, -SMF 1, -Z); 2^30 and 2^32 off vs -SM 1 -SMF 1 in two
# team layouts with -v (team sizes, fused products per depth); test_disk.sh and test_cert.sh with the same options.
#   push: rsync engine-next to ~/w/engine-next (deps -> ~/deps); nohup bash sbox/n1.sh > results/n1.log 2>&1 &
cd ~/w; mkdir -p results tmp; PG=results/progress.txt; log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
E=engine-next
(cd $E && make -j16 bin/hydra bin/hydra_ref bin/fusetest > ../results/buildn1.log 2>&1) || { log "n1 build failed"; exit 1; }
T=results/n1test.txt; : > $T
for t in 2 4 6; do $E/bin/fusetest 100 $t >> $T 2>&1; done
SC="-PK 64 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 256 2 -T 4 -TL 64 -TH 100000 -k 64|-PK 128 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 512 3 -TF 1 6 -TL 128 -k 128 -Z 2|-PK 64 -PC 16 -SM 1 -SMF 1 -SMS 1 -UW 1 -TK 128 4 -T 6 -TL 64 -TH 100000 -k 64 -a 0.37"
echo "== test.sh SM block (teams, -UW, -TK, -SMF): $(cd $E && SMCONFIGS="$SC" CONFIGS="-l 1" TMO=300 ./test.sh 2>/dev/null | grep -E 'FAIL|checks' | tail -5)" >> $T
log "n1 tests: $(tr '\n' ' ' < $T | cut -c1-400)"
R=results/n1time.txt; : > $R
for L in "-PK 128 -PC 16 -k 128 -TL 128 -TF 2 6 -T 4 -PI 1000 -UW 1 -TK 1024 2" "-PK 256 -PC 16 -k 256 -TL 256 -PI 1000 -UW 1 -TK 4096 4"; do
  for P in "" "-SM 1 -SMF 1"; do for X in 30 32; do
    echo "== E=$X $L $P" >> $R; /usr/bin/time -f "TIME wall %e s user %U s sys %S s maxrss %M KB" $E/bin/hydra $X -t 48 $L $P -v >> $R 2>&1
    log "E=$X [$L $P]: $(grep -o 'N=.*' $R | tail -1) $(grep 'teams [0-9]' $R | tail -1 | cut -c1-90)"
  done; done; done
SMC="-PK 64 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 256 2 -T 4 -TL 64 -TH 100000 -k 64"
echo "== test_disk.sh PIPE=$SMC: $(cd $E && PIPE="$SMC" BCFGS="|$SMC" DISKDIR=$HOME/w/tmp TMO=300 ./test_disk.sh 2>&1 | grep -E 'FAIL|LEAK|checks' | tail -5)" >> $T
log "n1 test_disk: $(tail -c 200 $T)"
echo "== test_cert.sh SM_=$SMC:" >> $T; (cd $E && SM_="$SMC" DISKDIR=$HOME/w/tmp TMO=300 ./test_cert.sh 2>&1 | grep -E 'BAD|MISSED|^[1234]\.') >> $T
log "n1 test_cert: $(tail -n 4 $T | tr '\n' ' ' | cut -c1-400)"
log "SESSION DONE"
