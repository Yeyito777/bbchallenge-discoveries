#!/bin/bash
# S3 checkpoint push; restarts itself (e.g. after hydra stops) until ~/push.stop exists
cd ~/engine
while [ ! -e ~/push.stop ]; do
  if pgrep -x hydra >/dev/null && C=$(bench/freecpus.sh 2>/dev/null); then
    D=$(ls -d /mnt/d* | sort -V | paste -sd,)
    taskset -c "$C" python3 -I bench/ckpt_store.py push urls:$HOME/urls.json hydra-run2 "$D" --every 0 --workers 64 --pool 40000 >> ~/push.log 2>&1
    echo "$(date +%T) push exited rc=$?" >> ~/push.log
  fi
  sleep 60
done
