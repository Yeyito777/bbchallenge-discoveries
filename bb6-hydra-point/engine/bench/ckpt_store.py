#!/usr/bin/env python3
"""Copy the engine's checkpoint off the box as independent objects of at most 4 GiB, and restore it.

  ckpt_store.py push  STORE RUN DIR0,DIR1,...  [--every SECONDS] [--pool N] [--workers W]   (--every 0: rounds back to back;
                                                                              no --every: one round)
  ckpt_store.py pull  STORE RUN DIR0,DIR1,...  [--workers W]

STORE is one of
  dir:/path            objects are files under /path/RUN/ (testing)
  s3://bucket/prefix   aws CLI with whatever credentials the box has
  urls:/path/urls.json presigned URLs made elsewhere: {"obj/000000": {"put": URL, "get": URL}, ..., "manifest-A": ...}
                       (aws/presign_ckpt.py). The file is re-read whenever its mtime changes, so it can be replaced
                       with freshly signed URLs (the 7-day limit) while push runs.

Objects are a fixed pool obj/000000 .. obj/<pool-1> plus two manifest slots, manifest-A and manifest-B, so a set of
presigned URLs made in advance is enough (PUT URLs can overwrite). One round:
  1. snapshot: copy the engine manifest, hard-link every file it lists into .snap/ on each drive (files are
     write-once, so a link keeps the bytes after the engine deletes the original); retry if a file vanished first;
  2. every (file, drive) piece not already stored is split into <= 4 GiB chunks, each put into a pool object that
     the last committed manifest does not use, with its sha256 computed while streaming; W chunks at a time;
  3. once every chunk is in, the new manifest (engine manifest text + every chunk: object, file, drive, offset,
     length, sha256) goes into the slot that does not hold the last committed one. A crash at any point leaves the
     previous manifest and all its objects intact. Restore takes the slot with the higher sequence number, fetches
     the chunks W at a time, checks every sha256 and writes the files and the engine manifest back, ready for
     `hydra -r`.
The pool must hold the last committed checkpoint and the new one at once: at the target about 2 x (35.4 TB / 4 GiB
+ pieces) ~ 18,000 objects; presign 20,000.
"""
import concurrent.futures as cf, hashlib, multiprocessing as mp, http.client, json, os, shutil, subprocess, sys, threading, time
import urllib.parse, urllib.request

CHUNK = 4 << 30
BUF = 16 << 20
RETRIES = 4


def s3path(key):
    """pool objects spread over 16 key prefixes: one prefix tops out near 3.5-4.4 GB/s of PUTs (LOG, 2026-11-09);
    aws/presign_ckpt.py signs the same paths"""
    if key.startswith("obj/"):
        i = int(key[4:]); return "obj/%x/%06d" % (i % 16, i)
    return key


