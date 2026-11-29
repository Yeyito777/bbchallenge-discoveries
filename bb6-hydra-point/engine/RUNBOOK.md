# Runbook: the real run, H^m(10) mod 2 for m = 114,817,814,715,809

One i8ge.48xlarge spot box (192 Graviton4 cores, 1.5 TB RAM, 16 x 7.5 TB NVMe), eu-north-1, about $2.39/h.
Expected about 3.3 days and $185–190 (README, "Updated estimate"). The disk plan is in `model/diskplan.py`,
with output in `results/diskplan.txt`.

## 1. Launch

From the outer repo's `aws/`:

```
BOX=run SAFETY_HOURS=120 BOX_ARCH=arm64 BOX_TYPES="i8ge.48xlarge" BOX_MAX_PRICE=3.5 BOX_DISK_GB=60 \
  BOX_BOOT=bootstrap-hydra.sh ./box.sh up
export BBBOX=run
./bbsync <engine>/deps/src/flint.tar.gz box:flint.tar.gz          # bootstrap waits for it, then builds FLINT
./bbbox 'until [ -e ~/.bootstrap-done ]; do sleep 10; done'
./bbsync -a --exclude deps --exclude bin --exclude .git --exclude results <engine>/ box:engine/
./bbbox 'mkdir -p breakthrough/cert' && ./bbsync <research>/breakthrough/cert/cert.[ch] box:breakthrough/cert/   # libcert, built into hydra
./bbbox 'bash engine/bench/devbox.sh && cd engine && ./test.sh 3333333 | tail -1 && DISKS=/mnt/d0,/mnt/d1 ./test_disk.sh 1000003 | tail -1'
```

- **`SAFETY_HOURS=120` is required.** The box powers itself off after SAFETY_HOURS, and the `run` default is 30 h.
- `devbox.sh` turns on THP and mounts the 16 drives at `/mnt/d0..d15`.
  - It formats a drive only if the drive is blank, and labels each one `hyd<i>`.
  - After a reboot, run it again: it just remounts each drive at its old slot, even when the kernel lists the
    drives in a different order (tested on an i8ge.6xlarge).
