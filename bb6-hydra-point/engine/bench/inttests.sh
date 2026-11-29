#!/usr/bin/env bash
# Integration branch tests on a dev box with >= 48 cores (the pipeline's 26 stage threads at -PK 256 -PC 16 must not
# exceed the physical cores) and >= 2 drives at /mnt/d*: the pipeline, the certificate and the disk code all on, and
# each off. Runs without the pipeline go in parallel; runs with it one at a time.
#   bash bench/inttests.sh        from the integration engine directory (~/engine), drives mounted (bench/devbox.sh)
set -uo pipefail
cd "$(dirname "$0")/.."
DR=($(ls -d /mnt/d* | sort -V)); OUT=results/inttests-$(hostname).txt; mkdir -p results
PK="-PK 256 -PC 16"
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT; }
suite() {   # suite LABEL SCRIPT PIPE DISKS: run one suite, keep its tail
  local lab=$1 sc=$2 p=$3 dk=$4 t0=$(date +%s)
  case $sc in
    test_disk.sh) PIPE="$p" DISKS="$dk" ./$sc > /tmp/it.$lab 2>&1 ;;
    test_cert.sh) PIPE="$p" DISKDIR="${dk%%,*}" ./$sc > /tmp/it.$lab 2>&1 ;;
    *)            PIPE="$p" ./$sc > /tmp/it.$lab 2>&1 ;;
  esac
  local rc=$?
  { echo "== $lab: $sc PIPE=\"$p\" exit $rc ($(( $(date +%s) - t0 )) s)"; grep -E "FAIL|BAD|MISSED|LEAK" /tmp/it.$lab | head -10; tail -4 /tmp/it.$lab; } >> $OUT
}
log "integration tests on $(nproc) cores, ${#DR[@]} drives, THP $(cat /sys/kernel/mm/transparent_hugepage/enabled), code $(cat VERSION 2>/dev/null)"
if [ -z "${SHORT:-}" ]; then
log "without the pipeline, in parallel: test_disk -Z 2 (certificate + disk), test_cert (certificate + disk)"
suite disk_cert test_disk.sh "-Z 2" "${DR[0]},${DR[1]}" &
suite cert_nopipe test_cert.sh "" "${DR[2]:-${DR[1]}}" & wait
fi
log "with the pipeline, one at a time"
suite ram_pipe_cert test.sh "$PK -Z 2" ""
suite disk_pipe_cert test_disk.sh "$PK -Z 2" "${DR[0]},${DR[1]}"
[ -z "${SHORT:-}" ] && suite disk_pipe test_disk.sh "$PK" "${DR[0]},${DR[1]}"
suite cert_pipe test_cert.sh "$PK" "${DR[0]}"
log done; cat $OUT
