#!/usr/bin/env bash
# Copy the engine's checkpoint (manifest + the files it lists) to S3, every INTERVAL seconds, consistently:
#   1. copy the manifest and hard-link every file it lists into .snap/ on each drive (files are write-once, so a
#      link keeps the bytes even after the engine deletes the original); if a file vanished first, retry;
#   2. upload linked files that are not in S3 yet (s3://BUCKET/RUN/d<i>/<file>), then the manifest copy;
#   3. delete S3 objects the uploaded manifest no longer lists.
# S3 therefore always holds a complete checkpoint: the latest uploaded manifest and everything it lists.
#   s3sync.sh BUCKET RUN DIR0,DIR1,... [INTERVAL]          (credentials: ~/.aws/credentials)
#   s3sync.sh --restore BUCKET RUN DIR0,DIR1,...          (fresh box: download the checkpoint, then run hydra -r)
set -u
if [ "$1" = --restore ]; then
  B=$2 RUN=$3; IFS=, read -ra D <<< "$4"
  aws s3 cp --quiet "s3://$B/$RUN/manifest" "${D[0]}/manifest" || exit 1
  for i in "${!D[@]}"; do aws s3 cp --quiet --recursive "s3://$B/$RUN/d$i/" "${D[$i]}/" || exit 1; done
  echo "restored $(grep -c '^E ' "${D[0]}/manifest") entries"; exit 0
fi
B=$1 RUN=$2; IFS=, read -ra D <<< "$3"; INT=${4:-60}
declare -A UP
while :; do
  for d in "${D[@]}"; do rm -rf "$d/.snap"; mkdir -p "$d/.snap"; done
  ok=1
  cp "${D[0]}/manifest" "${D[0]}/.snap/manifest" 2>/dev/null || ok=0
  if [ $ok = 1 ]; then
    files=$(awk '$1=="E"{print $3}' "${D[0]}/.snap/manifest")
    for f in $files; do for d in "${D[@]}"; do ln "$d/$f" "$d/.snap/$f" 2>/dev/null || ok=0; done; done
  fi
  if [ $ok = 1 ]; then
    t0=$(date +%s.%N); n=0
    for f in $files; do
      [ -n "${UP[$f]:-}" ] && continue
      for i in "${!D[@]}"; do aws s3 cp --quiet "${D[$i]}/.snap/$f" "s3://$B/$RUN/d$i/$f" || ok=0; done
      [ $ok = 1 ] && UP[$f]=1 && n=$((n+1))
    done
    if [ $ok = 1 ] && aws s3 cp --quiet "${D[0]}/.snap/manifest" "s3://$B/$RUN/manifest"; then
      keep=" $(echo $files | tr '\n' ' ') "
      for i in "${!D[@]}"; do
        aws s3 ls "s3://$B/$RUN/d$i/" | awk '{print $4}' | while read -r o; do
          case "$keep" in *" $o "*) ;; *) aws s3 rm --quiet "s3://$B/$RUN/d$i/$o"; unset "UP[$o]";; esac; done
      done
      for o in "${!UP[@]}"; do case "$keep" in *" $o "*) ;; *) unset "UP[$o]";; esac; done
      echo "$(date -u +%H:%M:%S) s3 checkpoint $(awk '$1=="CHAIN"{print $3, $2}' "${D[0]}/.snap/manifest") files $(echo $files | wc -w) new $n $(echo "$(date +%s.%N) - $t0" | bc) s"
    fi
  fi
  [ $ok = 1 ] || echo "$(date -u +%H:%M:%S) snapshot raced the engine; retrying"
  sleep "$INT"
done
