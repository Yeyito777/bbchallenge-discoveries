#!/usr/bin/env bash
# Pre-flight at full size on the run box: the startup shape check for the run's command line, then the depth-2
# disk power built exactly as the run builds it (last step: the run's largest multiply shape, 355e9 x 355e9 limbs,
# with the run's per-product thread count), independently checked (dlevel.c dpretest). Samples disk use and RSS.
#   bench/preflight.sh [PRETH]
cd ~/engine; mkdir -p results; out=results/preflight-$(hostname -s).txt; : > $out
D=$(ls -d /mnt/d* | sort -V | paste -sd,); for d in ${D//,/ }; do sudo rm -rf $d/* $d/.snap; done
echo "== $(date -u +%T) startup shape check, run command line" >> $out
bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -U 40 -H 12000 -HK 5 -plan >> $out 2>&1; echo "exit $?" >> $out
( while sleep 20; do echo "$(date +%s) $(df -B1 --total ${D//,/ } | awk 'END{print $3}') $(ps -o rss= -C hydra | awk '{s+=$1} END{print s+0}')"; done ) > ~/samp.log & S=$!
echo "== $(date -u +%T) pretest" >> $out
/usr/bin/time -v bin/hydra -t 192 -O 192 -preth ${1:-48} -D $D -M 2000000000 -U 40 -v -G ~/pre.log \
  -pretest 448507088733 -preL 448507088735 > ~/pre.out 2> ~/pre.err; echo "exit $?" >> $out
kill $S
grep -E "PRETEST|disk power|disk products|pretest|Maximum resident|Elapsed" ~/pre.err >> $out
awk 'NR==1{t0=$1} {if ($2>d) {d=$2; td=$1-t0} if ($3>r) {r=$3; tr=$1-t0}} END {printf "peak disk used %.2f TB at +%d s; peak RSS %.1f GB at +%d s\n", d/1e12, td, r/1e6, tr}' ~/samp.log >> $out
for d in ${D//,/ }; do sudo rm -rf $d/*; done; echo DONE >> $out