- Both tests must report 0 failures before the run starts.
- **Transparent huge pages must be `always`.** Ubuntu boots with `madvise`, and big FLINT products ran 2.5x slower
  under it (speed lead's measurement). `devbox.sh` sets `always`, but the setting does not survive a reboot, so the
  start command checks it and refuses to start otherwise.

## 2. Start

First the shape check alone, with the run's exact options plus `-plan`. It prints every disk product shape the run
will meet, checked against the multiply's limits and the free disk, and exits. It must end with `0 shapes outside the
limits`:

```
./bbbox 'cd engine && D=$(ls -d /mnt/d* | sort -V | paste -sd,) && \
  bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 3 -U 60 -H 12000 -HK 5 -plan 2>&1 | tail -3'
```

The same check also runs at every start and every resume. If it fails, the engine exits with code 2 before it starts anything. It prints `product buffers: ... GB ..., N threads each; RAM budget 608.0 GB`; on the run box (1.6 TB of RAM, budget 638 GB) with `-Z 3` it was 633 GB at 29 threads. A pre-flight of the largest shape on this box type passed: `-pretest`, LOG 2026-11-10.

Then the run:

```
./bbbox 'grep -q "\[always\]" /sys/kernel/mm/transparent_hugepage/enabled || { echo "THP IS NOT always: run bench/devbox.sh first"; exit 1; }; \
  cd engine && D=$(ls -d /mnt/d* | sort -V | paste -sd,) && tmux new -d -s run \
  "bin/hydra -n 114817814715809 -b 1 -t 192 -D $D -M 2000000000 -C -Z 3 -U 60 -H 12000 -HK 5 \
     -G ~/run.log -o ~/result.bin -v > ~/run.out 2> ~/run.err"'
```

| option | why |
|---|---|
| `-b 1` | Truncated run: only the low limb is computed. |
| `-M 2000000000` | Depths 0–9 go on disk (K at depth 9 is 3.50e9 limbs, at depth 10 1.75e9). Each depth-9 node's subtree runs in RAM. |
| `-C` | Checkpoints. The manifest on `/mnt/d0` is rewritten atomically after every finished disk-depth entry. |
| `-U 60` | At most 60 TB of multiply transform stores at once; products queue for it. With the certificate segments (`-Z`) and the RAM budget's 29 threads per product (~3 s per GB of output, estimated), the model puts the disk peak at 94 TB, under the 99 TB margin, with main-thread waits of at most ~0.1 h (`model/diskplan.py seg=1 store_tb=60 f_io=85`). -U 50 would mean waits of ~2 h. |
| `-Z 3` | The run certificate (below): every bottom call's input is logged to 3 checker threads on cpus of their own. They recompute it with their own code (`breakthrough/cert`). With `-b 1`, the right edge keeps one whole number per segment. |
| `-H 12000 -HK 5` | Cache the 3^K transforms of depths 5–9 (about 8.4 TB): the small, much-reused ones. Depths 2–4 would cost 39 TB. |
| `-XT KB` | The disk products' tile floor in RAM, KB (default 256; 64 gives 51 KB packed tiles, ~2 GB less per product thread at full size). It was `-TK` until PIPE's team option took `-TK K S`. |
| (default) `-XB`, `-O` | RAM budget for the products' buffers: 40% of RAM (638 GB on the run box), enforced by the engine. The startup check adds up one product per disk depth plus a power build, and lowers the threads per product (default: half the cores) until that fits. With `-Z 3` on the run box that is 29 threads per product (the check takes ~90 s): the largest shapes need 4.3 GB per thread, because smaller buffers would shrink their disk tiles below 256 KB, and 16 KB tiles ran at 0.6 GB/s. A product's speed follows its thread count, because each thread waits on its own I/O. |

The drive list must keep this order on every resume (`sort -V`: d0, d1, …, d15).

### The run certificate (`-Z`)

The bit is only accepted when the run ends with `certificate: OK`. That line comes from an end-to-end check by
code independent of the engine, of the identity proved in `breakthrough/rocq/Certificate.v` (REPORT section 1).
- The run is cut into 11 segments at N/2, 3N/4, 7N/8, ..., down to the last in-RAM piece. Each ends in a number
  the run keeps whole on the right edge (6.3, 4.6, 2.3, ... TB).
- Each segment is checked once it ends, from the byte residues of its input and output modulo 4 random 61-bit
  primes: `certificate segment <path>: OK` in run.log. The residue pass over the biggest one takes a few minutes.
- At the end the checker checks:
  - the links between the segments;
  - that the segments cover all N steps;
  - the result's low limb, rebuilt from the last segment and the right-edge high limbs (3^(64K) q).
- The primes and the sums of finished subtrees are kept in the manifest (lines `CERTP`, `S`, `G`, `Q`). Resume
  needs `-Z` again and reuses the primes.

What a failure means:
- `INTEGRITY FAILURE: certificate segment does not check (<path>)`, exit 3: a value in that segment is wrong,
  whatever the engine's own checks said. Resume with `-r -drop A<path>` to recompute the segment; for the last two
  (computed in RAM, never stored) plain `-r` recomputes them. If it fails again with the same path, suspect the code or the machine, not chance: stop
  and report.
- `certificate: FAILED: ...` at the end (exit 3): the segments are fine but their links, the step count or the
  result's low limbs disagree. Do not use the bit. Keep the manifest and the logs, and report.
- A random false accept needs all 4 primes to divide a nonzero difference: below 2e-16 (REPORT section 1).

## 3. Monitor (read-only)

```
./bbbox 'engine/bench/progress.sh /mnt/d0/manifest ~/run.log; df -h --total /mnt/d* | tail -1; tail -3 ~/run.err; pgrep -x hydra'
```

- `progress.sh` reports the share of the chain done, from the deepest finished node in the manifest.
  - Each depth-9 node is about 1/512 of the run, roughly 9 min.
  - Expect a steady ~1.3% an hour.
- `run.log` gets one `ckpt <n> entries <k> chain <hash>` line per checkpoint.
  - `chain` hashes the whole checkpoint history.
- Disk use should stay under about 80 TB of the 110 TB usable.
  - The model peaks at 72.8 TB at day 2.1.
  - It stays ≤ 99 TB, which keeps a 10% margin, even if the live numbers come out 30% above the model.
- Spot interruption warning, 2 minutes ahead:
  ```
  curl -s -H "X-aws-ec2-metadata-token: $(curl -s -X PUT -H 'X-aws-ec2-metadata-token-ttl-seconds: 60' http://169.254.169.254/latest/api/token)" \
    http://169.254.169.254/latest/meta-data/spot/instance-action
  ```
  A 404 means no warning.

## 4. Checkpoints and the off-box copy (owner's decision)

On-box checkpoints are always on (`-C`). They cover:
- crashes;
- disk-full errors;
- reboots;
- operator kills.

They do not survive the instance being terminated: a spot reclaim, a failed drive, or the safety stop.

Checkpoint size, from `results/diskplan.txt`:
- The live set peaks at 35.4 TB and averages 22.5 TB.
- About 378 TB is uploaded over the run, 1.34 GB/s on average, in bursts of up to a few TB.

### The off-box copy (`bench/ckpt_store.py`, presigned URLs, no credentials on the box)

Measured on an i8ge.12xlarge in eu-north-1 (`results/s3bench-*.txt`, `results/copytest-*.txt`, LOG 2026-11-09 night):
- one S3 stream moves 0.116 GB/s up and 0.10 GB/s down, so push and pull run many worker processes;
- one key prefix tops out at about 3.5–4.4 GB/s, so the pool is spread over 16 prefixes;
- 64 streams reach 7.4 GB/s up and 96 streams 7.9 GB/s, near that box's 75 Gbit/s NIC;
- 128 streams restore onto that box's drives at 5.75 GB/s.
- On the run box itself (i8ge.48xlarge, 2026-11-10, `results/restore-i8ge.48xlarge.txt`): push at 64 workers 5.4–5.55 GB/s; a 1.1 TB restore (256 objects) at 160 workers 11.8 GB/s, at **256 workers 19.7 GB/s**.

What that gives at full size (`model/diskplan.py`, the run box: 64 upload workers at 5.5 GB/s, restore 19.7 GB/s):

| | off-box copy | no off-box copy |
|---|---|---|
| stale by | 0.7 min on average, 28 min at worst (while a multi-TB entry uploads) | — |
| a reclaim costs | ~1.1 h on average, 1.9 h at worst: staleness, the RAM subtree in progress (≤ 9 min), relaunch (~30 min, estimate), restore (18 min average, 30 min worst), verify (15 min) | the run so far (1.6 days, ~$95, on average) |
| S3 cost | ~$60 (21–22.5 TB on average for 3.3 days at $0.022/GB-month, plus ~250K requests) | $0 |
| slows the run | not measurably: 2^35 forced-disk run 153.2–153.4 s with push alongside vs 153.2–153.3 s alone, on a 48-vCPU box with no spare cores; [E] < 1% at the target's 7x higher copy rate | — |

- Expected loss without a copy is about 0.2 h (~$0.5) at the Spot Advisor rate for this type (< 5% a month). The copy is
  insurance for the tail: it costs about a third of the run, and it caps a reclaim at about 1–2 h instead of up to the whole run.
- **Recommendation:** no copy, unless the owner wants the tail covered.
- A middle way: start the copy at day ~1.5, when a reclaim starts to cost more than ~$90. That gives about half the S3 cost.
  - The first round then uploads the whole live set, about 25 TB, which takes about 1 h.

If the copy is used:

```
# whale, outer repo: URLs for 12,000 pool objects (the model needs 9,344), valid 7 days
secrets run -a AWS_EXOCORTEX_ACCESS_KEY_ID -a AWS_EXOCORTEX_SECRET_ACCESS_KEY -- \
  python3 -I aws/presign_ckpt.py hydra-run1 12000 ~/.cache/hydra-run1-urls.json 168
cd aws && ./bbsync --chmod=F600 ~/.cache/hydra-run1-urls.json box:urls.json
# box, a minute or more after hydra started (bench/freecpus.sh reads its pinned threads)
./bbbox 'cd engine && tmux new -d -s copy "taskset -c \$(bench/freecpus.sh) python3 -I bench/ckpt_store.py push \
  urls:\$HOME/urls.json hydra-run1 \$(ls -d /mnt/d* | sort -V | paste -sd,) --every 0 --workers 64 --pool 12000 > ~/push.log 2>&1"'
./bbbox 'tail -2 ~/push.log; grep -c "round failed" ~/push.log'     # monitor: CHAIN <hash> <n> should trail run.log by minutes
```

- The URL file is a bearer permission. Never print it or log it, and delete it after the run.
- For a run past 7 days, sign again and copy the new file over `~/urls.json`. Push picks it up at the next request.
- Each round:
  - hard-links only the pieces it still has to upload, and unlinks each one once it is up, so the links never hold
    more than that round's uploads on the drives (the model says < 0.1 TB);
  - after its commit, empties (0-byte PUT) the objects only the superseded checkpoint used, so S3 holds about one live set.
- Restore on a new box (section 5), with nothing else running and more streams:
  `python3 -I bench/ckpt_store.py pull urls:$HOME/urls.json hydra-run1 $D --workers 256`.
  - It checks every chunk's sha256 and writes the engine manifest last.
  - Then start with `-r`, and restart push the same way: it continues from the last committed manifest without
    uploading the restored files again.
- After the run, delete the objects from whale: `aws s3 rm --recursive s3://bbch-hydra-ckpt-ACCOUNT/hydra-run1/`.

## 5. Failures and resume

| what happens | exit / sign | do |
|---|---|---|
| process crash, kill, OOM | process gone, drives intact | Same box: rerun the identical command with `-r` added. |
| reboot | drives unmounted, THP back to madvise | Run `bench/devbox.sh` (remounts, sets THP always), then the command with `-r`. |
| drive full | exit 4, `DISK FULL ...` in run.err; the checkpoint is intact | Lower `-U` (e.g. 30) and/or `-H`, then resume with `-r`. |
| drive I/O error / failed drive | exit 5, `DRIVE I/O ERROR ...` | The box is lost: use a new box, then the off-box copy (`ckpt_store.py pull`, then `-r`) or a restart. |
| corrupted entry | exit 3, `INTEGRITY FAILURE: checkpoint entry KEY ...` | Resume with `-r -drop KEY`: that entry's subtree is recomputed. |
| wrong product (residue check) | exit 3, `INTEGRITY FAILURE: <what> (<file>)` | Resume with `-r`, which redoes the product. If it repeats on the same file, suspect the drive. |
| spot reclaim / safety stop | box gone | New box (sections 1 and 4) with the same type and 16 drives, `pull`, then `-r`; with no copy, start over. |

How a resume works:
- `-r` takes the same options as the original run.
- It replays the recursion against the manifest.
- Before using anything, it checks every entry's residue mod the run's 61-bit prime. That means reading the live set once: about 15 min at 35 TB.
- `run.log` then shows `resume verified <n> entries ... 0 bad` and `resume from ckpt ...`.

Work lost in a crash:
- at most the depth-9 subtree in progress (~9 min of chain);
- the disk products in flight, which are redone inside their windows.

Tested on small runs:
- a corrupted entry gives exit 3; `-drop` then gives a bit-exact result;
- a full drive gives exit 4; resuming with more space gives a bit-exact result;
- SIGKILL then resume is bit-exact;
- the store push/pull round trip works;
- at scale with S3 [M i8ge.12xlarge, 2^35 steps]: killed at 60% while pushing, every drive wiped, pull, resume: output identical
  to the uninterrupted run and to a run with push alongside.

Not tested: a real drive I/O error (exit 5). Its handling is the same as a reclaim.

## 6. Collect the bit

When the run finishes:
- the engine deletes its checkpoint files;
- `run.log` ends with `done bits <b> low <hex> res <r> chain <hash>`;
- `run.out` holds `N=114817814715809 bits=... mod4=<v>`;
- `~/result.bin` holds the low limb, little-endian.

Copy all four back straight away, then take the box down:

```
./bbsync box:result.bin box:run.log box:run.out box:run.err <engine>/results/real-run/
python3 -c "import sys; print(int.from_bytes(open(sys.argv[1],'rb').read(),'little') & 1)" <engine>/results/real-run/result.bin
BOX=run ./box.sh down
```

- **The bit is `low & 1` = H^m(10) mod 2, and it counts only if run.err ends with `certificate: OK (114817814715809 steps: the first 33 by the checker, 114817814715776 certified, 11 segments, ...)`.**
- Odd means the machine halts (BRIEF.md).
- `mod4` is H^m(10) mod 4.
- How the bit is checked independently is the owner's decision. One way: a second run with a different `-Q` prime and a different `-M`.
