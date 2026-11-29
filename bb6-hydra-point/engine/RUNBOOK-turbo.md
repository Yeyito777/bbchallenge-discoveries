# Runbook (Turbo): Certified Full Run — $H^m(10) \bmod 2$ for $m = 114{,}817{,}814{,}715{,}809$

Branch: `turbo` (branched from `cores`).
Includes both:
- **Primary Sub-1-Day Target (x86 AVX-512 IFMA)**: **1× `r7a.48xlarge` spot** (192 real physical AMD EPYC 9R14 Zen 4 cores @ 3.7 GHz sustained, no SMT, AVX-512 IFMA + VBMI2, 1.5 TB RAM, 40 Gbps EBS + `5 × 7 TB` EBS `gp3` @ 1000 MB/s each = 35 TB / 5.0 GB/s, `eu-north-1`, `~$1.55/hr` spot + `~$86/day` EBS = **`~$120–125` total**).
- **Zero-EBS Fallback (ARM64 Graviton4)**: **1× `i8ge.48xlarge` spot** (192 Graviton4 cores, 1.5 TB RAM, 16 × 7.5 TB local NVMe = 110 TB XFS, `eu-north-1`, `~$2.39/hr` spot = **`~$80–86` total**).

---

## Verified Performance & Safety Basis (`[M]` on Real Silicon)

### 1. AMD EPYC 9R14 Zen 4 (`c7a.48xlarge` / `r7a.48xlarge`, 192 Physical Cores, AVX-512 IFMA)
- **Zero-spill AVX-512 IFMA52 pipeline (`fftp/pipe_ifma.h`)**:
  - Bit-exact `leaf16/20/24/32_ifma52` (20,000/20,000 `OK`, 0 stack spills): `c=16: 0.249 ns/step (0.331 d)`, `c=32: 0.356 ns/step (0.473 d)`.
  - Disjoint-phase zero-spill `ifma_pmul_split` (1.29–1.56× faster than GMP `mpn_mul`).
  - Full unfolded `K=512` pipeline with `wait2()` parallel cacheline prefetch (`c=32, S=26, early=1`): **`0.5266 ns/step` (`0.700 days`)** `[M]`.
- **Certified `-Z 8` (`certificate: OK`) full-engine runs on 192-core Zen 4 `[M]`**:
  - **`2^34` (`17.18B` steps, `-PK 512 -PC 32 -PE 0`, `-PN 8 -PNL 65536`, `-Z 8` `OK`)**: **`12.53 s` steady-state = `0.729 ns/step` (`0.969 days` / 23.2 h)** using only 69.2/192 cores.
  - **`2^36` (`68.72B` steps, `-PK 512 -PC 32 -PE 1`, `sm_bottom` NTA prefetch, `-PN 8 -PNL 65536`, `-Z 8` `OK`)**:
    - `stage 0`: `39.2 s` (`0.570 ns/step` = `0.758 d`), `bottom sums`: `5.19 s`, `posting`: `1.92 s`, `exit sums`: `2.65 s` -> **`48.96 s` non-wait steady-state = `0.712 ns/step` (`0.947 days` / 22.7 h)**!
    - With `-s 262144 -TH 135000 -T 8`, `K=65536` and `K=131072` team waits dropped from `4.93 s + 1.36 s` to **`0.097 s + 0.207 s`**.
  - **`2^32` real `O_DIRECT` disk + `OOC_PBP=1` + `-C` + `-Z 8` (5 disk depths)**: **`certificate: OK`** (`4,294,967,296` steps, 6 segments, `chain waited 0 times`, `19 online-CRT products`, `0.001 s` product waits).
  - **`2^37` (`137.44B` steps) full-stack 8-disk-depth + `OOC_PBP=1` + `-C` + `-Z 8` (unthrottled `/dev/shm`)**:
    - **`certificate: OK`** (`137,438,953,472` steps, 9 segments, `67,108,864` leaves, `chain waited 0 times`, peak RSS `26.1 GB`).
    - Exercised both `OOC_PBP` paths (`5 bhats, 217 online-CRT, 16 streaming-Cl`, `1595.3 GB` I/O, `disk adds 0.0 s`).
    - RAM-chain total across 256 roots: `108.06 s` (`0.786 ns/step`; `stage 0` `83.3 s`, `bottom sums` `11.32 s`, `waits` `5.03 s`, `posting` `4.04 s`, `exit sums` `4.37 s`).
