#!/usr/bin/env bash
# The run certificate (-Z) in disk mode: segments with -b 1, the whole run without -b, injected faults, kill/resume.
#   ./test_cert.sh            env DISKDIR (default /tmp)
# 1. forced disk, -b 1 and whole: certificate OK and output equal to the reference (low limb with -b 1)
# 2. faults with the engine's own checks off (-Q 1): a RAM product (HYDRA_FAULT=depth) or every disk product
#    (OOC_FAULT): the certificate must fail (exit 3)
# 3. kill -9 during a checkpointed run, resume: certificate OK; a fault made before the kill is still caught after it
set -uo pipefail
PIPE=${PIPE:-}      # e.g. PIPE="-PK 256 -PC 16": appended to every run (pipeline on), as in test.sh / test_disk.sh
cd "$(dirname "$0")"; D=$(mktemp -d ${DISKDIR:-/tmp}/hcert.XXXXXX); trap 'rm -rf "$D"' EXIT
H="timeout -k 5 ${TMO:-600} bin/hydra"; pass=0; bad=0   # every run fails after TMO seconds instead of hanging
SM_=${SM_-"-PK 32 -PC 16 -SM 1"}   # SUMS lane: the -SM 1 configuration added to sections 1 and 2 (SM_="" skips it)
dd_() { rm -rf "$D/a" "$D/b"; mkdir -p "$D/a" "$D/b"; }
ref() { REF_OUT=$D/ref bin/hydra_ref -n "$1" >/dev/null; head -c 8 "$D/ref" > "$D/ref1"; }
nck() { local c; c=$(grep -c ' ckpt ' "$1" 2>/dev/null); echo "${c:-0}"; }
dl() { echo $(( $(date +%s) + ${TMO:-600} )); }   # deadline of a wait loop (section 3): the run is killed and counted bad after TMO s
ok() { if [ "$1" = 1 ]; then pass=$((pass+1)); else bad=$((bad+1)); echo "BAD: $2"; fi; }
for N in 1000037 3333333 16777216 25000001; do ref $N
  CS1=("-M 1024 -DS 1024" "-M 4096" "-M 2048 -DS 2048 -O 2" "-M 16384 -nodirect -DS 4096"); [ -n "$SM_" ] && CS1+=("-M 2048 -DS 2048 $SM_" "-M 1048576 $SM_")
  for c in "${CS1[@]}"; do
    for b in "-b 1" ""; do dd_
      o=$(OMP_NUM_THREADS=4 $H -n $N $PIPE -t 6 -D $D/a,$D/b $c $b -Z 2 -C -o $D/e 2>&1); rc=$?
      if [ -n "$b" ]; then cmp -s $D/ref1 $D/e && s=1 || s=0; else cmp -s $D/ref $D/e && s=1 || s=0; fi
      grep -q "certificate: OK" <<< "$o" && [ $rc = 0 ] && [ $s = 1 ]; ok $([ $? = 0 ] && echo 1 || echo 0) "N=$N [$c $b] rc=$rc same=$s $(grep -a certificate: <<< "$o" | tail -1)"
    done; done; done
echo "1. true runs: $pass accepted with the reference output, $bad bad"
caught=0; missed=0; nofire=0
for N in 3333333 16777216; do ref $N
  FS=("HYDRA_FAULT=9" "HYDRA_FAULT=11" "HYDRA_FAULT=13" "OOC_FAULT=1"); [ -n "$SM_" ] && FS+=("HYDRA_FAULT=9 SM" "HYDRA_FAULT=11 SM" "HYDRA_FAULT=13 SM")
  for f in "${FS[@]}"; do for b in "-b 1" ""; do dd_
    xo=""; [[ "$f" == *" SM" ]] && xo=$SM_
    o=$(env ${f% SM} OMP_NUM_THREADS=4 $H -n $N $PIPE -t 6 -D $D/a,$D/b -M 1024 -DS 512 -Q 1 $xo $b -Z 2 -o $D/e 2>&1); rc=$?
    if [ -n "$b" ]; then cmp -s $D/ref1 $D/e && s=1 || s=0; else cmp -s $D/ref $D/e && s=1 || s=0; fi
    if [ $rc = 0 ] && [ $s = 1 ]; then nofire=$((nofire+1))
    elif [ $rc = 3 ] && grep -aq "certificate segment\|certificate: FAILED\|INTEGRITY FAILURE: certificate" <<< "$o"; then caught=$((caught+1))
    else missed=$((missed+1)); echo "MISSED N=$N $f [$b] rc=$rc same=$s: $(grep -a certif <<< "$o" | tail -2)"; fi
  done; done; done
