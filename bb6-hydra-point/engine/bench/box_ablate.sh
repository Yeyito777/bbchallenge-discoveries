#!/usr/bin/env bash
# v1 -> v2 ablation at 2^30 (one v2 change off at a time), then split-product trials. results/<host>-ablate.txt
cd ~/engine && make -s all >/dev/null
out=results/$(hostname)-ablate.txt; : > $out
./test.sh 75 4097 100003 3333333 25000001 >> $out 2>&1
run() { for r in 1 2 3; do echo -n "[$1] " >> $out; shift; "$@" 2>&1 | grep "^N=" >> $out; set -- "$1" "${@:1}"; done; }
one() { local tag="$1"; shift; for r in 1 2 3; do echo -n "[$tag] " >> $out; "$@" 2>&1 | grep "^N=" >> $out; done; }
one "v1 -p 16384 (v1 default)" bin/hydra_v1 30 -t 128
one "v1 -p 1024 (v1 best)" bin/hydra_v1 30 -t 128 -p 1024
one "v2 all on" bin/hydra 30 -t 128
one "v2 - cached transforms" bin/hydra 30 -t 128 -k 1000000000000
one "v2 - background powers" bin/hydra 30 -t 128 -B
one "v2 - needed-only powers" bin/hydra 30 -t 128 -N
one "v2 - spinning workers" bin/hydra 30 -t 128 -s 0
one "v2 - pinning" bin/hydra 30 -t 128 -P
one "v2 - per-depth fft threads" bin/hydra 30 -t 128 -W 0
one "v2 - parallel adds" bin/hydra 30 -t 128 -A 1000000000000
one "v2 - timers off at small K" bin/hydra 30 -t 128 -V
one "v2 - workers at small depths (PARK 16384)" bin/hydra 30 -t 128 -p 16384
one "v2 - everything (~v1)" bin/hydra 30 -t 128 -k 1000000000000 -B -N -s 0 -P -W 0 -A 1000000000000 -V -p 16384
for e in 30 32 34; do for S in "1 0" "128 2048" "256 1024" "64 4096" "128 8192"; do one "E=$e split $S" bin/hydra $e -t 128 -S $S; done; done
echo DONE >> $out