- **Full Hydra Point `-plan` verified on Zen 4 `[M]`**:
  - `-M 240000000 -XB 350` (`OOC_PBP=1`): `largest transform store 25.985 TB; 0 shapes outside the limits; product buffers 342.5 GB`.
  - `-M 2000000000 -O 20 -XB 350` (`OOC_PBP=1`): `largest transform store 28.78 TB; 0 shapes outside the limits; product buffers 349.4 GB`.
- **Full-run projection on `r7a.48xlarge` + `5 × 7 TB gp3` `[E]`**: **`~0.95–1.00 days` (`~22.8–24.0 h`)**, **`~$120–125` total** (`~$36` spot + `~$86` EBS).

### 2. Why `i7i.48xlarge` (Intel Emerald Rapids) Was Rejected (`[M]`)
- Only **96 physical cores** (192 vCPUs with SMT); `2^36` requires `~5,488` core-s -> hard `~57 s` (`0.83 ns/step = 1.11 d`) physical-core floor; best measured `2^36` certified steady-state was `84.2 s` (`1.22 ns/step` = `1.63 d`). Zen 4's 192 real physical cores eliminate both SMT contention and Intel AVX-512 downclocking.

### 3. ARM64 Graviton4 Fallback (`i8ge.48xlarge`, 192 Cores, 110 TB Local NVMe)
- **Full-stack certified `2^39` rehearsal** (8 disk depths, 16× NVMe `O_DIRECT`, `OOC_PBP=1`, `-DC 64`, `-Z 3`, `-C`, `-PBP 2000000`):
  - **Wall time**: `614.72 s` = **`1.118 ns/step`** `[M]`, peak RSS `52.5 GB`, **`certificate: OK`** (all 9 segments, `chain waited 0 times`).
- **Full-run projection `[E]`**: **`~1.40–1.50 days` (`~34–36 h`)**, **`~$80–86` spot**.

---

## Primary Recipe: Sub-1-Day Certified Run on `r7a.48xlarge` (Zen 4 + `5 × 7 TB gp3`)

### 1. Launch, Attach 5× 7 TB EBS `gp3` Volumes, and Build

From the outer repo's `aws/`:

```bash
BOX=run SAFETY_HOURS=48 BOX_ARCH=amd64 BOX_TYPES="r7a.48xlarge" BOX_MAX_PRICE=2.50 BOX_DISK_GB=60 \
  BOX_BOOT=bootstrap-hydra.sh ./box.sh up
export BBBOX=run
```

Attach `5 × 7000 GB` EBS `gp3` volumes (`1000 MB/s`, `16000 IOPS` each -> `35 TB` / `5.0 GB/s` = full 40 Gbps EBS pipe) in the instance's AZ, tagged `purpose=bbch-run` with `DeleteOnTermination=true` on the instance mapping (or delete explicitly during teardown), and format/mount them as `/mnt/d0` .. `/mnt/d4` (XFS):

```bash
IID=$(cat state-run/id)
AZ=$(aws --region eu-north-1 ec2 describe-instances --instance-ids "$IID" \
  --query 'Reservations[0].Instances[0].Placement.AvailabilityZone' --output text)
DEVS=(/dev/sdf /dev/sdg /dev/sdh /dev/sdi /dev/sdj)
for i in 0 1 2 3 4; do
  VID=$(aws --region eu-north-1 ec2 create-volume --availability-zone "$AZ" \
    --volume-type gp3 --size 7000 --iops 16000 --throughput 1000 \
    --tag-specifications 'ResourceType=volume,Tags=[{Key=purpose,Value=bbch-run}]' \
    --query VolumeId --output text)
  aws --region eu-north-1 ec2 wait volume-available --volume-ids "$VID"
  aws --region eu-north-1 ec2 attach-volume --volume-id "$VID" --instance-id "$IID" --device "${DEVS[$i]}" >/dev/null
  aws --region eu-north-1 ec2 wait volume-in-use --volume-ids "$VID"
  aws --region eu-north-1 ec2 modify-instance-attribute --instance-id "$IID" \
    --block-device-mappings "[{\"DeviceName\":\"${DEVS[$i]}\",\"Ebs\":{\"DeleteOnTermination\":true}}]"
done
./bbbox 'i=0; for d in $(lsblk -dnpo NAME,SIZE | awk "\$2==\"6.8T\" || \$2==\"7T\"{print \$1}"); do
  sudo mkfs.xfs -f "$d" && sudo mkdir -p /mnt/d$i && sudo mount -o noatime "$d" /mnt/d$i && sudo chown ubuntu:ubuntu /mnt/d$i
  i=$((i+1))
done; df -h --total /mnt/d* | tail -n 2'
```

