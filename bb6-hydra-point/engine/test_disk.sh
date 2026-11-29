#!/usr/bin/env bash
# Forced out-of-core mode: cap RAM depths at -M limbs so the top depths run on disk (files in a temp dir, two
# "drives"), and compare sha256 with the reference (full values) and with the reference mod 2^(64L) (truncated).
#   ./test_disk.sh [N ...]        env DISKDIR (default /tmp), CONFIGS
set -euo pipefail
PIPE=${PIPE:-}      # e.g. PIPE="-PK 256 -PC 16": appended to every run (pipeline on)
cd "$(dirname "$0")"
exec 9>/tmp/hydra-disk-test.lock; flock -n 9 || { echo "another disk test is running"; exit 1; }
D=$(mktemp -d "${DISKDIR:-/tmp}/hydra-dtest.XXXXXX"); trap 'rm -rf "$D"' EXIT
mkdir -p "$D/d0" "$D/d1"; DA=${DISKS:-"$D/d0,$D/d1"}; D0=${DA%%,*}   # env DISKS=dir,dir: real drives
NS=${*:-"100003 1000037 3333333 16777216 25000001"}
# "-M 4096 -t 4" sets no -DS on purpose: it runs with the engine's default DSMALL (2^20 limbs), so at these sizes
# every product of its disk depths is done in RAM (0 disk products); it tests the default configuration.
# the last two: SUMS lane, -SM 1 below the disk depths (RAM subtrees are -SM roots), the second with -SMS 1 stress
CONFIGS=${CONFIGS:-"-M 1024 -DS 1024|-M 4096 -t 4|-M 16384 -nodirect -DS 4096|-M 2048 -O 2 -DS 2048|-M 2048 -DS 2048 -U 0.00002|-M 2048 -DS 2048 -O 6 -XB 2.5|-M 2048 -DS 2048 -XR 0.02|-M 4096 -DS 4096 -XR 100|-M 2048 -DS 2048 -HX 2,3,4|-M 2048 -DS 2048 -NOSUM|-M 2048 -DS 2048 -XT 64|-M 2048 -DS 2048 -PK 32 -PC 16 -SM 1|-M 4096 -DS 4096 -PK 64 -PC 16 -SM 1 -SMS 1"}
T="timeout -k 5 ${TMO:-600}"   # every run fails after TMO seconds instead of hanging
BCFGS=${BCFGS-"|-PK 32 -PC 16 -SM 1"}   # extra options of the truncated runs (the empty one: none)
lowsha() { python3 -I -c 'import sys,hashlib; b=open(sys.argv[1],"rb").read()[:int(sys.argv[2])*8].rstrip(b"\0"); print(hashlib.sha256(b).hexdigest())' "$1" "$2"; }
fail=0; n=0; prods=""; declare -a tot; IFS='|' read -ra CS <<< "$CONFIGS"
for N in $NS; do
  REF_OUT=$D/ref $T bin/hydra_ref -n "$N" >/dev/null; ref=$(sha256sum < "$D/ref" | cut -c1-64)
  IFS='|' read -ra CS <<< "$CONFIGS"
  for c in "${CS[@]}"; do
    $T bin/hydra -n "$N" $PIPE $c -D "$DA" -v -o "$D/e" 2> "$D/log" >/dev/null || { echo "FAIL N=$N [$c] exit"; cat "$D/log" | tail -3; fail=$((fail+1)); continue; }
    got=$(sha256sum < "$D/e" | cut -c1-64); n=$((n+1))
    dd=$(grep -o "disk depths [0-9]*" "$D/log" || echo "disk depths 0")
    np=$( { grep -o "): [0-9]* products" "$D/log" || true; } | grep -o "[0-9]*" | head -1 || true); np=${np:-0}; prods="$prods $np"
    [ "$got" = "$ref" ] || { echo "FAIL N=$N [$c] ($dd)"; fail=$((fail+1)); }
    ci=0; for x in "${CS[@]}"; do [ "$x" = "$c" ] && break; ci=$((ci+1)); done; tot[$ci]=$(( ${tot[$ci]:-0} + np ))
  done
  IFS='|' read -ra BC <<< "$BCFGS"; [ ${#BC[@]} = 0 ] && BC=("")
  for bc in "${BC[@]}"; do for L in 1 17; do
    $T bin/hydra -n "$N" $PIPE -M 2048 -DS 2048 $bc -b $L -D "$DA" -o "$D/t" 2>/dev/null >/dev/null || { echo "FAIL N=$N [$bc] -b $L exit"; fail=$((fail+1)); continue; }
    got=$(sha256sum < "$D/t" | cut -c1-64); want=$(lowsha "$D/ref" $L); n=$((n+1))
    [ "$got" = "$want" ] || { echo "FAIL N=$N [$bc] -b $L"; fail=$((fail+1)); }
  done; done
  left=$(ls "$D0" | wc -l); [ "$left" = 0 ] || { echo "LEAK N=$N: $left files left"; fail=$((fail+1)); for x in ${DA//,/ }; do rm -f "$x"/*; done; }
  echo "N=$N ok ($dd; disk products per config:$prods)"; prods=""
done
# configurations with -DS force small products out of core: over a run that reaches 16,777,216 steps each must
# have run some (the -DS rename once left the suite running with no disk products at all)
maxn=0; for N in $NS; do [ "$N" -gt $maxn ] && maxn=$N; done
if [ $maxn -ge 16777216 ]; then ci=0; for c in "${CS[@]}"; do
  [[ "$c" == *-DS* ]] && [ "${tot[$ci]:-0}" = 0 ] && { echo "FAIL [$c]: no disk products ran"; fail=$((fail+1)); }; ci=$((ci+1)); done; fi
echo "disk products per config over all sizes: $(for ci in "${!CS[@]}"; do printf '%s ' "${tot[$ci]:-0}"; done)"
echo "$n checks, $fail failures"
[ $fail = 0 ]