echo "2. injected faults: $caught caught, $missed missed ($nofire runs where the hook did not fire)"
# 3. kill and resume
rpass=0; rbad=0
N=25000001; ref $N
# kill points: three on the default path; with SM_ set, one more killed and resumed with SM_ (SUMS lane: RAM subtrees
# are -SM roots, the disk depths checkpoint whole numbers between them)
KS=("40 " "120 " "250 "); [ -n "$SM_" ] && KS+=("120 $SM_")
for kk in "${KS[@]}"; do k=${kk%% *}; xo=${kk#* }; dd_; rm -f $D/log
  OMP_NUM_THREADS=4 bin/hydra -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 $xo -b 1 -Z 2 -C -G $D/log -o $D/e > /dev/null 2>&1 & P=$!   # no timeout wrapper: P must be the engine (kill -9)
  e=$(dl); while kill -0 $P 2>/dev/null && [ "$(nck $D/log)" -lt $k ] && [ $(date +%s) -lt $e ]; do sleep 0.2; done
  kill -9 $P 2>/dev/null; wait $P 2>/dev/null; echo "  killed at $(nck $D/log) checkpoints [$xo]"
  o=$(OMP_NUM_THREADS=4 $H -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 $xo -b 1 -Z 2 -C -r -o $D/e 2>&1); rc=$?
  cmp -s $D/ref1 $D/e && grep -q "certificate: OK" <<< "$o" && [ $rc = 0 ] && rpass=$((rpass+1)) || { rbad=$((rbad+1)); echo "BAD resume after $k ckpts [$xo] rc=$rc: $(grep -a certif <<< "$o" | tail -1)"; }
done
fpass=0; fbad=0
for k in 5 20; do dd_; rm -f $D/log      # a fault before the kill (engine checks off), resume without it: still caught
  HYDRA_FAULT=11 OMP_NUM_THREADS=4 bin/hydra -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 -b 1 -Q 1 -Z 2 -C -G $D/log -o $D/e > $D/f.out 2>&1 & P=$!
  e=$(dl); while kill -0 $P 2>/dev/null && [ "$(nck $D/log)" -lt $k ] && [ $(date +%s) -lt $e ]; do sleep 0.2; done
  kill -9 $P 2>/dev/null; wait $P 2>/dev/null
  if grep -aq "INTEGRITY FAILURE" $D/f.out; then fpass=$((fpass+1)); echo "  fault caught before the kill"; continue; fi
  o=$(OMP_NUM_THREADS=4 $H -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 -b 1 -Z 2 -C -r -o $D/e 2>&1); rc=$?
  [ $rc = 3 ] && grep -aq "certificate" <<< "$o" && { fpass=$((fpass+1)); echo "  fault caught after the resume: $(grep -a 'INTEGRITY' <<< "$o" | head -1)"; } || { fbad=$((fbad+1)); echo "MISSED fault before kill at $k: rc=$rc $(grep -a certif <<< "$o" | tail -1)"; }
done
# a fault inside a disk product before the kill: OOC_FAULT=2 flips the lowest limb of every out-of-core product (so it reaches
# the truncated result in any tree shape; OOC_FAULT=1's bit can land above a node's truncation)
# (never a RAM product). Control: with the engine's checks on, its residue check names the product (s<K>: a disk
# power, t<path>: a node product).
# Then with -Q 1: kill once a product has finished (a T entry in the manifest) and w more checkpoints; the
# resume, without the fault, must fail the certificate. A case counts only if the fault changed the result: a resume
# that ends with the reference's low limb and the certificate OK means the flipped bit never reached the output
# (it happens with other tree shapes, e.g. the pipeline's): not tested, not a miss. A miss is a wrong result accepted.
# So is a kill before any product had finished (timing). At least one case must be caught, none missed.
dd_; o=$(OOC_FAULT=2 OMP_NUM_THREADS=4 $H -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 -b 1 -Z 2 -o $D/e 2>&1)
grep -aq "INTEGRITY FAILURE: product residue (" <<< "$o" && ctl=1 || ctl=0
echo "  control, engine checks on: $(grep -a 'INTEGRITY' <<< "$o" | head -1)"
dpass=0; dbad=0; dnot=0
for w in 0 5 20; do dd_; rm -f $D/log
  OOC_FAULT=2 OMP_NUM_THREADS=4 bin/hydra -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 -b 1 -Q 1 -Z 2 -C -G $D/log -o $D/e > $D/f.out 2>&1 & P=$!
  e=$(dl); while kill -0 $P 2>/dev/null && ! grep -q '^E T' $D/a/manifest 2>/dev/null && [ $(date +%s) -lt $e ]; do sleep 0.05; done
  c0=$(nck $D/log); e=$(dl); while kill -0 $P 2>/dev/null && [ "$(nck $D/log)" -lt $((c0 + w)) ] && [ $(date +%s) -lt $e ]; do sleep 0.1; done
  tl=$(grep -a '^E T' $D/a/manifest 2>/dev/null | awk '{print $2}' | paste -sd, -)
  kill -9 $P 2>/dev/null; wait $P 2>/dev/null
  if [ -z "$tl" ]; then dnot=$((dnot+1)); echo "  not tested: no disk product had finished at the kill (w=$w)"; continue; fi
  if grep -aq "INTEGRITY FAILURE" $D/f.out; then dbad=$((dbad+1)); echo "BAD: caught before the kill (w=$w), not the case tested"; continue; fi
  o=$(OMP_NUM_THREADS=4 $H -n $N $PIPE -t 6 -D $D/a,$D/b -M 2048 -DS 2048 -b 1 -Z 2 -C -r -o $D/e 2>&1); rc=$?
  cmp -s $D/ref1 $D/e && same=1 || same=0
  if [ $rc = 0 ] && [ $same = 1 ] && grep -aq "certificate: OK" <<< "$o"; then dnot=$((dnot+1))
    echo "  not tested: the fault did not change the result (w=$w, products $tl; resume gives the reference low limb, certificate OK)"
  elif [ $rc = 3 ] && grep -aq "INTEGRITY FAILURE: certificate\|certificate: FAILED" <<< "$o"; then dpass=$((dpass+1))
    echo "  disk-product fault before the kill (w=$w; finished products in the manifest at the kill: $tl): caught after the resume: $(grep -a 'INTEGRITY' <<< "$o" | head -1)"
  else dbad=$((dbad+1)); echo "MISSED disk-product fault before kill (w=$w, products $tl): rc=$rc, reference low limb: $same, $(grep -a certif <<< "$o" | tail -1)"; fi
done
echo "3. kill and resume: $rpass of ${#KS[@]} accepted with the reference low limb; faults before the kill: $fpass caught, $fbad missed (RAM product), $dpass caught, $dbad bad, $dnot not tested (disk product; control $ctl)"
# 4. [DISK] sums (-DSUM): kill while a node's value is still a sum of addends (manifest entries key+j), resume;
# with -b 1 and without -b (whole output), the certificate on. Resuming such a run with -NOSUM must refuse.
spass=0; sbad=0; snot=0
N=25000001; ref $N
SC4=("-b 1|1|" "-b 1|3|" "|1|" "|3|"); [ -n "$SM_" ] && SC4+=("-b 1|3|$SM_" "|3|$SM_")   # SUMS lane: two cases with SM_ too
for sc in "${SC4[@]}"; do IFS='|' read -r v m xo <<< "$sc"; dd_; rm -f $D/log
  OMP_NUM_THREADS=4 bin/hydra -n $N $PIPE -DSUM $xo -t 6 -D $D/a,$D/b -M 2048 -DS 2048 $v -Z 2 -C -G $D/log -o $D/e > /dev/null 2>&1 & P=$!   # no timeout wrapper: P must be the engine (kill -9)
  seen=0; e=$(dl); while kill -0 $P 2>/dev/null && [ $(date +%s) -lt $e ]; do
    if grep -q '^E [^ ]*+[0-9]* ' $D/a/manifest 2>/dev/null; then seen=$((seen+1)); [ $seen -ge $m ] && break; sleep 0.25; else sleep 0.02; fi; done
  kill -9 $P 2>/dev/null; wait $P 2>/dev/null
  held=$(grep -c '^E [^ ]*+[0-9]* ' $D/a/manifest 2>/dev/null); held=${held:-0}
  grep -q ' done bits ' $D/log 2>/dev/null && held=0      # killed after the run had finished (in its clean-up)
  if [ "$held" = 0 ]; then snot=$((snot+1)); echo "  not tested: no sum in the manifest at the kill ($v, m=$m $xo)"; continue; fi
  if [ $m = 1 ]; then o=$(OMP_NUM_THREADS=4 $H -n $N $PIPE -NOSUM $xo -t 6 -D $D/a,$D/b -M 2048 -DS 2048 $v -Z 2 -C -r -o $D/e 2>&1); rc=$?
    [ $rc = 2 ] && grep -q "resume the same way" <<< "$o" || { sbad=$((sbad+1)); echo "BAD: resume with -NOSUM was not refused (rc=$rc)"; }; fi
  o=$(OMP_NUM_THREADS=4 $H -n $N $PIPE -DSUM $xo -t 6 -D $D/a,$D/b -M 2048 -DS 2048 $v -Z 2 -C -r -o $D/e 2>&1); rc=$?
  want=$D/ref1; [ -z "$v" ] && want=$D/ref
  if cmp -s $want $D/e && grep -q "certificate: OK" <<< "$o" && [ $rc = 0 ]; then spass=$((spass+1)); echo "  resumed with $held addend entries of sums in the manifest (${v:-whole output}, m=$m $xo): OK"
  else sbad=$((sbad+1)); echo "BAD: sums resume (${v:-whole output}, m=$m $xo) rc=$rc: $(grep -a 'certif\|INTEGRITY' <<< "$o" | tail -1)"; fi
done
echo "4. sums: kill while a value is a sum, resume: $spass accepted, $sbad bad, $snot not tested"
[ $bad = 0 ] && [ $missed = 0 ] && [ $caught -gt 0 ] && [ $rbad = 0 ] && [ $fbad = 0 ] && [ $dbad = 0 ] && [ $dpass -ge 1 ] && [ $ctl = 1 ] && [ $sbad = 0 ] && [ $spass -ge 2 ]
