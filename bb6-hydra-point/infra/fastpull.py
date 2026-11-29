#!/usr/bin/env python3
"""ckpt_store.py pull, resumable and spread over files: chunks are fetched round-robin across (file, drive) pieces
(file order puts every worker on one file's inode lock), and a chunk whose bytes on disk already match its sha256 is
kept. Download, sha256 check and manifest write are ckpt_store's own.  fastpull.py URLS.json RUN DIRS WORKERS"""
import hashlib, os, sys, time
sys.path.insert(0, os.path.expanduser("~/engine/bench"))
import ckpt_store as cs


def one(c, dirs):
    p = os.path.join(dirs[c["drive"]], c["file"])
    h = hashlib.sha256()
    for b in cs.file_blocks(p, c["offset"], c["length"]):
        h.update(b)
    if h.hexdigest() == c["sha256"]:
        return 0, c["length"]
    return cs._get(c, dirs), c["length"]


def main():
    urls, run, dirs, workers = sys.argv[1], sys.argv[2], sys.argv[3].split(","), int(sys.argv[4])
    st = cs.Store("urls:" + urls, run)
    m = cs.load_slots(st)
    t0 = time.time()
    sizes = {(c["drive"], c["file"]): c["filesize"] for c in m["chunks"]}
    for (i, f), size in sizes.items():
        fd = os.open(os.path.join(dirs[i], f), os.O_WRONLY | os.O_CREAT, 0o600); os.ftruncate(fd, size); os.close(fd)
    seen, rank = {}, []
    for c in m["chunks"]:
        k = (c["drive"], c["file"]); seen[k] = seen.get(k, 0) + 1
        rank.append((seen[k], hashlib.md5(("%d/%s" % k).encode()).hexdigest(), c))
    order = [c for _, _, c in sorted(rank, key=lambda r: r[:2])]
    total = sum(c["length"] for c in order)
    got = kept = n = 0
    last = time.time()
    with cs.pool_of(st, workers) as ex:
        futs = [ex.submit(one, c, dirs) for c in order]
        for fu in cs.cf.as_completed(futs):
            dl, length = fu.result()
            got += dl; kept += length - dl if dl == 0 else 0; n += 1
            if time.time() - last > 30 or n == len(futs):
                last = time.time()
                print("%d/%d chunks, %.2f TB downloaded, %.2f TB kept, of %.2f TB; %.1f GB/s" % (n, len(futs), got / 1e12, kept / 1e12, total / 1e12, got / 1e9 / (last - t0)), flush=True)
    with open(os.path.join(dirs[0], "manifest.tmp"), "w") as f:
        f.write(m["engine_manifest"]); f.flush(); os.fsync(f.fileno())
    os.replace(os.path.join(dirs[0], "manifest.tmp"), os.path.join(dirs[0], "manifest"))
    print("restored checkpoint seq %d (%s): %d chunks, %.2f TB in %.1f s, all sha256 ok" % (m["seq"], m["slot"], n, total / 1e12, time.time() - t0))


main()
