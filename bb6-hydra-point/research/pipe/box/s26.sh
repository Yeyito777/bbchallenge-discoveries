#!/usr/bin/env bash
# Session 26 (c8g.16xlarge, 64 Graviton4 cores, ~7 min with the bootstrap): the big RAM products on FLINT's shared pool
# against dedicated napping teams (bigbench): latency, processor time and parallel efficiency per K = 2^14 .. 2^22 for
# pools of 8, 6, 5, 4, 3 threads and teams of 3, 4, 5, 6, 8 (range CRT, flat), q of 1.585 K limbs (and K limbs at 2^14,
# 2^20), windows at 1.05 ns/step. The lead's question: per-depth thread counts from window slack, and what each choice
# needs in free cpus at ~1.05 ns/step. Then next2's test_cert.sh with full output.
#   nohup bash pipe/box/s26.sh > results/s26.log 2>&1 &
set -u
cd ~/w; mkdir -p results pipe/bin; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled > /dev/null
for i in $(seq 120); do [ -e ~/.bootstrap-done ] && break; sleep 5; done
E=engine-pipe; F=$E/deps
gcc -O2 -march=native -I$F/src/flint-3.4.0/src -I$F/flint/include -I$E/fftp -o pipe/bin/bigbench pipe/bigbench.c $E/fftp/hp_team.c \
  -L$F/flint/lib -Wl,-rpath,$(readlink -f $F/flint/lib) -lflint -lgmp -lpthread -lm > results/build26.log 2>&1 || { log "s26 build failed"; tail -5 results/build26.log >> $PG; exit 1; }
log "s26 built"
R=results/s26-$H.txt; lscpu | grep -E "Model name|^CPU\(s\)" > $R
/usr/bin/time -f "wall %e s, user %U s, sys %S s, peak RSS %M KB" pipe/bin/bigbench -r 1.05 -g 300 -s 0.4 -p 8,6,5,4,3 -t 3,4,5,6,8 -c 0 \
  16384 16384:16384 32768 65536 131072 262144 524288 1048576 1048576:1048576 2097152 4194304 >> $R 2>&1
log "s26 bigbench: $(grep -c ' ms per product' $R) points, $(grep -c MISMATCH $R) mismatches"
# next2's test_cert.sh with the SM run line and PIPE's switches (whale's run kept only its last lines), full output
(cd engine-next2 && make -j64 bin/hydra bin/hydra_ref > ../results/build26n2.log 2>&1) || { log "s26 next2 build failed"; exit 1; }
(cd engine-next2 && SM_="-P -PK 32 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 64 2 -TQ 1 -TC 1 -WS 1" TMO=300 timeout 1200 ./test_cert.sh) > results/s26cert-$H.txt 2>&1; CS=$?
log "s26 test_cert (next2 $(cat engine-next2/.commit 2>/dev/null)): exit $CS, $(grep -ciE 'missed [1-9]|[^0-9][1-9][0-9]* bad|FAIL ' results/s26cert-$H.txt) failure lines"
log "SESSION DONE"
