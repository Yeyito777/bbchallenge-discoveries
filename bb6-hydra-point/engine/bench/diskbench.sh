#!/usr/bin/env bash
# DISK lane: before/after of the out-of-core multiply on the box's instance-store drives.
#   bench/diskbench.sh [phase ...]     run on the box from ~/engine (new) with ~/engine-base (commit 1c03431) built
# Phases: fio (drive limits), check (bit-exact vs flint at small sizes, both builds), ab (base vs new at one shape and
# several thread counts), ram (stores in RAM / hybrid), cpu (RAM-only compute rate). Output: one line per run.
set -uo pipefail
cd "$(dirname "$0")/.."
export OOCB_FAST=1     # parallel fill of the operands (timing runs)
NC=$(nproc); DR=$(ls -d /mnt/d* | sort -V); ND=$(echo $DR | wc -w)
DARGS=""; for d in $DR; do DARGS="$DARGS -d $d"; done
AN=${AN:-2147483648}; BN=${BN:-2147483648}   # 2^31 x 2^31 limbs: 34 GB product
MEM=${MEM:-1}                                # per-thread buffer budget (GB), the engine's memory-aware shape
P=2305843009213693951
log() { echo "$(date -u +%H:%M:%S) $*"; }
clean() { for d in $DR; do rm -rf $d/*; done; }
run() {   # run LABEL BIN ARGS...: prints time, s/GB, disk bytes per output byte, GB/s, CPU use
  local lab=$1 bin=$2; shift 2; clean; sync
  local base=$(df -B1 --output=used $DR | awk 'NR>1{s+=$1} END{print s}')
  ( pk=0; while :; do u=$(df -B1 --output=used $DR | awk 'NR>1{s+=$1} END{print s}'); [ $u -gt $pk ] && { pk=$u; echo $pk > /tmp/dpk.$$; }; sleep 0.5; done ) & local pid=$!
  local out=$( { /usr/bin/time -f "TIME %e %U %S %M" $bin "$@" ; } 2>&1 )
  kill $pid 2>/dev/null; wait $pid 2>/dev/null
  local dpk=$(( ($(cat /tmp/dpk.$$ 2>/dev/null || echo $base) - base) )); rm -f /tmp/dpk.$$
  local u=$(echo "$out" | awk '/^TIME/{print $3+$4}'); local pc=$(echo "$out" | grep -o "product cpu [0-9.]*" | awk '{print $3}'); [ -n "$pc" ] && u=$pc e=$(echo "$out" | awk '/^TIME/{print $2}') rss=$(echo "$out" | awk '/^TIME/{print $5/1e6}')
  local z=$(( (AN + BN) * 8 ))
  local t=$(echo "$out" | grep -o "time=[0-9.]*" | tail -1 | cut -d= -f2)
  local io=$(echo "$out" | grep -o "io=[0-9.]* GB" | tail -1 | awk -F'[= ]' '{print $2}')
  local ph=$(echo "$out" | grep -o "(p1 [^)]*)" | tail -1)
  local ok=$(echo "$out" | grep -o "residues [a-zA-Z]*\|MISMATCH\| ok$" | tr '\n' ' ')
  local st=$(echo "$out" | grep -o "stores ram [0-9.]* disk [0-9.]* GB" | tail -1)
  printf "%-30s t=%7.1fs wall %7.1fs %5.3f s/GB  io %6.1f GB = %5.2f B/B  %5.1f GB/s  cpu %6.0f core-s (%4.1f core-s/GB)  RSS %5.1f GB  disk peak %6.1f GB (operands+product %5.1f)  %s %s %s\n" "$lab" "$t" "$e" \
    "$(echo "$t / ($z/1000000000)" | bc -l)" "$io" "$(echo "$io*1000000000 / $z" | bc -l)" "$(echo "$io / $t" | bc -l)" "$u" "$(echo "$u / ($z/1000000000)" | bc -l)" "$rss" "$(echo "$dpk/1000000000" | bc -l)" "$(echo "2*$z/1000000000" | bc -l)" "$ph" "$st" "$ok"
}
fio_phase() {
  log "fio: $ND drives, O_DIRECT, 4 MB, 30 s each"
  for d in $DR; do echo "[j$(basename $d)]"; echo "directory=$d"; echo "size=20G"; done > /tmp/fio.jobs
  for rw in write read rw; do
    fio --name=g --ioengine=io_uring --direct=1 --bs=4M --iodepth=8 --runtime=30 --time_based --group_reporting \
        --rw=$rw $( [ $rw = rw ] && echo --rwmixread=50 ) /tmp/fio.jobs --output-format=terse 2>/dev/null |
      awk -F';' -v rw=$rw '{printf "fio %-5s read %.2f GB/s write %.2f GB/s\n", rw, $7*1024/1000000000, $48*1024/1000000000}'
  done
  clean
}
check_phase() {
  log "bit-exact checks (flint_mpn_mul), files on all drives, O_DIRECT"
  for b in ~/engine-base/bin/oocbench bin/oocbench; do
    for a in "1000003 700001" "4194304 6648000 -bhat 2" "16777216 26591232 -bhat 2 -mem 0.2"; do
      echo "$b $a: $($b $a $DARGS -direct -prime $P -t $NC 2>&1 | grep -o 'residues [a-zA-Z]*\|first diff.*\|flint=[0-9.]* [A-Za-z]*' | tr '\n' ' ')"
    done
  done
  for a in "16777216 26591232 -bhat 2 -mem 0.2 -ram 0.3" "16777216 16777216 -mem 0.2 -ram 100"; do
    echo "new $a: $(bin/oocbench $a $DARGS -direct -prime $P -t $NC 2>&1 | grep -o 'residues [a-zA-Z]*\|stores ram.*GB,\|flint=[0-9.]* [A-Za-z]*' | tr '\n' ' ')"
  done
  echo "fault: $(OOC_FAULT=1 bin/oocbench 1000003 700001 $DARGS -direct -prime $P 2>&1 | grep -o 'RESIDUE CHECK FAILED')"
  clean
}
ab_phase() {   # one run per change, one repeat of the final configuration
  log "A/B at $AN x $BN limbs, cached 3^K transform (-bhat), -mem $MEM, files on $ND drives, O_DIRECT"
  local B="$AN $BN $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P"
  run "base t=$NC" ~/engine-base/bin/oocbench $B -t $NC
  run "base t=8" ~/engine-base/bin/oocbench $B -t 8
  OOC_NOPACK=1 run "async raw t=8" bin/oocbench $B -t 8
  run "async packed t=8" bin/oocbench $B -t 8
  run "async packed t=$NC" bin/oocbench $B -t $NC
  run "async packed t=8 RAM stores 40 GB" bin/oocbench $B -t 8 -ram 40
  run "async packed t=8 RAM stores all" bin/oocbench $B -t 8 -ram 1000
  local S="$AN $BN $DARGS -direct -nocheck -bhat 1 -mem 0.05 -prime $P"
  run "base t=8 small tiles (-mem 0.05)" ~/engine-base/bin/oocbench $S -t 8
  run "async packed t=8 small tiles" bin/oocbench $S -t 8
  run "async packed t=8 (repeat)" bin/oocbench $B -t 8
}
tests_phase() {
  log "test_disk.sh on the drives (3 sizes)"
  clean; DISKS=$(echo $DR | tr ' ' ',') ./test_disk.sh 100003 1000037 3333333 16777216 2>&1 | tail -3; clean
}
mem_phase() {
  log "per-thread buffers (-mem) at 12 threads, async pack"
  for m in ${MEMS:-0.25 0.5 2}; do run "async pack mem=$m t=12" bin/oocbench $AN $BN $DARGS -direct -nocheck -bhat 1 -mem $m -prime $P -t 12; done
}
ram_phase() {
  log "transform store in RAM / hybrid at $AN x $BN"
  for r in ${RAMS:-0 20 40 60 1000}; do
    for th in ${RTHREADS:-12 $NC}; do run "async pack ram=$r t=$th" bin/oocbench $AN $BN $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P -t $th -ram $r; done
  done
}
cpu_phase() {
  log "compute only (everything in RAM) at 2^29 x 2^29"
  local n=536870912
  for th in 1 $NC; do
    AN=$n BN=$n OOCB_FAST=1 run "ram-only new t=$th" bin/oocbench $n $n -nocheck -bhat 1 -mem $MEM -prime $P -t $th
    AN=$n BN=$n OOCB_FAST=1 run "ram-only base t=$th" ~/engine-base/bin/oocbench $n $n -nocheck -bhat 1 -mem $MEM -prime $P -t $th
  done
}
engine_phase() {
  log "engine, forced disk: 2^34 steps, RAMK 2^22 (6 disk depths), base vs new, new with -XR"
  local N=17179869184 dd=$(echo $DR | tr ' ' ',')
  for v in "base|$HOME/engine-base/bin/hydra|" "new|bin/hydra|" "new -XR 60|bin/hydra|-XR 60"; do
    IFS='|' read -r lab b x <<< "$v"; clean
    /usr/bin/time -f "TIME %e %U %S RSS_KB %M" $b -n $N -M 4194304 -D $dd -v $x -o /tmp/e.$$ 2> /tmp/e.log >/dev/null
    echo "$lab: $(grep -o 'TIME [0-9. ]*RSS_KB [0-9]*\|N=[0-9]* bits=[0-9]* mod4=[0-9]\|disk products [^;]*moved\|[0-9.]* GB moved\|transform stores in RAM [0-9.]* GB' /tmp/e.log | tr '\n' ' ') sha $(sha256sum < /tmp/e.$$ | cut -c1-16)"
  done
  rm -f /tmp/e.$$; clean
}
s2_phase() {   # session 2, in order of what decides the design
  local B="$AN $BN $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P"
  log "(1) pass 3 without read-modify-writes, at $AN x $BN (also product-only CPU and the own-rows fix)"
  OOC_RMW3=1 run "async packed t=24 old pass 3" bin/oocbench $B -t 24
  run "async packed t=24 new pass 3" bin/oocbench $B -t 24
  OOC_RMW3=1 run "async packed t=8 old pass 3" bin/oocbench $B -t 8
  run "async packed t=8 new pass 3" bin/oocbench $B -t 8
  log "(2) one product against 3 at once, 2^30 x 2^30, 8 threads each"
  local h=1073741824 C="1073741824 1073741824 $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P -t 8"
  AN=$h BN=$h run "base x1 t=8" ~/engine-base/bin/oocbench $C
  AN=$h BN=$h run "async x1 t=8" bin/oocbench $C
  for b in ~/engine-base/bin/oocbench bin/oocbench; do clean; local t0=$(date +%s.%N)
    for k in 1 2 3; do /usr/bin/time -f "TIME %e %U %S %M" $b $C > /tmp/c$k.out 2>&1 & done; wait
    local t1=$(date +%s.%N); echo "$b x3 t=8 each: wall $(echo "$t1 - $t0" | bc) s; $(grep -ho 'time=[0-9.]*\|io=[0-9.]* GB\|product cpu [0-9.]*' /tmp/c?.out | tr '\n' ' ')"
  done; clean
  log "(3) perf, RAM only, 2^29 x 2^29, 8 threads"
  perf record -q -o /tmp/p.data bin/oocbench 536870912 536870912 -nocheck -bhat 1 -mem $MEM -t 8 2>&1 | grep -o 'product cpu [0-9.]*\|time=[0-9.]* ([^)]*)'
  perf report -i /tmp/p.data --stdio --no-children 2>/dev/null | grep -v '^#' | grep '%' | head -24
  log "(4) the rest"
  local H="$AN $BN $DARGS -direct -nocheck -M 512 -G 16 -prime $P"     # the big box's hw3 shape: no cached transform, 512 KB tiles
  run "base t=24 big-box shape" ~/engine-base/bin/oocbench $H -t 24
  run "async packed t=24 big-box shape" bin/oocbench $H -t 24
  OOC_IOTH=256 run "async packed t=8 pool 256" bin/oocbench $B -t 8
  run "async packed t=8 small tiles -mem 0.05" bin/oocbench $AN $BN $DARGS -direct -nocheck -bhat 1 -mem 0.05 -prime $P -t 8
  run "async packed t=8 (repeat)" bin/oocbench $B -t 8
}
s3_phase() {   # session 3: rebased tests on the drives; this session's compute and pass-3 changes; 51 KB tiles; arm64 backtrace
  log "(1) test_disk.sh and test_cert.sh on the drives, at once"
  clean; ( DISKS=$(echo $DR | tr ' ' ',') ./test_disk.sh > /tmp/td.out 2>&1; echo "test_disk exit $?" >> /tmp/td.out ) &
  ( DISKDIR=/mnt/d1 ./test_cert.sh > /tmp/tc.out 2>&1; echo "test_cert exit $?" >> /tmp/tc.out ) & wait
  tail -4 /tmp/td.out; tail -6 /tmp/tc.out; clean
  local B="$AN $BN $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P" PV=~/engine-prev/bin/oocbench
  log "(2) before (edge pages, session 2 code) and after (8x8 row transposes, fused packing, pass 3 read-ahead)"
  [ -z "${SKIPPREV:-}" ] && run "prev t=8" $PV $B -t 8
  run "new t=8" bin/oocbench $B -t 8
  [ -z "${SKIPPREV:-}" ] && run "prev t=24" $PV $B -t 24
  run "new t=24" bin/oocbench $B -t 24
  OOC_QD3=32 run "new t=24, pass-3 ring 32 deep" bin/oocbench $B -t 24
  log "(3) 51 KB tiles (1 row) against 200 KB (4 rows), same shape otherwise"
  local T="$AN $BN $DARGS -direct -nocheck -bhat 1 -l2 18 -M 1024 -M3 1024 -prime $P -t 8"
  run "new t=8 G=4 (200 KB tiles)" bin/oocbench $T -G 4
  run "new t=8 G=1 (51 KB tiles)" bin/oocbench $T -G 1
  log "(4) compute only, RAM, 2^29 x 2^29, 8 threads: before and after; profile of after"
  local R="536870912 536870912 -nocheck -bhat 1 -mem $MEM -t 8"
  for b in ${SKIPPREV:+} $( [ -z "${SKIPPREV:-}" ] && echo $PV ) bin/oocbench; do echo "$b: $($b $R 2>&1 | grep -o 'product cpu [0-9.]*\|time=[0-9.]* ([^)]*)' | tr '\n' ' ')"; done
  perf record -q -o /tmp/p.data bin/oocbench $R > /dev/null 2>&1
  perf report -i /tmp/p.data --stdio --no-children 2>/dev/null | grep -v '^#' | grep '%' | head -16
  log "(5) OOC_IOTH=256 under gdb"
  clean; OOC_IOTH=256 OOCB_FAST=1 timeout 120 gdb -q -batch -ex run -ex bt -ex "info threads" --args bin/oocbench 268435456 268435456 $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P -t 8 2>&1 | grep -v "^\[New Thread\|^\[Thread .* exited" | tail -30; clean
}
s4_phase() {   # session 4: where the product's processor time goes (product-only profile), before/after the first cuts
  local B="$AN $BN $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P -t 8" PV=~/engine-prev/bin/oocbench
  local FL="-O3 -g -march=native -fopenmp -I$HOME/deps/src/flint-3.4.0/src -I$HOME/deps/flint/include -Ifftp -Iooc"
  gcc $FL -o bin/oocbench.g ooc/oocbench.c ooc/ooc.c -L$HOME/deps/flint/lib -Wl,-rpath,$HOME/deps/flint/lib -lflint -lgmp -lpthread -lm
  sudo sysctl -q kernel.perf_event_paranoid=-1 kernel.kptr_restrict=0
  log "(1) before/after at 8 threads, files (product-only processor time, user and sys)"
  run "prev t=8" $PV $B
  run "new t=8" bin/oocbench $B
  log "(2) product-only profile, files, 8 threads (kernel included)"
  rm -f /tmp/pctl; mkfifo /tmp/pctl; clean
  perf record -q -F 999 -o /tmp/pf.data --control=fifo:/tmp/pctl -D -1 -- env OOCB_PERFCTL=/tmp/pctl bin/oocbench.g $B 2>&1 | grep -o 'product cpu.*) \|time=[0-9.]* ([^)]*)'
  perf report -i /tmp/pf.data --stdio --no-children --sort dso,sym 2>/dev/null | grep -v '^#' | grep '%' | head -40
  for f in pass1._omp_fn.0 pass3._omp_fn.0 pass2._omp_fn.0 io_worker; do echo "== $f"; perf annotate -i /tmp/pf.data --stdio -l $f 2>/dev/null | grep -E "^\s+[0-9]+\.[0-9]+ +[a-z_]+\.[ch]:[0-9]+" | sort -rn | head -8; done
  clean
  log "(3) the same in RAM, 2^30, 8 threads"
  local R="1073741824 1073741824 -nocheck -bhat 1 -mem $MEM -prime $P -t 8"
  for b in $PV bin/oocbench; do echo "$b: $($b $R 2>&1 | grep -o 'product cpu.*) \|product cpu [0-9.]*\|time=[0-9.]* ([^)]*)' | tr '\n' ' ')"; done
  perf record -q -F 999 -o /tmp/pr.data --control=fifo:/tmp/pctl -D -1 -- env OOCB_PERFCTL=/tmp/pctl bin/oocbench.g $R > /dev/null 2>&1
  perf report -i /tmp/pr.data --stdio --no-children --sort dso,sym 2>/dev/null | grep -v '^#' | grep '%' | head -30
}
s5_phase() {   # session 5: confirm the processor-time cuts (pass 2 streaming B, NEON transposes, Garner CRT)
  local PV=~/engine-prev/bin/oocbench
  log "(0) bit-exact on arm64 (NEON transposes, Garner): flint_mpn_mul checks, files, several shapes and profiles"
  for a in "1000003 700001" "300001 170000 -G 4 -M 1024" "300001 170000 -G 2 -M 512" "300001 170000 -G 1 -M 256" "100003 900000 -bhat 2 -l2 8 -G 4 -M 64 -M3 512" "2000003 1500001 -np 5" "2000003 1500001 -np 7" "4194304 6648000 -bhat 2" "16777216 26591232 -bhat 2 -mem 0.2"; do
    echo "$a: $(bin/oocbench $a $DARGS -direct -prime $P -t 8 2>&1 | grep -o 'np=[0-9]* bits=[0-9]*\|residues [a-zA-Z]*\|first diff.*\|flint=[0-9.]* [A-Za-z]*' | tr '\n' ' ')"; done
  echo "fault: $(OOC_FAULT=1 bin/oocbench 1000003 700001 $DARGS -direct -prime $P 2>&1 | grep -o 'RESIDUE CHECK FAILED')"; clean
  local B="$AN $BN $DARGS -direct -nocheck -bhat 1 -mem $MEM -prime $P -t 8"
  log "(1) files, 2^31, 8 threads: before, after, after with fft_small's CRT, after again"
  run "prev t=8" $PV $B
  run "new t=8" bin/oocbench $B
  OOC_FLINTCRT=1 run "new t=8 fft_small CRT" bin/oocbench $B
  run "new t=8 (repeat)" bin/oocbench $B
  log "(2) RAM, 2^30, 8 threads"
  local R="1073741824 1073741824 -nocheck -bhat 1 -mem $MEM -prime $P -t 8"
  for v in "prev|$PV|" "new|bin/oocbench|" "new fft_small CRT|bin/oocbench|OOC_FLINTCRT=1"; do IFS='|' read -r lab b e <<< "$v"
    echo "$lab: $(env $e /usr/bin/time -f 'RSS_KB %M' $b $R 2>&1 | grep -o 'product cpu.*) \|product cpu [0-9.]* core-s\|time=[0-9.]* ([^)]*)\|RSS_KB [0-9]*' | tr '\n' ' ')"; done
  local FL="-O3 -g -march=native -fopenmp -I$HOME/deps/src/flint-3.4.0/src -I$HOME/deps/flint/include -Ifftp -Iooc"
  gcc $FL -o bin/oocbench.g ooc/oocbench.c ooc/ooc.c -L$HOME/deps/flint/lib -Wl,-rpath,$HOME/deps/flint/lib -lflint -lgmp -lpthread -lm
  rm -f /tmp/pctl; mkfifo /tmp/pctl
  perf record -q -F 999 -o /tmp/pr.data --control=fifo:/tmp/pctl -D -1 -- env OOCB_PERFCTL=/tmp/pctl bin/oocbench.g $R > /dev/null 2>&1
  perf report -i /tmp/pr.data --stdio --no-children --sort dso,sym 2>/dev/null | grep -v '^#' | grep '%' | head -24
}
for ph in ${*:-fio check tests ab}; do ${ph}_phase; done
log done
