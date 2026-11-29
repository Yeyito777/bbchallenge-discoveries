#!/usr/bin/env bash
# Session 10 (run box, i8ge.48xlarge, 16 drives). From ~/engine (integration), after bench/devbox.sh.
# (i) three 2^31 x 2^31 products at once with the engine's shape (-mem 4; and -mem 0.067 = 51 KB packed tiles),
#     24 threads each, cached transform, two products per process: base, pool, pool + one queue per drive (8, 12 threads
#     per drive). Then it waits for ~/s10.go (one line: the environment for (ii); empty = defaults), up to 10 min.
# (ii) the 2^41 rehearsal from disk as the real run is configured: pool, sums, pipeline B(r,512), -Z 3, -M 2^27, -C,
#     -O default. A line every minute: cores busy (pinned threads / others, user / kernel), RSS, drive GB/s, disk used,
#     products in flight, RAM subtrees done and the chain's steps per ns over the minute.
set -uo pipefail
cd "$(dirname "$0")/.."
NC=$(nproc); DR=$(ls -d /mnt/d* | sort -V); OUT=results/s10-$(hostname).txt; L=results/s10-logs; mkdir -p results $L
DEVS=$(lsblk -dn -o NAME,MODEL | grep -i "instance storage" | awk '{print $1}')
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
dstat() { for d in $DEVS; do awk -v d=$d '$3 == d {print $6, $10}' /proc/diskstats; done | awk '{r += $1; w += $2} END {printf "%.0f %.0f\n", r * 512, w * 512}'; }
dused() { df -B1 --output=used $DR | awk 'NR > 1 {s += $1} END {print s}'; }
log "session 10 on $NC cores, $(echo $DR | wc -w) drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
A=2147483648
D=""; for d in $DR; do D="$D -d $d/s10"; done
three() {   # three LABEL ENV MEM
  local lab=$1 env=$2 mem=$3
  for d in $DR; do rm -rf $d/s10; mkdir -p $d/s10; done
  local s0=$(dstat) t0=$(date +%s.%N)
  for i in 1 2 3; do env $env OOC_IOPASS=1 OOCB_FAST=1 /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/oocbench $A $A -bhat 2 -t 24 -mem $mem $D -direct -nocheck > $L/$lab-$i.log 2>&1 & done; wait
  local s1=$(dstat) t1=$(date +%s.%N)
  log "$lab [$env -mem $mem]: drives $(echo "$s0 $s1 $t0 $t1" | awk '{printf "%.1f GB/s over %.0f s (read %.0f GB, written %.0f GB)", ($3 - $1 + $4 - $2) / 1e9 / ($6 - $5), $6 - $5, ($3 - $1) / 1e9, ($4 - $2) / 1e9}')"
  for i in 1 2 3; do log "    $i: $(grep -o '\[product [0-9]: [^]]*\]' $L/$lab-$i.log | tr '\n' ' ') $(grep -o 'pool [^)]*)' $L/$lab-$i.log) last $(grep -o 'product cpu [0-9.]* core-s (sys [0-9.]*)' $L/$lab-$i.log), $(grep -o '[0-9.]* GB/s' $L/$lab-$i.log | tail -1) | $(grep TIME $L/$lab-$i.log)"; done
  grep "ooc io" $L/$lab-1.log | tail -6 | sed 's/^/      /' | tee -a $OUT
  for d in $DR; do rm -rf $d/s10; done
}
log "(i) three 2^31 x 2^31 products at once, engine shape"
three m4base "" 4
three m4pool "OOC_POOL_GB=2000" 4
three m4poolq8 "OOC_POOL_GB=2000 OOC_IOQ=16 OOC_IOTH=128" 4
three m4poolq12 "OOC_POOL_GB=2000 OOC_IOQ=16 OOC_IOTH=192" 4
three m51pool "OOC_POOL_GB=2000" 0.067
log "(i) done; waiting for ~/s10.go (the environment for the rehearsal)"
for k in $(seq 1 120); do [ -f ~/s10.go ] && break; sleep 5; done
GOENV=$(cat ~/s10.go 2>/dev/null || true)
log "(ii) 2^41 rehearsal from disk, environment [$GOENV]: hydra 41 -t $NC -b 1 -Z 3 -PK 512 -PC 16 -TF 1 8 -PI 1000 -M 134217728 -C (pool, sums, -O by default)"
DD=""; for d in $DR; do rm -rf $d/reh; mkdir -p $d/reh; DD="$DD,$d/reh"; done; DD=${DD#,}
base=$(dused); rm -f $L/reh.dlog
env $GOENV /usr/bin/time -f "TIME wall %e user %U sys %S maxrss_kb %M" bin/hydra 41 -t $NC -b 1 -Z 3 -PK 512 -PC 16 -TF 1 8 -PI 1000 -M 134217728 -D $DD -C -G $L/reh.dlog -v -o /tmp/s10.out > $L/reh.log 2>&1 &
HP=$!; sleep 3; PID=$(pgrep -P $HP -x hydra | head -1)
# per-minute sampler: threads pinned to one cpu (main, pipeline stages, teams, workers, checkers) and the others
# (FLINT and OpenMP pools: RAM products' helpers, the chain's streams, disk products, I/O threads)
declare -A AFF
prev() { for t in /proc/$PID/task/*; do tid=${t##*/}
    if [ -z "${AFF[$tid]:-}" ]; then a=$(awk '/Cpus_allowed_list/ {print $2}' $t/status 2>/dev/null); [[ "$a" =~ ^[0-9]+$ ]] && AFF[$tid]=1 || AFF[$tid]=0; fi
    awk -v p=${AFF[$tid]} '{print p, $14, $15}' $t/stat 2>/dev/null; done | awk '{u[$1] += $2; s[$1] += $3} END {printf "%d %d %d %d\n", u[1], s[1], u[0], s[0]}'; }
