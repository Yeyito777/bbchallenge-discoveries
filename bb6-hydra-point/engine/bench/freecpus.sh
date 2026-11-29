#!/usr/bin/env bash
# CPUs no thread of the running hydra is pinned to (its depth workers, spinning helpers and main thread are pinned
# to one CPU each), as a taskset list: run side jobs such as the off-box copy there so they never preempt a spinner.
#   taskset -c "$(bench/freecpus.sh)" python3 bench/ckpt_store.py push ...
pid=$(pgrep -xo hydra) || { echo "no hydra running" >&2; exit 1; }
pinned=" "
for t in /proc/$pid/task/*; do
  l=$(awk '/^Cpus_allowed_list/{print $2}' $t/status)
  [[ $l =~ ^[0-9]+$ ]] && pinned="$pinned$l "
done
free=(); for ((c = 0; c < $(nproc --all); c++)); do [[ $pinned == *" $c "* ]] || free+=($c); done
[ ${#free[@]} -gt 0 ] || { echo "no free cpu" >&2; exit 1; }
(IFS=,; echo "${free[*]}")
