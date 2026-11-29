#!/usr/bin/env bash
# Session 21, second part (same box, after C3): C2 and C4 on 128 cpus, then C1 with each economy alone, to split C2's
# loss (folding vs -w 4 vs unpinned workers and smaller teams). Same file and format as s21.sh; stops at the limit.
set -u
cd ~/w; H=$(hostname); PG=results/progress.txt
log() { echo "$(date -u +%H:%M:%S) $*" >> $PG; }
while pgrep -x hydra > /dev/null; do sleep 1; done    # the run s21.sh had started (C2 on 128 cpus) finishes first
START=$(date +%s); LIMIT=${LIMIT:-560}
B5="-PK 512 -PC 16 -TF 1 8 -PI 1000"
C2="$B5 -UW 1 -TK 4096 4 -PG 41 2 47 4 -w 4"
C4="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -TK 4096 4 -PG 21 2 23 3 -w 4"
R=results/s21-$H.txt
t_of() { awk -v t="== $1:" 'index($0, t) == 1 {f = 1; next} f && /^N=/ {split($0, a, "time="); split(a[2], b, " "); print b[1]; exit}' $R; }
run() { local tag=$1 est=$2 cpus=$3 E=$4; shift 4
  if [ $(( $(date +%s) - START + est )) -gt $LIMIT ]; then log "skipped $tag (time)"; return; fi
  local ts=""; [ "$cpus" != 192 ] && ts="taskset -c 0-$((cpus - 1))"
  echo "== $tag: cpus $cpus, E=$E, $*" >> $R
  $ts engine-pipe/bin/hydra $E -t $cpus -v "$@" 2>&1 | grep -vE "^ *$" >> $R
  log "s21 $tag: $(t_of "$tag")"; }
run "C1 -w 4" 100 192 36 $B5 -w 4
run "C1 -PG" 100 192 36 $B5 -PG 41 2 47 4
run "C1 -UW -TK" 100 192 36 $B5 -UW 1 -TK 4096 4
run "C4 cpus 128" 125 128 36 $C4
log "SESSION DONE 21b"
