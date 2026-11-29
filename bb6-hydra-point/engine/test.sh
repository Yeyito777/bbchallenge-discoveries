#!/usr/bin/env bash
# Bit-for-bit check of bin/hydra against the naive baseline (bin/hydra_ref = naive/hydra_naive.c + byte export).
# For each N: sha256 of the full value from the reference vs the engine under several configs, and the
# truncated mode (-b L) vs the reference value mod 2^(64L).
#   ./test.sh [N ...]        default: a spread of sizes incl. non-powers of two
set -euo pipefail
PIPE=${PIPE:-}      # e.g. PIPE="-PK 256 -PC 16": appended to every run (pipeline on)
T="timeout -k 5 ${TMO:-600}"   # every run fails after TMO seconds instead of hanging
# SUMS lane: -SM 1 configurations (their own -PK overrides PIPE's), each also with -b 1 and -b 17; "-Z" ones must
# certify; SMCONFIGS="" skips them
SMCONFIGS=${SMCONFIGS-"-PK 32 -PC 16 -SM 1|-PK 64 -PC 16 -SM 1 -SMS 1 -a 0.37|-PK 48 -PC 16 -SM 1 -Z 2|-PK 32 -PC 8 -PU 16 -SM 1 -SMS 1 -l 2 -T 3 -TL 64 -TH 100000|-PK 64 -PC 16 -SM 1 -SMF 1 -UW 1 -TK 64 2 -T 4 -TL 64 -TH 100000 -k 64"}
cd "$(dirname "$0")"
D=$(mktemp -d /tmp/hydra-test.XXXXXX); trap 'rm -rf "$D"' EXIT
NS=${*:-"1 63 64 65 75 127 128 129 1000 4095 4096 4097 100003 1000000 3333333 16777216 25000001"}
CONFIGS=${CONFIGS:-"-l 1|-L 0 -T 1|-T 3 -TL 64 -TH 100000 -L 8|-S 8 4096 -p 16 -t 8|-k 64 -m 1|-t 6 -A 64 -W 64|-k 1 -p 100000|-l 2|-l 4 -a 0.37|-l 1 -a 0.63|-p 64 -t 4 -w 2|-p 16 -t 6 -w 3 -a 0.55|-l 3 -p 1024 -t 4"}
fail=0; n=0
lowsha() { python3 -I -c 'import sys,hashlib; b=open(sys.argv[1],"rb").read()[:int(sys.argv[2])*8].rstrip(b"\0"); print(hashlib.sha256(b).hexdigest())' "$1" "$2"; }
for N in $NS; do
  REF_OUT=$D/ref $T bin/hydra_ref -n "$N" >/dev/null
  ref=$(sha256sum < "$D/ref" | cut -c1-64)
  IFS='|' read -ra CS <<< "$CONFIGS"
  for c in "${CS[@]}"; do
    $T bin/hydra -n "$N" $PIPE $c -o "$D/e" >/dev/null || { echo "FAIL N=$N [$c] exit $?"; fail=$((fail+1)); continue; }
    got=$(sha256sum < "$D/e" | cut -c1-64); n=$((n+1))
    [ "$got" = "$ref" ] || { echo "FAIL N=$N [$c] $got != $ref"; fail=$((fail+1)); }
  done
  for L in 1 3 17; do
    $T bin/hydra -n "$N" $PIPE -b $L -o "$D/t" >/dev/null || { echo "FAIL N=$N -b $L exit $?"; fail=$((fail+1)); continue; }
    got=$(sha256sum < "$D/t" | cut -c1-64); want=$(lowsha "$D/ref" $L); n=$((n+1))
    [ "$got" = "$want" ] || { echo "FAIL N=$N -b $L"; fail=$((fail+1)); }
  done
  if [ -n "$SMCONFIGS" ]; then IFS='|' read -ra SC <<< "$SMCONFIGS"; for c in "${SC[@]}"; do
    $T bin/hydra -n "$N" $PIPE $c -o "$D/e" >/dev/null 2>"$D/err" || { echo "FAIL N=$N [$c] exit $?"; tail -2 "$D/err"; fail=$((fail+1)); continue; }
    got=$(sha256sum < "$D/e" | cut -c1-64); n=$((n+1))
    [ "$got" = "$ref" ] || { echo "FAIL N=$N [$c] $got != $ref"; fail=$((fail+1)); }
    if [[ "$c" == *-Z* ]] && [ "$N" -ge 64 ]; then grep -q "certificate: OK" "$D/err" || { echo "FAIL N=$N [$c] certificate"; fail=$((fail+1)); }; fi
    grep -q -- "-SM 1 off" "$D/err" && { echo "FAIL N=$N [$c]: -SM switched itself off ($(grep -- '-SM 1 off' "$D/err"))"; fail=$((fail+1)); }
    for L in 1 17; do
      $T bin/hydra -n "$N" $PIPE $c -b $L -o "$D/t" >/dev/null 2>"$D/err" || { echo "FAIL N=$N [$c] -b $L exit $?"; fail=$((fail+1)); continue; }
      got=$(sha256sum < "$D/t" | cut -c1-64); want=$(lowsha "$D/ref" $L); n=$((n+1))
      [ "$got" = "$want" ] || { echo "FAIL N=$N [$c] -b $L"; fail=$((fail+1)); }
    done
  done; fi
  echo "N=$N ok ref=${ref:0:16}"
done
echo "$n checks, $fail failures"
[ $fail = 0 ]
