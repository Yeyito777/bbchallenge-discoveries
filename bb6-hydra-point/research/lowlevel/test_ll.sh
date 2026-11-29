#!/usr/bin/env bash
# LOWLEVEL copy of engine/test.sh: checks $HYDRA (default bin/hydra_ll) against the naive baseline (bin/hydra_ref = naive/hydra_naive.c + byte export).
# For each N: sha256 of the full value from the reference vs the engine under several configs, and the
# truncated mode (-b L) vs the reference value mod 2^(64L).
#   ./test.sh [N ...]        default: a spread of sizes incl. non-powers of two
set -euo pipefail
cd "$(dirname "$0")"; E=../engine; H=${HYDRA:-bin/hydra_ll}
D=$(mktemp -d /tmp/hydra-test.XXXXXX); trap 'rm -rf "$D"' EXIT
NS=${*:-"1 63 64 65 75 127 128 129 1000 4095 4096 4097 100003 1000000 3333333 16777216 25000001"}
CONFIGS=${CONFIGS:-"-L 1|-L 2|-L 3|-L 8|-L 16|-L 64|-L 16 -p 64 -t 4 -w 2|-L 4 -l 2 -a 0.37|-L 7 -a 0.63 -p 16 -t 6 -w 3|-l 1|-L 8 -T 3 -k 64 -TL 64 -t 4|-L 4 -T 3 -k 32 -TL 1024 -TH 4096 -p 32|-T 2 -k 128 -TL 128 -a 0.6"}
fail=0; n=0
lowsha() { python3 -I -c 'import sys,hashlib; b=open(sys.argv[1],"rb").read()[:int(sys.argv[2])*8].rstrip(b"\0"); print(hashlib.sha256(b).hexdigest())' "$1" "$2"; }
for N in $NS; do
  REF_OUT=$D/ref bin/hydra_ref -n "$N" >/dev/null
  ref=$(sha256sum < "$D/ref" | cut -c1-64)
  IFS='|' read -ra CS <<< "$CONFIGS"
  for c in "${CS[@]}"; do
    $H -n "$N" $c -o "$D/e" >/dev/null
    got=$(sha256sum < "$D/e" | cut -c1-64); n=$((n+1))
    [ "$got" = "$ref" ] || { echo "FAIL N=$N [$c] $got != $ref"; fail=$((fail+1)); }
  done
  for L in 1 3 17; do
    $H -n "$N" -b $L ${TCONF:--L 8} -o "$D/t" >/dev/null
    got=$(sha256sum < "$D/t" | cut -c1-64); want=$(lowsha "$D/ref" $L); n=$((n+1))
    [ "$got" = "$want" ] || { echo "FAIL N=$N -b $L"; fail=$((fail+1)); }
  done
  echo "N=$N ok ref=${ref:0:16}"
done
echo "$n checks, $fail failures"
[ $fail = 0 ]
