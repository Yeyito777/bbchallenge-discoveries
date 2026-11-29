#!/usr/bin/env bash
# box side, from ~/w: the kernel's tests at full size (pinned), under stress, and under ThreadSanitizer.
#   bash pipe/box/tests.sh > results/tests-$(hostname).txt 2>&1
set -u
cd ~/w/pipe && make -j8 all tsan > ../build-pipe.log 2>&1 || { echo "build failed"; tail ../build-pipe.log; exit 1; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)   # physical cores (stages never share a core)
run() { echo "== $*"; "$@"; echo "exit $?"; }
lscpu | grep -E "Model name|^CPU\(s\)|Thread|NUMA node\(s\)|L3"
S512=$(( NC >= 52 ? 52 : NC - 1 ))
for m in 0 1 2; do for k in 0 1; do run ./bin/pipetest -S $S512 -c 16 -K 512 -m $m -k $k -n 1500 -p 50 -cpu 0; done; done
run ./bin/pipetest -S 26 -c 16 -K 256 -m 1 -n 2000 -p 50 -cpu 0
run ./bin/pipetest -S 13 -c 16 -K 128 -m 2 -n 2000 -p 50 -cpu 0
run ./bin/pipetest -S $S512 -c 8 -K 256 -m 1 -n 1500 -p 50 -cpu 0
run ./bin/pipetest -S $S512 -c 8 -K 256 -m 2 -k 0 -n 1000 -p 50 -cpu 0
run ./bin/pipetest -S $(( NC - 4 )) -c 4 -K 128 -m 2 -n 1500 -p 50 -cpu 0
run ./bin/pipetest -S 31 -c 32 -K 512 -m 1 -n 800 -p 50 -cpu 0
for m in 0 1 2; do run ./bin/pipetest_stress -S $S512 -c 16 -K 512 -m $m -n 400 -p 20 -cpu 0; done
run ./bin/pipetest_stress -S $(( 2 * NC )) -c 4 -K 192 -m 1 -n 300 -p 20      # twice as many stages as cores, unpinned
for m in 0 1 2; do TSAN_OPTIONS=halt_on_error=1 run ./bin/pipetest_tsan -S 26 -c 16 -K 256 -m $m -n 150 -p 0; done
echo DONE
