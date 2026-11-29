# How to check it

All commands run from this folder (`bb6-hydra-point/`). Sections 1 and 2 take under a minute on a laptop.

## 1. The theorems (Rocq 8.20.1, about 30 s)

```sh
research/proof/build.sh
```

The script:
- copies the busycoq subset already in this repository (`../bb6-holdout/rocq/bb6/busycoq`), `Certificate.v`,
  `Machine.v`, `HydraPoint.v` and `Run.v` into a temporary directory;
- compiles them there and prints `Print Assumptions` for the main theorems;
- deletes the directory afterwards, so nothing is written to the source folders.

Expected output: four lines `Closed under the global context`. They are for `hydra_point_halts`,
`hydra_point_halts_str`, `right_edge` and `hydra_point_from_run`. `Certificate.v`'s own assumption checks are printed
too but discarded; compile it alone with `coqc Certificate.v` to see them, all closed.

What to read:
- [`research/proof/rocq/Run.v`](research/proof/rocq/Run.v): the statement of `hydra_point_from_run`, and its
  hypotheses against PROOF.md section 4.
- `hydra_point_halts` in [`research/proof/rocq/HydraPoint.v`](research/proof/rocq/HydraPoint.v).
- `Definition tm` in [`research/proof/rocq/Machine.v`](research/proof/rocq/Machine.v), and `Machine.tm_def`, which
  checks that `tm` is the machine.

## 2. The run's evidence and the error bound (Python 3.8+, standard library, < 1 s)

```sh
python3 -I run/check_run.py
```

It checks:
- the result file and its checksums;
- that `H^33(10) = 6153400`;
- that the 16 segments tile `m − 33` steps;
- that the four certificate primes are prime;
- the first segment's identity modulo each prime, redone from the manifest record.

It then prints the probability bound of PROOF.md section 4, segment by segment. It must end with
`ALL CHECKS PASSED`.

## 3. The engine and checker test suites (Linux, about 20 min)

You need FLINT 3.4.0 and GMP. The engine's Makefile expects FLINT under `engine/deps/` (see
[`engine/README.md`](engine/README.md), "Build").

```sh
cd engine
make USE_FFTW=0 bin/hydra             # the engine (links ../research/breakthrough/cert/cert.c)
./test.sh 1000037                     # RAM mode, every configuration, bit for bit against ref/hydra_ref.c
./test_disk.sh 1000037                # forced out-of-core mode, full and truncated outputs
./test_cert.sh                        # the certificate: true runs, injected faults, kill and resume
cd ../research/breakthrough/cert && make test   # the checker alone, against bit-by-bit iteration
```

## 4. The whole computation (about 4 days and about $300 on AWS)

Script by script, from the repository's `bb6-hydra-point/`. These are the steps that produced the result:

1. **Launch and build.** Start one `i8ge.48xlarge` with [`infra/box.sh`](infra/box.sh). Set `BOX_TYPES=i8ge.48xlarge`,
   `BOX_ARCH=arm64`, `BOX_BOOT=bootstrap-hydra.sh` and `SAFETY_HOURS=120`. This allows for the run's length; ours
   stopped at 72 h. Copy `engine/`, `research/breakthrough/cert/` and the FLINT tarball to the box, then run
   `engine/bench/devbox.sh` there. It formats and mounts the 16 drives, sets transparent huge pages, and builds.
2. **Check before starting.** Run section 3's tests on the box, then the plan check:
   `run/run_hpa.sh` with `-plan` in place of the output options. It must end with `0 shapes outside the limits`.
3. **Run.** Start `run/run_hpa.sh` in tmux. Optionally run the off-box copy, [`infra/push_hpa.sh`](infra/push_hpa.sh),
   with URLs from [`infra/presign_ckpt.py`](infra/presign_ckpt.py). [`infra/hpa_monitor.sh`](infra/hpa_monitor.sh)
   is the monitor we used.
4. **If something stops it.**
   - A crash, a full disk or a reboot: `run/run_hpa.sh -r` resumes after re-verifying every checkpoint entry.
   - A lost machine: restore with [`infra/fastpull.py`](infra/fastpull.py) on a new one, then resume the same way.
5. **Finish.** At the end, `run.err` holds `certificate: OK (114817814715809 steps ...` and `result.bin` the low
   limb. `python3 -c "import sys; print(int.from_bytes(open('result.bin','rb').read(),'little') & 1)"` prints 1.

To get the bit without our engine, implement `halving` (PROOF.md, 3.2) with any big-integer FFT multiply, for
example y-cruncher's or GMP's at scale. The certificate identity and `check_run.py`'s bound apply to any program that
logs leaf inputs and keeps the segment ends whole.
