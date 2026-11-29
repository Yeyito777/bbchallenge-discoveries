#!/usr/bin/env python3
"""S3 throughput through ckpt_store.py's own code path (presigned URLs, sha256 while streaming, file reads with
page-cache drop), per stream and in aggregate, with the CPU it costs.

  s3bench.py URLS.json DIR0,DIR1,... [threads|procs] [STREAMS ...]    objects obj/000000.. (4 GiB, env S3B_MB)

Writes the test files (spread over the drives) if missing. For each N: PUT N objects at once, then GET them at once
to /dev/null (network + TLS + sha256), and for the largest N also GET into the files (a restore). With more streams
than presigned objects, streams share objects (S3 keeps the last write; the bytes moved are the same).
threads: one process (ckpt_store before 2026-11-09 evening); procs: one process per stream (ckpt_store now).
"""
import concurrent.futures as cf, hashlib, multiprocessing as mp, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ckpt_store as cs

G = int(float(os.environ.get("S3B_MB", 4096)) * (1 << 20))
ST = None; PATHS = []; NOBJ = 1


def make(paths):
    blk = os.urandom(min(64 << 20, G))
    for p in paths:
        if os.path.exists(p) and os.path.getsize(p) == G:
            continue
        with open(p, "wb") as f:
            for i in range(G // len(blk)):
                f.write(i.to_bytes(8, "little") + blk[8:])
            f.flush(); os.fsync(f.fileno())
        fd = os.open(p, os.O_RDONLY); os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED); os.close(fd)


def put(i):
    t = time.time(); sha, n = ST.put_stream("obj/%06d" % (i % NOBJ), cs.file_blocks(PATHS[i % len(PATHS)], 0, G), G); assert n == G
    return time.time() - t


def get_null(i):
    t = time.time(); h = hashlib.sha256(); n = 0
    for b in ST.get_stream("obj/%06d" % (i % NOBJ)):
        h.update(b); n += len(b)
    assert n == G
    return time.time() - t


def get_file(i):
    t = time.time(); h = hashlib.sha256(); n = 0
    fd = os.open(PATHS[i % len(PATHS)] + ".r%d" % i, os.O_WRONLY | os.O_CREAT, 0o600)
    for b in ST.get_stream("obj/%06d" % (i % NOBJ)):
        h.update(b); os.pwrite(fd, b, n); n += len(b)
    os.fdatasync(fd); os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED); os.close(fd)
    assert n == G
    return time.time() - t


def run(n, fn, procs):
    c0 = os.times(); t0 = time.time()
    ex = cf.ProcessPoolExecutor(n, mp_context=mp.get_context("fork")) if procs else cf.ThreadPoolExecutor(n)
    with ex:
        per = list(ex.map(fn, range(n)))
    dt = time.time() - t0; c1 = os.times()
    cpu = sum(c1[k] - c0[k] for k in range(4))
    rates = sorted(G / 1e9 / t for t in per)
    return dt, n * G / 1e9 / dt, rates, cpu / dt


def main():
    global ST, PATHS, NOBJ
    ST = cs.Store("urls:" + sys.argv[1], "bench")
    NOBJ = sum(1 for k in ST.urls if k.startswith("obj/"))
    dirs = sys.argv[2].split(",")
    procs = sys.argv[3] == "procs"
    Ns = [int(a) for a in sys.argv[4:]] or [1, 4, 16, 32]
    PATHS = [os.path.join(dirs[i % len(dirs)], "s3b%03d" % i) for i in range(min(max(Ns), NOBJ))]
    t0 = time.time(); make(PATHS); print("test files ready (%d x %.0f MiB) in %.0f s; %s" % (len(PATHS), G / 2**20, time.time() - t0, sys.argv[3]), flush=True)
    for n in Ns:
        for what, fn in (("PUT", put), ("GET->null", get_null)) + ((("GET->drives", get_file),) if n == max(Ns) else ()):
            dt, agg, r, cores = run(n, fn, procs)
            print("N=%3d %-11s aggregate %6.2f GB/s in %6.1f s; per stream min/median/max %.3f/%.3f/%.3f GB/s; %.1f cores busy"
                  % (n, what, agg, dt, r[0], r[len(r) // 2], r[-1], cores), flush=True)
    for d in dirs:
        for f in os.listdir(d):
            if ".r" in f and f.startswith("s3b"):
                os.unlink(os.path.join(d, f))


if __name__ == "__main__":
    main()