class Store:
    def __init__(self, spec, run):
        self.spec, self.run = spec, run
        self.lock = threading.Lock()
        if spec.startswith("dir:"):
            self.kind, self.root = "dir", os.path.join(spec[4:], run)
            os.makedirs(self.root, exist_ok=True)
        elif spec.startswith("s3://"):
            self.kind, self.root = "s3", spec.rstrip("/") + "/" + run
        elif spec.startswith("urls:"):
            self.kind, self.path, self.mtime, self.urls = "urls", spec[5:], None, {}
            self.url("manifest-A", "get")
        else:
            sys.exit("unknown store " + spec)

    def url(self, key, method):
        """presigned URL, re-reading the URL file when it has been replaced"""
        with self.lock:
            m = os.stat(self.path).st_mtime_ns
            if m != self.mtime:
                was = self.mtime; self.urls = json.load(open(self.path)); self.mtime = m
                if was is not None:
                    print(time.strftime("%H:%M:%S"), "url file loaded (%d keys)" % len(self.urls), flush=True)
            if key not in self.urls:
                raise IOError("no presigned URL for " + key)
            return self.urls[key][method]

    def put_stream(self, key, chunks, length):
        """upload an iterable of byte blocks to key; returns (sha256 hex, length)"""
        h = hashlib.sha256(); n = 0
        if self.kind == "urls":                  # presigned PUT: S3 needs Content-Length, no chunked encoding
            u = urllib.parse.urlsplit(self.url(key, "put"))
            def body():
                nonlocal n
                for b in chunks:
                    h.update(b); n += len(b); yield b
            c = http.client.HTTPSConnection(u.netloc, timeout=600)
            try:
                c.request("PUT", u.path + "?" + u.query, body=body(), headers={"Content-Length": str(length)}, encode_chunked=False)
                r = c.getresponse(); r.read()
            finally:
                c.close()
            if r.status != 200:
                raise IOError("upload failed: %s HTTP %d" % (key, r.status))
            return h.hexdigest(), n
        if self.kind == "dir":
            p = os.path.join(self.root, key); os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p + ".part", "wb") as f:
                for b in chunks:
                    h.update(b); n += len(b); f.write(b)
                f.flush(); os.fsync(f.fileno())
            os.replace(p + ".part", p)
            return h.hexdigest(), n
        cmd = ["aws", "s3", "cp", "--quiet", "--expected-size", str(length), "-", self.root + "/" + s3path(key)]
        pr = subprocess.Popen(cmd, stdin=subprocess.PIPE)
        for b in chunks:
            h.update(b); n += len(b); pr.stdin.write(b)
        pr.stdin.close()
        if pr.wait():
            raise IOError("upload failed: " + key)
        return h.hexdigest(), n

    def get_stream(self, key):
        if self.kind == "dir":
            p = os.path.join(self.root, key)
            if not os.path.exists(p):
                return None
            f = open(p, "rb")
        elif self.kind == "urls":
            try:
                f = urllib.request.urlopen(self.url(key, "get"), timeout=600)
            except Exception:
                return None
        else:
            pr = subprocess.Popen(["aws", "s3", "cp", "--quiet", self.root + "/" + s3path(key), "-"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            f = pr.stdout
        def gen():
            try:
                while True:
                    b = f.read(BUF)
                    if not b:
                        break
                    yield b
            finally:
                f.close()
        return gen()

    def get_bytes(self, key):
        g = self.get_stream(key)
        return None if g is None else b"".join(g)


def file_blocks(path, off, length):
    """read [off, off+length) in BUF blocks, dropping each from the page cache once read"""
    fd = os.open(path, os.O_RDONLY)
    try:
        while length:
            b = os.pread(fd, min(BUF, length), off)
            if not b:
                raise IOError("short read " + path)
            os.posix_fadvise(fd, off, len(b), os.POSIX_FADV_DONTNEED)
            off += len(b); length -= len(b); yield b
    finally:
        os.close(fd)


def retry(what, f):
    for a in range(RETRIES):
        try:
            return f()
        except Exception as e:                    # S3 500/503, reset connections: back off and redo the whole chunk
            if a == RETRIES - 1:
                raise IOError("%s: %s" % (what, e))
            time.sleep(2 ** a)


_ST = None                                       # per worker process: its own Store (own GIL, own TLS)


def _init(spec, run):
    global _ST
    _ST = Store(spec, run)


def _up(c):
    sha, n = retry(c["obj"], lambda: _ST.put_stream(c["obj"], file_blocks(c["path"], c["offset"], c["length"]), c["length"]))
    if n != c["length"]:
        raise IOError("short upload " + c["obj"])
    return sha


def _get(c, dirs):
    def once():
        p = os.path.join(dirs[c["drive"]], c["file"])
        h = hashlib.sha256(); n = 0; off = c["offset"]
        g = _ST.get_stream(c["obj"])
        if g is None:
            raise IOError("missing object " + c["obj"])
        fd = os.open(p, os.O_WRONLY)
        try:
            for b in g:
                h.update(b); os.pwrite(fd, b, off + n); n += len(b)
            os.fdatasync(fd); os.posix_fadvise(fd, c["offset"], n, os.POSIX_FADV_DONTNEED)
        finally:
            os.close(fd)
        if n != c["length"] or h.hexdigest() != c["sha256"]:
            raise IOError("chunk %s of %s: sha256 or length mismatch" % (c["obj"], c["file"]))
        return n
    return retry(c["obj"], once)


def _zero(obj):
    retry(obj, lambda: _ST.put_stream(obj, [], 0))


def pool_of(st, workers):
    """W worker processes: one Python thread pool tops out near 1.5 GB/s of GETs (TLS reads hold the GIL)"""
    return cf.ProcessPoolExecutor(workers, mp_context=mp.get_context("fork"), initializer=_init, initargs=(st.spec, st.run))


def load_slots(st):
    best = None
    for slot in ("manifest-A", "manifest-B"):
        b = st.get_bytes(slot)
        if not b:
            continue
        try:
            m = json.loads(b)
        except ValueError:
            continue
        if best is None or m["seq"] > best["seq"]:
            best = m; best["slot"] = slot
    return best


def push(st, dirs, every, pool, workers):
    ex = pool_of(st, workers)                     # one set of worker processes for the whole run
    last = load_slots(st)
    seq = last["seq"] if last else 0
    seen = {}                                     # (file, drive) -> inode uploaded by this process
    while True:
        for d in dirs:
            shutil.rmtree(os.path.join(d, ".snap"), ignore_errors=True); os.makedirs(os.path.join(d, ".snap"))
        try:
            text = open(os.path.join(dirs[0], "manifest")).read()
        except FileNotFoundError:                 # not written yet, or the run is over (the engine removes it)
            if every < 0:
                sys.exit("no engine manifest in " + dirs[0])
            time.sleep(5); continue
        if not text.rstrip().endswith("END"):
            time.sleep(1); continue
        if last and text == last["engine_manifest"]:   # nothing new since the last commit
            if every < 0:
                return
            time.sleep(max(every, 1)); continue
        files = [l.split()[2] for l in text.splitlines() if l.startswith("E ")]
        prev = {}
        for c in (last["chunks"] if last else []):
            prev.setdefault((c["file"], c["drive"]), []).append(c)
        used = {c["obj"] for c in (last["chunks"] if last else [])}
        free = [k for k in ("obj/%06d" % i for i in range(pool)) if k not in used]
        # snapshot: a piece already stored (same name and size, and not replaced under this process's eyes: a
        # recomputed entry after `-drop` has a new inode) is reused, even if the engine has deleted it since; every
        # other piece is hard-linked into .snap/ (files are write-once, so the link keeps its bytes) and unlinked as
        # soon as it is uploaded, so the links hold at most the not-yet-uploaded part of the round on the drives.
        chunks, todo, left, ok = [], [], {}, True
        for f in files:
            for i, d in enumerate(dirs):
                try:
                    s = os.stat(os.path.join(d, f))
                except FileNotFoundError:
                    s = None
                old = prev.get((f, i))
                if old and (s is None or (old[0]["filesize"] == s.st_size and seen.get((f, i), s.st_ino) == s.st_ino)):
                    chunks += old; continue
                p = os.path.join(d, ".snap", f)
                try:
                    os.link(os.path.join(d, f), p); s = os.stat(p)
                except (FileNotFoundError, FileExistsError):
                    ok = False; break
                size = s.st_size; left[p] = 0
                for off in range(0, max(size, 1), CHUNK):
                    todo.append(dict(obj=None, file=f, drive=i, offset=off, length=min(CHUNK, size - off),
                                     filesize=size, ino=s.st_ino, path=p)); left[p] += 1
            if not ok:
                break
        if not ok:
            print(time.strftime("%H:%M:%S"), "snapshot raced the engine; retrying", flush=True)
            time.sleep(1); continue
        t0 = time.time()
        try:
            if len(todo) > len(free):
                raise IOError("object pool exhausted: %d chunks to store, %d free objects (raise --pool and presign more)" % (len(todo), len(free)))
            for c in todo:
                c["obj"] = free.pop(0)
            fut = {ex.submit(_up, {k: c[k] for k in ("obj", "path", "offset", "length")}): c for c in todo}
            for f in cf.as_completed(fut):
                c = fut[f]
                try:
                    c["sha256"] = f.result()
                except Exception:
                    for g in fut:
                        g.cancel()
                    cf.wait(fut)                   # uploads still running must end before their objects are reused
                    raise
                left[c["path"]] -= 1
                if not left[c["path"]]:
                    os.unlink(c["path"])           # uploaded: the link no longer holds the bytes on the drive
            newbytes = 0
            for c in todo:
                seen[(c["file"], c["drive"])] = c.pop("ino"); c.pop("path"); newbytes += c["length"]
            chunks += todo
            seq += 1
            m = dict(seq=seq, time=time.time(), engine_manifest=text, chunks=chunks)
            slot = "manifest-B" if last and last.get("slot") == "manifest-A" else "manifest-A"
            body = json.dumps(m).encode()
            retry(slot, lambda: st.put_stream(slot, [body], len(body)))
            # objects only the superseded checkpoint used are emptied (0-byte PUT: presigned URLs cannot delete), so
            # the store holds about one live set rather than its high-water mark for the rest of the run
            stale = sorted(used - {c["obj"] for c in chunks})
            if stale:
                list(ex.map(_zero, stale))
            m["slot"] = slot; last = m
            chain = [l for l in text.splitlines() if l.startswith("CHAIN")]
            dt = time.time() - t0
            print(time.strftime("%H:%M:%S"), "%.1f" % time.time(), "stored checkpoint seq %d (%s), %d files, %d objects, %.2f GB new in %.1f s (%.2f GB/s)"
                  % (seq, chain[0] if chain else "", len(files), len(chunks), newbytes / 1e9, dt, newbytes / 1e9 / max(dt, 1e-9)), flush=True)
        except IOError as e:
            print(time.strftime("%H:%M:%S"), "round failed:", e, flush=True)
        except cf.process.BrokenProcessPool:
            print(time.strftime("%H:%M:%S"), "round failed: a worker died; new workers", flush=True)
            ex = pool_of(st, workers)
        if every < 0:
            return
        time.sleep(every)


def pull(st, dirs, workers):
    m = load_slots(st)
    if not m:
        sys.exit("no checkpoint in the store")
    t0 = time.time()
    sizes = {}
    for c in m["chunks"]:
        sizes[(c["drive"], c["file"])] = c["filesize"]
    for (i, f), size in sizes.items():               # create every file at its full size first
        fd = os.open(os.path.join(dirs[i], f), os.O_WRONLY | os.O_CREAT, 0o600); os.ftruncate(fd, size); os.close(fd)
    with pool_of(st, workers) as ex:
        n = sum(ex.map(_get, m["chunks"], [dirs] * len(m["chunks"])))
    with open(os.path.join(dirs[0], "manifest.tmp"), "w") as f:
        f.write(m["engine_manifest"]); f.flush(); os.fsync(f.fileno())
    os.replace(os.path.join(dirs[0], "manifest.tmp"), os.path.join(dirs[0], "manifest"))
    dt = time.time() - t0
    print("restored checkpoint seq %d (%s): %d chunks, %.2f GB in %.1f s (%.2f GB/s), all sha256 ok"
          % (m["seq"], m["slot"], len(m["chunks"]), n / 1e9, dt, n / 1e9 / max(dt, 1e-9)))


if __name__ == "__main__":
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    op, spec, run, dirs = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4].split(",")
    opt = lambda k, d: type(d)(sys.argv[sys.argv.index(k) + 1]) if k in sys.argv else d
    every, pool, workers = opt("--every", -1.0), opt("--pool", 20000), opt("--workers", 16)
    st = Store(spec, run)
    push(st, dirs, every, pool, workers) if op == "push" else pull(st, dirs, workers)
