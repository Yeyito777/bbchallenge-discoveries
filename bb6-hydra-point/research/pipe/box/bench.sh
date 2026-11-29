#!/usr/bin/env bash
# box side, from ~/w: pipeline speed for the B(r, K) node (n = K).
#   bash pipe/box/bench.sh [grid] [handoff] [place] > results/bench-$(hostname).txt 2>&1
# grid: K_pipe 128/256/512 at c 16, 128/256 at c 8, 64 at c 4; modes 0/1/2; GMP and unrolled products; the timing
#       build (-q) and the stats build (per-stage busy fractions). handoff: prefetch 0/1/2 x release fence or per-line
#       release stores, c 16. place: stage order on the cores (consecutive, stride 2, reversed, shuffled).
set -u
cd ~/w/pipe && make -j8 all > ../build-pipe.log 2>&1 || { echo "build failed"; exit 1; }
NC=$(lscpu -p=core | grep -v "^#" | sort -u | wc -l)   # physical cores (stages never share a core)
PH=${*:-grid handoff amode place}
lscpu | grep -E "Model name|^CPU\(s\)|Thread|NUMA node\(s\)|L3|MHz"
need() { ./bin/pipebench -c $1 -K $2 -need; }
R=${R:-30000}
for ph in $PH; do
  if [ $ph = grid ]; then
    for ck in 16:128 16:256 16:512 8:128 8:256 4:64 32:512 32:1024; do
      c=${ck%:*}; K=${ck#*:}; S=$(need $c $K)
      [ "$S" -lt "$NC" ] || { echo "skip c=$c K=$K: needs $S stages"; continue; }
      for m in 0 1 2; do for k in 0 1; do
        ./bin/pipebench -S $S -c $c -m $m -k $k -K $K -r $R -cpu 0 -q
        ./bin/pipebench_stats -S $S -c $c -m $m -k $k -K $K -r $R -cpu 0
      done; done
    done
  fi
  if [ $ph = handoff ]; then
    for K in 256 512; do S=$(need 16 $K); [ "$S" -lt "$NC" ] || continue
      for m in 0 1 2; do for pf in 0 1 2; do
        ./bin/pipebench -S $S -c 16 -m $m -K $K -pf $pf -r $R -cpu 0 -q
        ./bin/pipebench_relst -S $S -c 16 -m $m -K $K -pf $pf -r $R -cpu 0 -q
      done; done
    done
  fi
  if [ $ph = amode ]; then      # whole A-nodes: input n = 2.585 K limbs (the second child), the q product inside
    for ckn in 16:128:331 16:256:662 32:512:1323 16:512:1323; do
      c=${ckn%%:*}; r=${ckn#*:}; K=${r%%:*}; n=${r#*:}; S=$(./bin/pipebench -c $c -K $K -n $n -need)
      [ "$S" -lt "$NC" ] || { echo "skip c=$c K=$K n=$n: needs $S stages"; continue; }
      for m in 1 2; do ./bin/pipebench -S $S -c $c -m $m -K $K -n $n -r $R -cpu 0 -q; ./bin/pipebench_stats -S $S -c $c -m $m -K $K -n $n -r $R -cpu 0; done
    done
  fi
  if [ $ph = place ]; then
    K=256; S=$(need 16 $K)
    cons=$(seq -s, 0 $((S - 1))); str=$(seq -s, 0 2 $((2 * S - 2))); rev="0,$(seq -s, $((S - 1)) -1 1)"
    shuf=$(python3 -I -c "import random; r=random.Random(5); l=list(range(1,$NC)); r.shuffle(l); print(','.join(map(str,[0]+l[:$S-1])))")
    for pl in "$cons" "$str" "$rev" "$shuf"; do
      [ $(echo $pl | tr ',' '\n' | sort -n | tail -1) -lt $NC ] || continue
      echo "placement $pl"
      for m in 1 2; do ./bin/pipebench -S $S -c 16 -m $m -K $K -r $R -cpus $pl -q; done
    done
  fi
done
echo DONE
