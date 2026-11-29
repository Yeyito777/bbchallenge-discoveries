#!/usr/bin/env bash
# Quick bit-exact check of an engine build with the pipeline (small pipelines, so it fits a few cores):
#   pipe/engquick.sh ENGINE_DIR [N ...]
# sha256 of bin/hydra's full output against bin/hydra_ref under several pipeline configs, plus truncated -b runs.
set -uo pipefail
E=$1; shift
NS=${*:-"4097 100003 1000000 3333333"}
CONFIGS=${CONFIGS:-"-t 4|-t 4 -PK 32 -PC 16|-t 4 -PK 32 -PC 16 -PM 2|-t 4 -PK 32 -PC 16 -PM 0|-t 4 -PK 16 -PC 8 -PA -PS 5|-t 4 -PK 32 -PC 16 -a 0.37|-t 4 -PK 32 -PC 8 -PU 16 -PS 5"}
TRUNC=${TRUNC:-"-t 4 -PK 32 -PC 16"}
D=$(mktemp -d /tmp/pipeeng.XXXXXX); trap 'rm -rf "$D"' EXIT
fail=0; n=0
lowsha() { python3 -I -c 'import sys,hashlib; b=open(sys.argv[1],"rb").read()[:int(sys.argv[2])*8].rstrip(b"\0"); print(hashlib.sha256(b).hexdigest())' "$1" "$2"; }
for N in $NS; do
  REF_OUT=$D/ref "$E"/bin/hydra_ref -n "$N" >/dev/null
  ref=$(sha256sum < "$D/ref" | cut -c1-64)
  IFS='|' read -ra CS <<< "$CONFIGS"
  for c in "${CS[@]}"; do
    timeout ${TMO:-120} "$E"/bin/hydra -n "$N" $c -o "$D/e" > "$D/log" 2>&1
    got=$(sha256sum < "$D/e" | cut -c1-64); n=$((n+1))
    [ "$got" = "$ref" ] || { echo "FAIL N=$N [$c]"; tail -3 "$D/log"; fail=$((fail+1)); }
  done
  for L in 1 3 17; do
    timeout ${TMO:-120} "$E"/bin/hydra -n "$N" $TRUNC -b $L -o "$D/t" >/dev/null 2>&1
    got=$(sha256sum < "$D/t" | cut -c1-64); want=$(lowsha "$D/ref" $L); n=$((n+1))
    [ "$got" = "$want" ] || { echo "FAIL N=$N [$TRUNC] -b $L"; fail=$((fail+1)); }
  done
  echo "N=$N done"
done
echo "$n checks, $fail failures"
[ $fail = 0 ]