Sync and build (compiles `fftp/pipe_ifma.h` automatically via `-march=native` on Zen 4):

```bash
./bbsync ../release/part1/repo/bb6-hydra-point/research/engine/deps/src/flint.tar.gz box:flint.tar.gz
./bbbox 'until [ -e ~/.bootstrap-done ]; do sleep 10; done; echo BOOTSTRAP_DONE'
./bbsync -az --exclude deps --exclude bin --exclude .git --exclude results \
  ../release/part1/repo/bb6-hydra-point/research/engine-turbo/ box:engine/
./bbbox 'mkdir -p breakthrough/cert'
./bbsync ../release/part1/repo/bb6-hydra-point/research/breakthrough/cert/cert.[ch] box:breakthrough/cert/
./bbbox 'USE_FFTW=0 bash engine/bench/devbox.sh'
```

Verify THP, AVX-512 IFMA, drives, and sanity tests (`0 failures` required):

```bash
./bbbox 'grep -q "\[always\]" /sys/kernel/mm/transparent_hugepage/enabled && \
  objdump -d engine/bin/pipe.o | grep -q vpmadd52luq && echo "IFMA_VERIFIED=OK" && \
  df -h --total /mnt/d* | tail -n 2'
./bbbox 'cd engine && \
  CH="-PK 512 -PC 32 -PE 1 -k 512 -TL 512 -TF 2 8 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PN 8 200000000 -PNL 65536 -PBP 2000000" && \
  PIPE="$CH" ./test.sh 3333333 | tail -n 2 && \
  DISKS=/mnt/d0,/mnt/d1 OOC_PBP=1 OOC_PBP_GB=10 ./test_disk.sh 1000037 | tail -n 2'
```

### 2. Pre-Flight `-plan` Check

Must end with **`0 shapes outside the limits`**:

```bash
./bbbox 'cd engine && D=$(ls -d /mnt/d* | sort -V | paste -sd,) && \
  CH="-s 262144 -TH 135000 -T 8 -m 120000 -PK 512 -PC 32 -PE 1 -k 512 -TL 512 -TF 2 8 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PN 8 200000000 -PNL 65536 -w 8 -WD 200000:8 -PBP 2000000" && \
  OOC_PBP=1 OOC_PBP_GB=250 bin/hydra -n 114817814715809 -b 1 -t 192 -D "$D" -M 2000000000 -C -Z 8 \
    -U 60 -H 12000 -HK 5 -O 20 -XB 350 -DC 44 $CH -plan 2>&1 | tail -n 5'
```

### 3. Start the Sub-1-Day Certified Full Run

```bash
./bbbox 'grep -q "\[always\]" /sys/kernel/mm/transparent_hugepage/enabled || { echo "THP NOT always"; exit 1; }; \
  cd engine && D=$(ls -d /mnt/d* | sort -V | paste -sd,) && \
  CH="-s 262144 -TH 135000 -T 8 -m 120000 -PK 512 -PC 32 -PE 1 -k 512 -TL 512 -TF 2 8 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PN 8 200000000 -PNL 65536 -w 8 -WD 200000:8 -PBP 2000000" && \
  tmux new -d -s run "OOC_PBP=1 OOC_PBP_GB=250 OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0 \
    bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 8 \
    -U 60 -H 12000 -HK 5 -O 20 -XB 350 -DC 44 $CH \
    -G ~/run.log -o ~/result.bin -v > ~/run.out 2> ~/run.err"'
```

### Core & Memory Allocation on 192-Core `r7a.48xlarge` (1.5 TB RAM)
- **Pipeline (`-PK 512 -PC 32 -PE 1`)**: 26 cores (`0..25`), AVX-512 IFMA52 zero-spill leaves + disjoint-phase `ifma_pmul_split` + `wait2()` parallel cacheline prefetch.
- **Pinned 8-core teams (`-s 262144 -TH 135000 -T 8 -SM 1 -SMF 1`)**: 9 depths (`512..131072`) × 8 cores = 72 cores, fused sums + NTA prefetch in `sm_bottom`.
- **Certificate checkers (`-Z 8`)**: 8 dedicated cores pinned to NUMA node 0 (same socket as stage 0; `chain waited 0 times`).
- **Disk subsystem (`-DC 44`)**: 44 dedicated cores for `OOC_PBP=1` (`OOC_PBP_GB=250`: Online-CRT on depths 8–9, Streaming `C_l` on depths 6–7) + tiled `ooc.c` fallback on depths 0–5.
- **RAM FLINT pool**: 42 free cores (`-PN 8 200000000 -PNL 65536 -w 8 -WD 200000:8`, 8-prime parallel cached transforms for `K >= 65536`, `-m 120000` = 120 GB cache, `-PBP 2000000` for uncached products).

