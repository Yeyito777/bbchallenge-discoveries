#!/usr/bin/env bash
# NVMe access patterns of an out-of-core (y-cruncher style) multiply, on raw instance-store drives (DESTROYS their data).
# fio, io_uring, O_DIRECT. Usage: nvme_fio.sh OUT_FILE [RUNTIME_S]    Drives: every non-root NVMe namespace.
set -u
out=$1; rt=${2:-20}
root=$(lsblk -no PKNAME "$(findmnt -no SOURCE /)" | head -1)
drives=$(lsblk -dno NAME,TYPE | awk '$2=="disk"{print $1}' | grep nvme | grep -v "^$root$")
echo "drives: $drives (root $root)" | tee "$out"
for d in $drives; do sudo nvme id-ctrl /dev/$d 2>/dev/null | grep -E "^mn |^fr " | tr -s " " | tee -a "$out"; lsblk -dno NAME,SIZE /dev/$d | tee -a "$out"; done
run() {   # name, then fio args; prints aggregate read/write GB/s and cpu
  local name=$1; shift
  local j; j=$(sudo fio --output-format=json --direct=1 --ioengine=io_uring --time_based --runtime=$rt --ramp_time=3 --group_reporting "$@" 2>/dev/null)
  python3 -I "$(dirname "$0")/fiosum.py" "$name" <<< "$j" | tee -a "$out"
}
one=$(echo $drives | awk '{print $1}')
files() { local s=""; for d in $drives; do s="$s --name=$d --filename=/dev/$d"; done; echo $s; }
for bs in 128k 1m 4m 16m; do for qd in 4 16 64; do
  run "1 drive  seq read  bs=$bs qd=$qd" --name=r --filename=/dev/$one --rw=read --bs=$bs --iodepth=$qd
done; done
for bs in 1m 4m; do for qd in 16 64; do
  run "1 drive  seq write bs=$bs qd=$qd" --name=w --filename=/dev/$one --rw=write --bs=$bs --iodepth=$qd
done; done
run "1 drive  50/50 rw  bs=4m qd=32" --name=m --filename=/dev/$one --rw=rw --rwmixread=50 --bs=4m --iodepth=32
run "1 drive  strided read 1m of every 8m qd=32" --name=s --filename=/dev/$one --rw=read:7m --bs=1m --iodepth=32
run "1 drive  strided read 4m of every 32m qd=32" --name=s --filename=/dev/$one --rw=read:28m --bs=4m --iodepth=32
run "1 drive  random read bs=4m qd=32" --name=x --filename=/dev/$one --rw=randread --bs=4m --iodepth=32
run "all drives seq read  bs=4m qd=32 each" --rw=read --bs=4m --iodepth=32 $(files)
run "all drives seq write bs=4m qd=32 each" --rw=write --bs=4m --iodepth=32 $(files)
run "all drives 50/50 rw  bs=4m qd=32 each" --rw=rw --rwmixread=50 --bs=4m --iodepth=32 $(files)
# sustained write: does the drive slow down after the first tens of GB?
for i in 1 2 3 4; do run "1 drive  sustained write 60s block $i" --name=w --filename=/dev/$one --rw=write --bs=4m --iodepth=32 --offset=$(( (i-1) * 400 ))g --runtime=60; done
echo DONE | tee -a "$out"
