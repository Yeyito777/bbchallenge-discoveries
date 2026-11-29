#!/usr/bin/env bash
# box setup: THP, mount the instance-store drives at /mnt/d0.., build.
# Drives are formatted only when blank and are labelled hyd<i>, and /mnt/d<i> is always the drive labelled hyd<i>:
# after a reboot the drives hold the checkpoint (striped in drive order) and are just mounted again, whatever
# order the kernel lists them in.
echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled >/dev/null
devs=$(lsblk -dn -o NAME,MODEL | grep -i "instance storage" | awk '{print "/dev/"$1}')
used=" $(for d in $devs; do sudo blkid -o value -s LABEL $d; done | tr '\n' ' ') "
i=0; for d in $devs; do
  L=$(sudo blkid -o value -s LABEL $d)
  if [[ $L != hyd* ]]; then
    while [[ $used == *" hyd$i "* ]]; do i=$((i+1)); done
    L=hyd$i; used="$used$L "; sudo mkfs.xfs -f -q -L $L $d
  fi
  m=/mnt/d${L#hyd}; mountpoint -q $m || { sudo mkdir -p $m && sudo mount -o noatime $d $m && sudo chown $USER $m; }
done
cd ~/engine && ln -sfn ~/deps deps && make -s all 2>&1 | grep -E "error" ; ls /mnt