---

## Fallback Recipe: `i8ge.48xlarge` (192-Core Graviton4, Local NVMe)

**Measured on the real m (2026-11-25), supersedes the flags below:** m is not a power of two, so its depths fall at
K = 224/208, 432/416, 848, ... instead of 256, 512, .... With `-k 256 -TL 256` the 2,097,152 depth-21 products
(K = 208/224) got no cached power transform and no team: the main thread waited on nearly every one and the chain ran
at 1.70 ns/step (54 h). Use `-k 192 -TL 192` (and no `-TK 4096 4`, no depth has K = 4096) and `-M 60000000`:
- in-RAM sweep at n = m >> 12: waits for products 22 s -> 2.2 s, same output;
- full run, first 47 subtrees: 1.23 ns/step after the power build (~39 h projected);
- `-M 2000000000` made 224e9-step RAM subtrees (1.9-2.4 ns/step, 660 GB RSS); `-M 240000000`-sized subtrees made the
  main thread wait 43 s per 112e9 steps on depth 3-4 RAM products. Keep `-M 60000000`.
- Running products at every disk depth with `OOC_PBP_GB=250`: set `OOC_PBP_TOTAL_GB=600` (their RAM is outside `-XB`).

Run script used: `CH="-PK 256 -PC 16 -k 192 -TL 192 -TF 2 6 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PBP 2000000"`,
`OOC_PBP=1 OOC_PBP_GB=250 OOC_PBP_TOTAL_GB=600 OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0`,
`bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 60000000 -C -Z 3 -U 60 -H 12000 -HK 5 -O 20 -XB 350 -DC 64 $CH`.

Original (power-of-two-tuned) recipe:

```bash
BOX=run SAFETY_HOURS=96 BOX_ARCH=arm64 BOX_TYPES="i8ge.48xlarge" BOX_MAX_PRICE=3.5 BOX_DISK_GB=60 \
  BOX_BOOT=bootstrap-hydra.sh ./box.sh up
# Same sync & build steps, then:
./bbbox 'cd engine && D=$(ls -d /mnt/d* | sort -V | paste -sd,) && \
  CH="-PK 256 -PC 16 -k 256 -TL 256 -TF 2 6 -PI 1000 -UW 1 -SM 1 -SMF 1 -TQ 1 -TC 1 -WS 1 -PBP 2000000" && \
  tmux new -d -s run "OOC_PBP=1 OOC_PBP_GB=250 OOC_IOQ=16 OOC_IOTH=128 OOC_POOL_GB=0 \
    bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 3 \
    -U 60 -H 12000 -HK 5 -O 20 -XB 350 -DC 64 $CH \
    -G ~/run.log -o ~/result.bin -v > ~/run.out 2> ~/run.err"'
```

---

## Monitor, Resume, and Collect

Monitor (read-only):
```bash
./bbbox 'engine/bench/progress.sh /mnt/d0/manifest ~/run.log; df -h --total /mnt/d* | tail -1; tail -5 ~/run.log; pgrep -x hydra'
```

Resume after crash/kill/reboot (run `bench/devbox.sh` first after a reboot):
- Re-run the exact section 3 command with **`-r`** added.

Collect the bit once `run.err` ends with **`certificate: OK (114817814715809 steps: ...)`**:
```bash
./bbsync box:result.bin box:run.log box:run.out box:run.err \
  ../release/part1/repo/bb6-hydra-point/research/engine-turbo/results/real-run/
python3 -c "import sys; b=int.from_bytes(open(sys.argv[1],'rb').read(),'little'); print('H^m(10) mod 2 =', b&1, 'mod 4 =', b&3)" \
  ../release/part1/repo/bb6-hydra-point/research/engine-turbo/results/real-run/result.bin
BOX=run ./box.sh down
```
