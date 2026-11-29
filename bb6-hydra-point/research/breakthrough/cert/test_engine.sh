#!/usr/bin/env bash
# The certificate inside the real engine.  Usage: ./test_engine.sh ENGINE_BUILD_DIR [scratch dir for disk mode]
# ENGINE_BUILD_DIR holds bin/hydra built with engine-hooks.patch applied, and bin/hydra_ref.
#  1. every engine configuration, several sizes: certificate OK and output identical to the reference
#  2. injected faults with the engine's own residue checks off (-Q 1): the certificate must fail
#  3. forced disk mode, uninterrupted: certificate OK
set -uo pipefail
E=$(cd "$1" && pwd); S=${2:-$(mktemp -d /tmp/cert-eng.XXXXXX)}; mkdir -p "$S"
H=$E/bin/hydra; R=$E/bin/hydra_ref; pass=0; bad=0
CONFIGS="-l 1|-L 0 -T 1|-T 3 -TL 64 -TH 100000 -L 8|-S 8 4096 -p 16 -t 8|-k 64 -m 1|-t 6 -A 64 -W 64|-k 1 -p 100000|-l 2|-l 4 -a 0.37|-l 1 -a 0.63|-p 64 -t 4 -w 2|-p 16 -t 6 -w 3 -a 0.55|-l 3 -p 1024 -t 4"
IFS='|' read -ra CS <<< "$CONFIGS"
for N in 64 65 129 4097 100003 1000000 3333333 16777216 25000001; do
  REF_OUT=$S/ref "$R" -n "$N" >/dev/null
  for c in "${CS[@]}"; do
    o=$("$H" -n "$N" $c -Z 3 -o "$S/e" 2>&1)
    if grep -q "certificate: OK" <<< "$o" && cmp -s "$S/ref" "$S/e"; then pass=$((pass+1)); else bad=$((bad+1)); echo "BAD N=$N [$c]: $(grep -i certif <<< "$o")"; fi
  done
done
echo "1. true runs: $pass accepted with identical output, $bad bad"
caught=0; missed=0; nofault=0
for N in 3333333 16777216 25000001; do for d in 3 5 7 9 11; do for c in "-p 16 -t 6" "-p 64 -t 4 -w 2" "-T 3 -TL 64 -TH 100000 -L 8 -p 32 -t 6"; do
  REF_OUT=$S/ref "$R" -n "$N" >/dev/null
  o=$(HYDRA_FAULT=$d "$H" -n "$N" $c -Q 1 -Z 3 -o "$S/e" 2>&1); rc=$?
  if cmp -s "$S/ref" "$S/e" 2>/dev/null && [ $rc = 0 ]; then nofault=$((nofault+1))        # the hook did not fire at this depth
  elif grep -q "certificate: FAILED" <<< "$o" && [ $rc = 3 ]; then caught=$((caught+1))
  else missed=$((missed+1)); echo "MISSED N=$N depth=$d [$c] rc=$rc: $(grep -i certif <<< "$o")"; fi
done; done; done
echo "2. injected faults: $caught caught, $missed missed ($nofault runs where the hook did not fire)"
dpass=0; dbad=0
for N in 16777216 25000001; do for M in 1024 4096 16384; do
  REF_OUT=$S/ref "$R" -n "$N" >/dev/null; rm -rf "$S/d0" "$S/d1"; mkdir -p "$S/d0" "$S/d1"
  o=$("$H" -n "$N" -D "$S/d0,$S/d1" -M $M -DS $M -t 6 -Z 3 -o "$S/e" 2>&1)
  if grep -q "certificate: OK" <<< "$o" && cmp -s "$S/ref" "$S/e"; then dpass=$((dpass+1)); else dbad=$((dbad+1)); echo "BAD disk N=$N M=$M: $(tail -2 <<< "$o")"; fi
done; done
echo "3. forced disk mode: $dpass accepted with identical output, $dbad bad"
rm -rf "$S"
[ $bad = 0 ] && [ $missed = 0 ] && [ $dbad = 0 ] && [ $caught -gt 0 ]