c0=$(prev); d0=$(dstat); t0=$(date +%s); peakd=0; peakr=0; T0=$t0
while kill -0 $HP 2>/dev/null; do
  sleep 60; kill -0 $HP 2>/dev/null || break
  for t in /proc/$PID/task/*; do tid=${t##*/}; [ -z "${AFF[$tid]:-}" ] && { a=$(awk '/Cpus_allowed_list/ {print $2}' $t/status 2>/dev/null); [[ "$a" =~ ^[0-9]+$ ]] && AFF[$tid]=1 || AFF[$tid]=0; }; done
  c1=$(prev); d1=$(dstat); t1=$(date +%s); du=$(( $(dused) - base )); [ $du -gt $peakd ] && peakd=$du
  rss=$(awk '/VmRSS/ {print $2}' /proc/$PID/status 2>/dev/null); [ "${rss:-0}" -gt $peakr ] && peakr=$rss
  hz=$(getconf CLK_TCK); dt=$((t1 - t0))
  cores=$(echo "$c0 $c1" | awk -v h=$hz -v dt=$dt '{printf "pinned %.0f+%.0f, others %.0f+%.0f (user+kernel)", ($5-$1)/h/dt, ($6-$2)/h/dt, ($7-$3)/h/dt, ($8-$4)/h/dt}')
  drv=$(echo "$d0 $d1" | awk -v dt=$dt '{printf "%.1f r + %.1f w GB/s", ($3-$1)/1e9/dt, ($4-$2)/1e9/dt}')
  inf=$(( $(grep -c ' product .* start' $L/reh.dlog 2>/dev/null || echo 0) - $(grep -c ' product .* end' $L/reh.dlog 2>/dev/null || echo 0) ))
  sub=$(grep -c ' subtree ' $L/reh.dlog 2>/dev/null || echo 0)
  steps=$(awk -v a=$(awk '/ start N/ {print $1; exit}' $L/reh.dlog 2>/dev/null || echo 0) -v w=$((t1 - T0)) '/ subtree / {s += $6} END {printf "%.3f", s}' $L/reh.dlog 2>/dev/null)
  log "  t=$(( (t1 - T0) / 60 )) min: cores $cores; RSS $(( ${rss:-0} / 1048576 )) GB; drives $drv; disk $(echo $du | awk '{printf "%.2f", $1/1e12}') TB; products in flight $inf; RAM subtrees done $sub ($(echo $steps | awk '{printf "%.3g", $1}') steps)"
  c0=$c1; d0=$d1; t0=$t1
done
wait $HP; rc=$?
tm=$(grep "^TIME" $L/reh.log); w=$(echo "$tm" | awk '{print $3}'); u=$(echo "$tm" | awk '{print $5}'); s=$(echo "$tm" | awk '{print $7}')
log "(ii) rehearsal: rc=$rc ${tm#TIME } | $(echo "$w * 1000000000 / 2^41" | bc -l | cut -c1-5) ns/step | $(echo "($u + $s) / $w" | bc -l | cut -c1-6) cores on average | peak RSS sampled $((peakr / 1048576)) GB | peak disk sampled $(echo $peakd | awk '{printf "%.2f", $1/1e12}') TB | $(grep -ao 'certificate: [A-Z]*' $L/reh.log | tail -1) | $(grep -a '^N=' $L/reh.log | tail -1 | cut -c1-40) | sha $(sha256sum < /tmp/s10.out | cut -c1-16)"
grep -a "main thread in the disk recursion\|^disk depths\|^disk products: fewest\|^sums:\|^pipeline: [0-9]* stages\|^main thread: \|^processor:" $L/reh.log | sed 's/^/    /' | cut -c1-700 | tee -a $OUT
for d in $DR; do rm -rf $d/reh; done
log done
