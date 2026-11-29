// ooc.c: out-of-core integer multiply Z = A * B, a four-step NTT over FLINT fft_small's primes.
//
// The coefficient vector (bits-bit pieces of the integers, residues mod np ~50-bit primes) is an R x C matrix,
// coefficient n = m + r*C (row r, column m). With sd_fft's point order (point i is e(bitrev(i)/2^depth), stored at
// slot trunc_index(i)), the length R*C transform factors as
//   pass 1  per column m: length-R transform over r (truncated to the R_out rows the product needs), then twist
//           slot s by zeta_s^m, zeta_s = e(bitrev_l1(i)/2^(l1+l2)), i = trunc_index(s)
//   pass 2  per row s: length-C transform; pointwise product with B's; inverse length-C transform
//   pass 3  per column: untwist, inverse length-R transform (truncated), CRT, add into Z
// Data between passes lives in a tile store: tile (g, j) = rows [gG, (g+1)G) x columns [jM, (j+1)M), np primes,
// so every disk access is one whole tile. The store and the integers are "objects": RAM, or files striped over
// several directories (one per drive) with pread/pwrite, optionally O_DIRECT. Pass 3 writes the main part of
// each run of M coefficients straight into Z and keeps the few limbs that spill into the next run ("overhang")
// in RAM; a final streaming pass adds them in.
//
// Built by including fftp/hp_mul.c for fft_small's static conversion and CRT kernels.
#define _GNU_SOURCE
#include "../fftp/hp_mul.c"
#include <fcntl.h>
#include <stdlib.h>
#include <sys/statvfs.h>          /* getenv, atoi: on arm64 nothing else brings them in, and an implicit getenv truncates the pointer */
#include <string.h>
#include <math.h>
#include <errno.h>
#include <stdatomic.h>
#include <omp.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "ooc.h"
#include "resid.h"

#include <sys/mman.h>
/* big per-thread work buffers: 2 MB pages (column blocks are walked with a page-sized stride) */
static void *bigbuf(size_t bytes)
{
    size_t sz = n_round_up(bytes, (size_t)2 << 20);
    void *p = aligned_alloc((size_t)2 << 20, sz);
    if (!p) { fprintf(stderr, "ooc: out of memory (%zu bytes)\n", bytes); exit(1); }
    madvise(p, sz, MADV_HUGEPAGE);
    return p;
}
static void *al4k(size_t b) { return flint_aligned_alloc(4096, n_round_up(b ? b : 1, 4096)); }   /* aligned_alloc wants a multiple of the alignment */
static double ooc_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* ---------------------------------------------------------------- objects */
struct ooc_obj {
    int kind;                    /* 0 RAM, 1 files, 2 hybrid: bytes [0, ramb) in RAM (mem), the rest in 'child' (files) */
    unsigned char *mem;
    int nf; int *fd; size_t stripe; int direct;
    size_t size;
    size_t base; int view, owns_mem;   /* views share fds/memory and add a byte offset */
    int bg;                      /* background I/O: pauses while the chain streams (ooc_throttle) */
    _Atomic size_t rd, wr;       /* bytes moved, for accounting (hybrid: the child counts the disk part) */
    size_t ramb; struct ooc_obj *child; int mapped;   /* hybrid; mapped: mem is an anonymous mapping of 'mapb' bytes */
    size_t mapb;
    int pool; unsigned long pkey;   /* pool: a temporary store from ooc_obj_files (its files may go back to the pool) */
};

/* preallocate each stripe file to its share, so parallel O_DIRECT writes never extend a file
   (XFS serialises extending direct writes per inode: 192 threads writing a new file ran at ~3 GB/s) */
static void prealloc(ooc_obj_t *o)
{
    if (o->kind != 1 || !o->size || getenv("OOC_NOPREALLOC")) return;
    size_t nst = (o->size + o->stripe - 1) / o->stripe, per = ((nst + o->nf - 1) / o->nf) * o->stripe;
    for (int i = 0; i < o->nf; i++)
    {
        int e = posix_fallocate(o->fd[i], 0, (off_t)per);
        if (e == ENOSPC) { fprintf(stderr, "DISK FULL: cannot reserve %zu bytes on drive %d; the last checkpoint is intact, free space (lower -U/-H) and resume with -r\n", per, i); exit(4); }
        if (e && ftruncate(o->fd[i], (off_t)per)) perror("ftruncate");
    }
}

/* zeroed RAM: big ones as anonymous mappings (lazily zeroed pages, 2 MB pages), not a memset of hundreds of GB */
static unsigned char *ram_alloc(ooc_obj_t *o, size_t bytes)
{
    size_t sz = n_round_up(bytes, 4096) + 4096;
    if (sz < ((size_t)64 << 20)) { unsigned char *m = al4k(sz); memset(m, 0, sz); return m; }
    sz = n_round_up(sz, (size_t)2 << 20);
    void *m = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) { fprintf(stderr, "ooc: out of memory (%zu bytes)\n", sz); exit(1); }
    madvise(m, sz, MADV_HUGEPAGE);
    o->mapped = 1; o->mapb = sz;
    return m;
}
ooc_obj_t *ooc_obj_ram(size_t bytes)
{
    ooc_obj_t *o = calloc(1, sizeof *o);
    o->kind = 0; o->size = bytes;
    o->mem = ram_alloc(o, bytes);
    o->owns_mem = 1;
    return o;
}
/* the first ramb bytes in RAM, the rest in 'disk' (an object of bytes - ramb bytes, owned by the hybrid) */
static ooc_obj_t *ooc_obj_hybrid(size_t bytes, size_t ramb, ooc_obj_t *disk)
{
    ooc_obj_t *o = calloc(1, sizeof *o);
    o->kind = 2; o->size = bytes; o->ramb = ramb; o->child = disk;
    o->mem = ram_alloc(o, ramb); o->owns_mem = 1;
    return o;
}

/* an existing RAM array as an object (not freed with it) */
ooc_obj_t *ooc_obj_wrap(void *mem, size_t bytes)
{
    ooc_obj_t *o = calloc(1, sizeof *o);
    o->kind = 0; o->size = bytes; o->mem = mem;
    return o;
}

/* I/O priority for the chain: while ooc_throttle(1) is in force, background objects (ooc_obj_bg) wait before
   each read or write; the chain's own streams keep the drives */
static _Atomic int OOC_THROTTLE;
static _Atomic unsigned long OOC_PAUSES;
void ooc_throttle(int on) { atomic_fetch_add(&OOC_THROTTLE, on ? 1 : -1); }
unsigned long ooc_throttle_pauses(void) { return OOC_PAUSES; }
void ooc_obj_bg(ooc_obj_t *o, int bg) { o->bg = bg; }

/* the same storage seen from byte offset 'off' */
ooc_obj_t *ooc_obj_view(const ooc_obj_t *src, size_t off)
{
    ooc_obj_t *o = calloc(1, sizeof *o);
    o->kind = src->kind; o->mem = src->mem; o->nf = src->nf; o->fd = src->fd; o->stripe = src->stripe;
    o->direct = src->direct; o->size = src->size > off ? src->size - off : 0; o->base = src->base + off; o->view = 1; o->bg = src->bg;
    o->ramb = src->ramb; o->child = src->child;
    return o;
}

/* persistent striped files: mode 1 create (truncate), 2 open existing */
ooc_obj_t *ooc_obj_named(const char *const *dirs, int ndirs, const char *name, size_t bytes, size_t stripe, int direct, int mode)
{
    ooc_obj_t *o = calloc(1, sizeof *o);
    o->kind = 1; o->size = bytes; o->nf = ndirs; o->stripe = stripe; o->direct = direct;
    o->fd = calloc(ndirs, sizeof(int));
    for (int i = 0; i < ndirs; i++)
    {
        char p[4096]; snprintf(p, sizeof p, "%s/%s", dirs[i], name);
        o->fd[i] = open(p, O_RDWR | (mode == 1 ? O_CREAT | O_TRUNC : 0) | (direct ? O_DIRECT : 0), 0600);
        if (o->fd[i] < 0) { if (mode == 2) { for (int k = 0; k < i; k++) close(o->fd[k]); free(o->fd); free(o); return NULL; } perror(p); exit(1); }
    }
    if (mode == 1) prealloc(o);
    return o;
}
void ooc_obj_unlink(const char *const *dirs, int ndirs, const char *name)
{
    for (int i = 0; i < ndirs; i++) { char p[4096]; snprintf(p, sizeof p, "%s/%s", dirs[i], name); unlink(p); }
}
void ooc_obj_sync(ooc_obj_t *o) { if (o && o->kind == 1) for (int i = 0; i < o->nf; i++) fdatasync(o->fd[i]); }

/* env OOC_POOL_GB=G: temporary store files are not closed when their object is freed but kept (up to G GB in all)
   and handed to the next store on the same drives, cut or extended to its size. Their extents are then already
   written: no conversion of preallocated (unwritten) extents on the first write of every new store, which XFS does
   under the inode's lock. Pooled bytes stay allocated on the drives (they count against free space). Default off. */
typedef struct { unsigned long key; int nf; int *fd; size_t per; } pent_t;
#define POOL_MAX 256
static pent_t POOL[POOL_MAX]; static int NPOOL; static double POOL_CAP = -1, POOL_HELD;
static pthread_mutex_t POOL_M = PTHREAD_MUTEX_INITIALIZER;
static unsigned long POOL_HITS, POOL_MISS;
static unsigned long pool_key(const char *const *dirs, int ndirs, size_t stripe, int direct)
{
    unsigned long h = 1469598103934665603ul ^ (unsigned long)stripe ^ ((unsigned long)direct << 40) ^ (unsigned long)ndirs << 48;
    for (int i = 0; i < ndirs; i++) for (const char *c = dirs[i]; *c; c++) h = (h ^ (unsigned char)*c) * 1099511628211ul;
    return h;
}
void ooc_pool_cap(double bytes) { pthread_mutex_lock(&POOL_M); if (!getenv("OOC_POOL_GB")) POOL_CAP = bytes > 0 ? bytes : 0; pthread_mutex_unlock(&POOL_M); }   /* the engine's default; the env wins */
static void pool_release_locked(void) { for (int k = 0; k < NPOOL; k++) { for (int i = 0; i < POOL[k].nf; i++) close(POOL[k].fd[i]); free(POOL[k].fd); } NPOOL = 0; POOL_HELD = 0; }
void ooc_pool_stats(unsigned long *hits, unsigned long *miss, double *held) { if (hits) *hits = POOL_HITS; if (miss) *miss = POOL_MISS; if (held) *held = POOL_HELD; }
/* files <dir_i>/<name>, i < ndirs; stripe unit 'stripe' bytes (multiple of 4096) */
ooc_obj_t *ooc_obj_files(const char *const *dirs, int ndirs, const char *name, size_t bytes, size_t stripe, int direct)
{
    ooc_obj_t *o = calloc(1, sizeof *o);
    o->kind = 1; o->size = bytes; o->nf = ndirs; o->stripe = stripe; o->direct = direct;
    if (POOL_CAP < 0) { pthread_mutex_lock(&POOL_M); if (POOL_CAP < 0) { const char *e = getenv("OOC_POOL_GB"); POOL_CAP = e ? atof(e) * 1e9 : 0; } pthread_mutex_unlock(&POOL_M); }
    if (POOL_CAP > 0 && bytes && !getenv("OOC_NOPREALLOC")) {
        o->pool = 1; o->pkey = pool_key(dirs, ndirs, stripe, direct);
        size_t nst = (bytes + stripe - 1) / stripe, per = ((nst + ndirs - 1) / ndirs) * stripe;
        pthread_mutex_lock(&POOL_M);
        int best = -1;      /* the smallest pooled set that is large enough, else the largest */
        for (int k = 0; k < NPOOL; k++) if (POOL[k].key == o->pkey) {
            if (best < 0) best = k;
            else if (POOL[k].per >= per ? (POOL[best].per < per || POOL[k].per < POOL[best].per) : (POOL[best].per < per && POOL[k].per > POOL[best].per)) best = k;
        }
        pent_t e = {0};
        if (best >= 0) { e = POOL[best]; POOL[best] = POOL[--NPOOL]; POOL_HELD -= (double)e.per * e.nf; POOL_HITS++; } else POOL_MISS++;
        if (NPOOL) {        /* a drive short of space: give the pooled files back before this store takes its share */
            struct statvfs v; double need = (double)per * (best >= 0 && e.per < per ? 1 : best >= 0 ? 0 : 1);
            if (!statvfs(dirs[0], &v) && (double)v.f_bavail * v.f_frsize < 2 * need + POOL_HELD / ndirs) pool_release_locked();
        }
        pthread_mutex_unlock(&POOL_M);
        if (best >= 0) {
            o->fd = e.fd;
            for (int i = 0; i < ndirs; i++) {
                if (e.per > per) { if (ftruncate(o->fd[i], (off_t)per)) perror("ftruncate (pool)"); }
                else if (e.per < per) { int r = posix_fallocate(o->fd[i], 0, (off_t)per);
                    if (r == ENOSPC) { fprintf(stderr, "DISK FULL: cannot reserve %zu bytes on drive %d; the last checkpoint is intact, free space (lower -U/-H or OOC_POOL_GB) and resume with -r\n", per, i); exit(4); } }
            }
            return o;
        }
    }
    o->fd = calloc(ndirs, sizeof(int));
    for (int i = 0; i < ndirs; i++)
    {
        /* unique name: concurrent multiplies must never open the same temporary (O_TRUNC on a shared inode) */
        static _Atomic unsigned long seq;
        char p[4096]; snprintf(p, sizeof p, "%s/%s.%d.%lu", dirs[i], name, (int)getpid(), (unsigned long)atomic_fetch_add(&seq, 1));
        o->fd[i] = open(p, O_RDWR | O_CREAT | O_EXCL | (direct ? O_DIRECT : 0), 0600);
        if (o->fd[i] < 0) { perror(p); exit(1); }
        unlink(p);               /* anonymous: space is freed when the object is closed */
    }
    prealloc(o);
    return o;
}

void ooc_obj_free(ooc_obj_t *o)
{
    if (!o) return;
    if (o->view) { free(o); return; }
    if (o->kind == 0 || o->kind == 2) { if (o->owns_mem) { if (o->mapped) munmap(o->mem, o->mapb); else flint_aligned_free(o->mem); } if (o->kind == 2) ooc_obj_free(o->child); }
    else {
        if (o->pool) {      /* back to the pool if it fits under the cap */
            size_t nst = (o->size + o->stripe - 1) / o->stripe, per = ((nst + o->nf - 1) / o->nf) * o->stripe;
            pthread_mutex_lock(&POOL_M);
            int keep = NPOOL < POOL_MAX && POOL_HELD + (double)per * o->nf <= POOL_CAP;
            if (keep) { pent_t e = {o->pkey, o->nf, o->fd, per}; POOL[NPOOL++] = e; POOL_HELD += (double)per * o->nf; }
            pthread_mutex_unlock(&POOL_M);
            if (keep) { free(o); return; }
        }
        for (int i = 0; i < o->nf; i++) close(o->fd[i]); free(o->fd);
    }
    free(o);
}
size_t ooc_obj_read_bytes(const ooc_obj_t *o) { return o->kind == 2 ? o->child->rd : o->rd; }
size_t ooc_obj_write_bytes(const ooc_obj_t *o) { return o->kind == 2 ? o->child->wr : o->wr; }

/* aligned I/O on the striped files; off, len and buf must be 4096-aligned when direct */
static void fio(ooc_obj_t *o, size_t off, void *buf, size_t len, int wr)
{
    unsigned char *b = buf;
    while (len)
    {
        size_t su = off / o->stripe, in = off % o->stripe, n = o->stripe - in;
        if (n > len) n = len;
        int f = (int)(su % o->nf); off_t fo = (off_t)((su / o->nf) * o->stripe + in);
        size_t done = 0;
        while (done < n)
        {
            ssize_t r = wr ? pwrite(o->fd[f], b + done, n - done, fo + done) : pread(o->fd[f], b + done, n - done, fo + done);
            if (r < 0) { fprintf(stderr, "DRIVE I/O ERROR on %s, drive %d: %s; resume from the last checkpoint (a failed drive means a new box and the off-box copy)\n", wr ? "write" : "read", f, strerror(errno)); exit(errno == ENOSPC ? 4 : 5); }
            if (r == 0) { memset(b + done, 0, n - done); break; }   /* reading a hole past EOF */
            done += r;
        }
        off += n; b += n; len -= n;
    }
}

static int OOC_FAULT;     /* env OOC_FAULT=1: flip one output bit in pass 3 (row 1, limb 3 of the first run), to test the residue
                            check; OOC_FAULT=2: flip bit 0 of the product's lowest limb, which every truncated result keeps */
__attribute__((constructor)) static void fault_init(void) { const char *e = getenv("OOC_FAULT"); OOC_FAULT = e ? (atoi(e) == 2 ? 2 : 1) : 0; }
#define NPGLOCK 4096
static pthread_mutex_t PGLOCK[NPGLOCK];
__attribute__((constructor)) static void pglock_init(void) { for (int i = 0; i < NPGLOCK; i++) pthread_mutex_init(&PGLOCK[i], 0); }

/* [DISK] request-size histogram of file I/O (one count per ooc_obj_rw on a file object), by read/write and size
   class (< 4 KB, < 8 KB, .. < 1 MB, >= 1 MB); env OOC_IOPASS=1 prints it per pass of every product */
#define IOH_N 10
static _Atomic unsigned long IOH_C[2][IOH_N], IOH_B[2][IOH_N];
static inline void ioh_count(size_t len, int wr) { int k = 0; size_t t = 4096; while (k < IOH_N - 1 && len >= t) { k++; t <<= 1; } IOH_C[wr][k]++; IOH_B[wr][k] += len; }
typedef struct { unsigned long c[2][IOH_N], b[2][IOH_N]; } ioh_t;
static void ioh_snap(ioh_t *h) { for (int w = 0; w < 2; w++) for (int k = 0; k < IOH_N; k++) { h->c[w][k] = IOH_C[w][k]; h->b[w][k] = IOH_B[w][k]; } }
static void ioh_print(const char *what, const ioh_t *a, const ioh_t *b) {
    static const char *cl[IOH_N] = {"<4K", "<8K", "<16K", "<32K", "<64K", "<128K", "<256K", "<512K", "<1M", ">=1M"};
    for (int w = 0; w < 2; w++) {
        unsigned long n = 0; double by = 0; char line[1024]; int L = 0;
        for (int k = 0; k < IOH_N; k++) { unsigned long c = b->c[w][k] - a->c[w][k]; double bb = (double)(b->b[w][k] - a->b[w][k]); n += c; by += bb; if (c) L += snprintf(line + L, sizeof line - L, " %s %lu (%.1f GB)", cl[k], c, bb / 1e9); }
        if (n) fprintf(stderr, "ooc io %s %s: %lu requests, %.1f GB, %.1f KB average:%s\n", what, w ? "writes" : "reads", n, by / 1e9, by / n / 1024, line);
    }
}
static int OOC_IOPASS = -1;
/* byte-granular read/write for any object (bounce buffer for unaligned direct I/O) */
void ooc_obj_rw(ooc_obj_t *o, size_t off, void *buf, size_t len, int wr)
{
    if (o->bg && o->kind == 1 && atomic_load_explicit(&OOC_THROTTLE, memory_order_relaxed) > 0)
    {
        OOC_PAUSES++;
        struct timespec ts = {0, 50000};
        while (atomic_load_explicit(&OOC_THROTTLE, memory_order_relaxed) > 0) nanosleep(&ts, 0);
    }
    off += o->base;
    if (o->kind == 2)
    {
        size_t n1 = off < o->ramb ? n_min(len, o->ramb - off) : 0;
        if (n1) { if (wr) memcpy(o->mem + off, buf, n1); else memcpy(buf, o->mem + off, n1); }
        if (len > n1) ooc_obj_rw(o->child, off + n1 - o->ramb, (unsigned char *)buf + n1, len - n1, wr);
        return;
    }
    if (wr) o->wr += len; else o->rd += len;
    if (o->kind == 1) ioh_count(len, wr);
    if (o->kind == 0) { if (wr) memcpy(o->mem + off, buf, len); else memcpy(buf, o->mem + off, len); return; }
    if (!o->direct || (off % 4096 == 0 && len % 4096 == 0 && ((uintptr_t)buf) % 4096 == 0)) { fio(o, off, buf, len, wr); return; }
    size_t a0 = off & ~(size_t)4095, a1 = n_round_up(off + len, 4096);
    /* per-thread bounce buffer, grown as needed (allocating per call meant mmap/munmap and TLB shootdowns) */
    static __thread unsigned char *tbb; static __thread size_t tbbn;
    if (tbbn < a1 - a0) { free(tbb); tbbn = n_round_up(a1 - a0, (size_t)1 << 20); tbb = aligned_alloc(4096, tbbn); }
    unsigned char *bb = tbb;
    if (wr) {
        /* read-modify-write of the partial head/tail pages: other threads may be doing the same to the same page,
           so hold that page's lock (striped) for the whole RMW; locks taken in address order */
        pthread_mutex_t *l0 = &PGLOCK[(a0 >> 12) % NPGLOCK], *l1 = &PGLOCK[((a1 >> 12) - 1) % NPGLOCK];
        pthread_mutex_lock(l0); if (l1 != l0) pthread_mutex_lock(l1);
        fio(o, a0, bb, 4096, 0); if (a1 - a0 > 4096) fio(o, a1 - 4096, bb + (a1 - a0) - 4096, 4096, 0);
        memcpy(bb + (off - a0), buf, len); fio(o, a0, bb, a1 - a0, 1);
        if (l1 != l0) pthread_mutex_unlock(l1); pthread_mutex_unlock(l0);
    }
    else { fio(o, a0, bb, a1 - a0, 0); memcpy(buf, bb + (off - a0), len); }
}

/* ---------------------------------------------------------------- asynchronous I/O
   Compute threads hand their reads and writes to a pool of I/O threads and keep many requests in flight (a ring of
   read-ahead slots and a ring of write-behind slots per thread), so a product's speed no longer follows its thread
   count: the threads compute while the drives work. Env OOC_IOTH = pool size (default 64; 0 = every request runs
   inline, the old synchronous behaviour), OOC_QD = slots per ring (default 32). RAM objects are copied inline. */
#include <linux/futex.h>
#include <sys/syscall.h>
#include <limits.h>
typedef struct ooc_job { void (*fn)(struct ooc_job *); struct ooc_job *next; _Atomic int done;   /* done: 0 pending, 2 pending + waiter, 1 done */
                         ooc_obj_t *o; size_t off, len; void *buf; int wr; void *ctx; ulong a0, a1;
                         void *own; _Atomic long *pend; } ooc_job_t;   /* own: detached job, freed (with 'own') when it has run */
/* env OOC_IOQ=n: n queues (one per drive when n = the drive count), each with its own I/O threads (OOC_IOTH / n);
   a file request goes to the queue of the drive its first byte is on, other jobs round-robin. Default 1: one shared
   queue, as before. */
#define IOQ_MAX 64
typedef struct { pthread_mutex_t m; pthread_cond_t c; ooc_job_t *h, *t; char pad[64]; } ioq_t;
static ioq_t IOQ[IOQ_MAX]; static int IO_NQ = 1; static _Atomic unsigned IOQ_RR;
static int IO_NTH = -1, IO_QD = 32; static pthread_once_t IO_ONCE = PTHREAD_ONCE_INIT;
static _Atomic unsigned long IO_REQS; static _Atomic unsigned long IO_WAIT_NS;
static cpu_set_t IO_START_MASK; static int IO_HAVE_MASK;
__attribute__((constructor)) static void io_mask_init(void) { IO_HAVE_MASK = sched_getaffinity(0, sizeof IO_START_MASK, &IO_START_MASK) == 0; }
void ooc_io_stats(unsigned long *reqs, double *wait_s) { if (reqs) *reqs = IO_REQS; if (wait_s) *wait_s = IO_WAIT_NS * 1e-9; }
static void job_rw(ooc_job_t *j) { ooc_obj_rw(j->o, j->off, j->buf, j->len, j->wr); }
static void job_finish(ooc_job_t *j)
{
    if (atomic_exchange_explicit(&j->done, 1, memory_order_acq_rel) == 2)
        syscall(SYS_futex, &j->done, FUTEX_WAKE_PRIVATE, INT_MAX, 0, 0, 0);
}
static void *io_worker(void *v)
{
    ioq_t *q = &IOQ[(int)(intptr_t)v];
    for (;;)
    {
        pthread_mutex_lock(&q->m);
        while (!q->h) pthread_cond_wait(&q->c, &q->m);
        ooc_job_t *j = q->h; q->h = j->next; if (!q->h) q->t = 0;
        pthread_mutex_unlock(&q->m);
        if (j->own) { _Atomic long *pd = j->pend; void *o = j->own; j->fn(j); flint_aligned_free(o); atomic_fetch_sub(pd, 1); continue; }
        j->fn(j);
        job_finish(j);
    }
    return 0;
}
/* [DISK] the I/O pool's cpus (the engine's -DC split): set before or after the pool starts (its threads are re-pinned) */
#define IOTH_MAX 1024
static pthread_t IO_TH[IOTH_MAX]; static int IO_NTH_MADE; static cpu_set_t IO_CPUS; static int IO_HAVE_CPUS;
static pthread_mutex_t IO_TH_M = PTHREAD_MUTEX_INITIALIZER;
void ooc_io_cpus(const cpu_set_t *s)
{
    pthread_mutex_lock(&IO_TH_M);
    IO_CPUS = *s; IO_HAVE_CPUS = 1;
    for (int i = 0; i < IO_NTH_MADE; i++) pthread_setaffinity_np(IO_TH[i], sizeof IO_CPUS, &IO_CPUS);
    pthread_mutex_unlock(&IO_TH_M);
}
static void io_init(void)
{
    const char *e = getenv("OOC_IOTH"); IO_NTH = e ? atoi(e) : 64;
    e = getenv("OOC_QD"); if (e && atoi(e) > 0) IO_QD = atoi(e);
    /* the pool runs where its first user runs (the engine's product threads avoid the spinners' cores); a user
       pinned to one cpu (the chain's main thread) would put every I/O thread there, so then use the start mask */
    cpu_set_t m; int one = 0;
    if (pthread_getaffinity_np(pthread_self(), sizeof m, &m) == 0 && CPU_COUNT(&m) <= 1) one = 1;
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 1 << 20);   /* OOC_IOTH=256 crashed on arm64 with 256 KB stacks (cause not found yet) */
    pthread_mutex_lock(&IO_TH_M);
    if (IO_HAVE_CPUS) pthread_attr_setaffinity_np(&at, sizeof IO_CPUS, &IO_CPUS);
    else if (one && IO_HAVE_MASK) pthread_attr_setaffinity_np(&at, sizeof IO_START_MASK, &IO_START_MASK);
    e = getenv("OOC_IOQ"); if (e && atoi(e) > 1) IO_NQ = atoi(e) < IOQ_MAX ? atoi(e) : IOQ_MAX;
    if (IO_NTH > 0 && IO_NTH < IO_NQ) IO_NTH = IO_NQ;
    for (int k = 0; k < IO_NQ; k++) { pthread_mutex_init(&IOQ[k].m, 0); pthread_cond_init(&IOQ[k].c, 0); }
    for (int i = 0; i < IO_NTH; i++) { pthread_t t; if (pthread_create(&t, &at, io_worker, (void *)(intptr_t)(i % IO_NQ))) { perror("ooc io thread"); exit(1); } pthread_detach(t); if (IO_NTH_MADE < IOTH_MAX) IO_TH[IO_NTH_MADE++] = t; }
    pthread_mutex_unlock(&IO_TH_M);
    pthread_attr_destroy(&at);
}
static inline int io_inline(const ooc_obj_t *o, size_t off, size_t len)
{
    if (IO_NTH <= 0 || !o) return 1;
    if (o->kind == 0) return 1;
    if (o->kind == 2 && o->base + off + len <= o->ramb) return 1;
    return 0;
}
static int io_queue_of(const ooc_job_t *j)
{
    if (IO_NQ <= 1) return 0;
    const ooc_obj_t *o = j->fn == job_rw ? j->o : 0; size_t off = j->off;
    if (o && o->kind == 2) { off += o->base; if (off >= o->ramb) { off -= o->ramb; o = o->child; } else o = 0; }
    else if (o) off += o->base;
    if (o && o->kind == 1 && o->nf > 0) return (int)((off / o->stripe) % (size_t)o->nf % (size_t)IO_NQ);
    return (int)(atomic_fetch_add_explicit(&IOQ_RR, 1, memory_order_relaxed) % (unsigned)IO_NQ);
}
static void io_enqueue(ooc_job_t *j)
{
    ioq_t *q = &IOQ[io_queue_of(j)];
    pthread_mutex_lock(&q->m);
    if (q->t) q->t->next = j; else q->h = j;
    q->t = j;
    pthread_cond_signal(&q->c);
    pthread_mutex_unlock(&q->m);
}
static void io_submit(ooc_job_t *j)
{
    pthread_once(&IO_ONCE, io_init);
    IO_REQS++;
    if (io_inline(j->o, j->off, j->len) && j->fn == job_rw) { j->fn(j); atomic_store_explicit(&j->done, 1, memory_order_release); return; }
    if (IO_NTH <= 0) { j->fn(j); atomic_store_explicit(&j->done, 1, memory_order_release); return; }
    atomic_store_explicit(&j->done, 0, memory_order_relaxed);
    j->next = 0;
    io_enqueue(j);
}
static void io_wait(ooc_job_t *j)
{
    if (atomic_load_explicit(&j->done, memory_order_acquire) == 1) return;
    double t0 = ooc_now();
    for (int i = 0; i < 2000; i++) { if (atomic_load_explicit(&j->done, memory_order_acquire) == 1) goto out; __asm__ volatile("" ::: "memory"); }
    for (;;)
    {
        int v = 0;
        if (atomic_compare_exchange_strong(&j->done, &v, 2) || v == 2) syscall(SYS_futex, &j->done, FUTEX_WAIT_PRIVATE, 2, 0, 0, 0);
        if (atomic_load_explicit(&j->done, memory_order_acquire) == 1) break;
    }
out:
    IO_WAIT_NS += (unsigned long)((ooc_now() - t0) * 1e9);
}
/* a job nobody waits for: the worker frees j->own after running it and counts *pend down */
static void io_detach(ooc_job_t *j)
{
    pthread_once(&IO_ONCE, io_init);
    atomic_fetch_add(j->pend, 1);
    if (IO_NTH <= 0) { _Atomic long *pd = j->pend; void *o = j->own; j->fn(j); flint_aligned_free(o); atomic_fetch_sub(pd, 1); return; }
    j->next = 0;
    io_enqueue(j);
}
static void io_rw(ooc_job_t *j, ooc_obj_t *o, size_t off, void *buf, size_t len, int wr)
{ j->fn = job_rw; j->o = o; j->off = off; j->buf = buf; j->len = len; j->wr = wr; io_submit(j); }

/* read-ahead ring: requests t = 0..end-1 of a stream described by gen(ctx, t) (len 0: no data), consumed in order */
typedef struct { ooc_obj_t *o; size_t off, len; } iod_t;
typedef void (*rgen_t)(void *ctx, long t, iod_t *d);
typedef struct { int n; long sub, con, end; ooc_job_t *jb; unsigned char **buf; size_t *len; rgen_t gen; void *ctx; } rring_t;
static void rr_init_n(rring_t *r, size_t cap, int n);
static void rr_init(rring_t *r, size_t cap) { pthread_once(&IO_ONCE, io_init); rr_init_n(r, cap, IO_QD); }
static void rr_init_n(rring_t *r, size_t cap, int n)
{
    pthread_once(&IO_ONCE, io_init);
    r->n = n; r->jb = calloc(r->n, sizeof *r->jb); r->buf = calloc(r->n, sizeof *r->buf); r->len = calloc(r->n, sizeof *r->len);
    for (int i = 0; i < r->n; i++) { r->buf[i] = al4k(n_round_up(cap, 4096)); r->jb[i].done = 1; }
    r->sub = r->con = r->end = 0;
}
static void rr_fill(rring_t *r)
{
    while (r->sub < r->end && r->sub - r->con < r->n)
    {
        int k = r->sub % r->n; iod_t d; r->gen(r->ctx, r->sub, &d);
        if (r->sub >= r->end) break;                             /* the generator ended the stream */
        r->len[k] = d.len;
        if (d.len) io_rw(&r->jb[k], d.o, d.off, r->buf[k], d.len, 0); else r->jb[k].done = 1;
        r->sub++;
    }
}
static void rr_start(rring_t *r, long end, rgen_t gen, void *ctx) { r->sub = r->con = 0; r->end = end; r->gen = gen; r->ctx = ctx; rr_fill(r); }
static unsigned char *rr_next(rring_t *r, size_t *len) { int k = r->con % r->n; io_wait(&r->jb[k]); if (len) *len = r->len[k]; return r->buf[k]; }
static void rr_done(rring_t *r) { r->con++; rr_fill(r); }
static void rr_free(rring_t *r) { for (int i = 0; i < r->n; i++) { io_wait(&r->jb[i]); flint_aligned_free(r->buf[i]); } free(r->jb); free(r->buf); free(r->len); }

/* write-behind ring: take a slot (waits for its previous write), fill it, issue it */
typedef struct { int n, k; ooc_job_t *jb; unsigned char **buf; } wring_t;
static void wr_init_n(wring_t *w, size_t cap, int n);
static void wr_init(wring_t *w, size_t cap) { pthread_once(&IO_ONCE, io_init); wr_init_n(w, cap, IO_QD); }
static void wr_init_n(wring_t *w, size_t cap, int n)
{
    pthread_once(&IO_ONCE, io_init);
    w->n = n; w->k = 0; w->jb = calloc(w->n, sizeof *w->jb); w->buf = calloc(w->n, sizeof *w->buf);
    for (int i = 0; i < w->n; i++) { w->buf[i] = al4k(n_round_up(cap, 4096)); w->jb[i].done = 1; }
}
static unsigned char *wr_slot(wring_t *w) { io_wait(&w->jb[w->k]); return w->buf[w->k]; }
static void wr_go(wring_t *w, ooc_obj_t *o, size_t off, size_t len) { io_rw(&w->jb[w->k], o, off, w->buf[w->k], len, 1); w->k = (w->k + 1) % w->n; }
static void wr_go_at(wring_t *w, ooc_obj_t *o, size_t off, void *p, size_t len) { if (len) io_rw(&w->jb[w->k], o, off, p, len, 1); w->k = (w->k + 1) % w->n; }
static void wr_drain(wring_t *w) { for (int i = 0; i < w->n; i++) io_wait(&w->jb[i]); }
static void wr_free(wring_t *w) { wr_drain(w); for (int i = 0; i < w->n; i++) flint_aligned_free(w->buf[i]); free(w->jb); free(w->buf); }
static size_t ring_bytes(size_t cap) { return 2 * (size_t)(IO_QD > 0 ? IO_QD : 32) * n_round_up(cap, 4096); }

/* ---------------------------------------------------------------- 50-bit residues
   Every fft_small prime is below 2^50, so a residue reduced to [0, p) fits 50 bits: 32 residues -> 25 words. The
   transform stores hold tiles packed this way (6.25 instead of 8 bytes per residue). Reduction to [0, p) changes
   the representative, not the residue class, so products are unchanged bit for bit. */
/* layout of 32 residues (25 words): their low 32 bits (16 words), bits 32..47 (8 words), bits 48..49 (1 word), so
   every part is a plain narrowing or widening the compiler vectorises. Doubles in [0, 2^52) become integers by
   adding 2^52 and taking the mantissa bits, and back the same way. */
static inline uint64_t d2u52(double x) { union { double d; uint64_t u; } v = {x + 0x1p52}; return v.u & (((uint64_t)1 << 52) - 1); }
static inline double u2d52(uint64_t u) { union { double d; uint64_t u; } v; v.u = u | 0x4330000000000000ull; return v.d - 0x1p52; }
static void pack50(uint64_t *o, const double *x, ulong n, const sd_fft_ctx_struct *Q)
{
    vec8d p = vec8d_set_d(Q->p), pinv = vec8d_set_d(Q->pinv);
    for (ulong i = 0; i < n; i += 32, o += 25)
    {
        double t[32] __attribute__((aligned(64)));
        for (int k = 0; k < 32; k += 8) vec8d_store(t + k, vec8d_reduce_to_0n(vec8d_load_unaligned(x + i + k), p, pinv));
        uint32_t *lo = (uint32_t *)o; uint16_t *mid = (uint16_t *)(o + 16); uint64_t top = 0;
        for (int k = 0; k < 32; k++) { uint64_t u = d2u52(t[k]); lo[k] = (uint32_t)u; mid[k] = (uint16_t)(u >> 32); top |= ((u >> 48) & 3) << (2 * k); }
        o[24] = top;
    }
}
static void unpack50(double *x, const uint64_t *in, ulong n)
{
    for (ulong i = 0; i < n; i += 32, in += 25)
    {
        const uint32_t *lo = (const uint32_t *)in; const uint16_t *mid = (const uint16_t *)(in + 16); uint64_t top = in[24];
        for (int k = 0; k < 32; k++) x[i + k] = u2d52((uint64_t)lo[k] | (uint64_t)mid[k] << 32 | ((top >> (2 * k)) & 3) << 48);
    }
}

/* ---------------------------------------------------------------- plan */
typedef struct {
    ulong np, bits; to_ffts_func to_ffts; from_ffts_func from_ffts;
    ulong an, bn, zn, alen, blen, zlen;
    ulong l1, l2, R, C, Ra, Rb, Rout;   /* rows used by A, B (input truncation) and by the product */
    ulong M, G, nJ, nG, M3;             /* tile = G rows x M cols; pass-3 blocks are M3 = k*M columns */
    size_t tile_bytes;                  /* a tile in RAM (doubles) */
    int pack; size_t st_bytes;          /* a tile in the store: 50-bit packed (rounded to 4 KB) or raw */
    int nofault;                        /* OOC_FAULT=2 skips this product */
    mpn_ctx_struct *ctx;
    double *zeta[8];                    /* per prime: zeta_s for s < Rout */
    double *zetainv[8];
    double scale[8];                    /* (cop * 2^(l1+l2))^-1 */
} plan_t;

static from_ffts_func ooc_from_tab[5] = {_mpn_from_ffts_4, _mpn_from_ffts_5, _mpn_from_ffts_6, _mpn_from_ffts_7, _mpn_from_ffts_8};

static inline ulong tidx(ulong L, ulong i) { return L >= 4 ? ((i & ~(ulong)15) | ((i >> 2) & 3) | ((i & 3) << 2)) : i; }
static inline ulong brev(ulong x, ulong b) { ulong r = 0; for (ulong k = 0; k < b; k++) { r = (r << 1) | (x & 1); x >>= 1; } return r; }
static inline double tod(ulong x, double p) { return vec1d_reduce_0n_to_pmhn((double)x, p); }
static inline ulong fromd(double x, const sd_fft_ctx_struct *Q) { return (ulong)vec1d_reduce_to_0n(x, Q->p, Q->pinv); }

static ulong ooc_kf(const ooc_cfg_t *cfg) { ulong k = cfg->nadd > 0 ? (ulong)cfg->nadd + 1 : 1; if (cfg->kmax > 0 && (ulong)cfg->kmax > k) k = (ulong)cfg->kmax; return k; }
static int plan_init(plan_t *P, ulong an, ulong bn, const ooc_cfg_t *cfg)
{
    memset(P, 0, sizeof *P);
    P->ctx = hp_ctx();
    mpn_ctx_struct *R = P->ctx;
    to_ffts_func tf;
    ulong kf = ooc_kf(cfg);              /* [DISK] sums: k addends of A need log2 k more bits of CRT headroom */
    if (!hp_pick(R, an * kf, bn * kf, &P->np, &P->bits, &tf, 0) || !tf) return 0;
    if (cfg->bits) {    /* forced profile (testing) */
        for (ulong i = 0; i < R->profiles_size; i++)
            if (R->profiles[i].bits == cfg->bits && n_min(an, bn) <= R->profiles[i].bn_bound) { P->bits = R->profiles[i].bits; tf = R->profiles[i].to_ffts; P->np = R->profiles[i].np; }
        if (P->bits != cfg->bits) return 0;
    }
    else if (cfg->np) {      /* forced profile: largest bits for that np that fits */
        for (ulong i = 0; i < R->profiles_size; i++)
            if (R->profiles[i].np == cfg->np && n_min(an, bn) <= R->profiles[i].bn_bound) { P->bits = R->profiles[i].bits; tf = R->profiles[i].to_ffts; P->np = cfg->np; }
    }
    P->to_ffts = tf; P->from_ffts = ooc_from_tab[P->np - 4];
    P->an = an; P->bn = bn; P->zn = an + bn;
    P->alen = n_cdiv(64 * an, P->bits); P->blen = n_cdiv(64 * bn, P->bits); P->zlen = P->alen + P->blen - 1;
    ulong L = n_max(n_clog2(P->zlen), 2 * LG_BLK_SZ);   /* small products: pad (l1, l2 >= LG_BLK_SZ) */
    if (cfg->mem && !cfg->l2 && !cfg->M && !cfg->G && !cfg->M3)
    {
        /* memory-aware shape, per thread <= mem bytes: tiles of G=4 rows x M=1024 columns (256 KB at 8 primes);
           pass 1 holds np*M*R doubles, pass 2 2*np*G*C: balanced when C = M R / (2 G) = 128 R */
        size_t e = P->np * sizeof(double);
        P->l2 = n_max(LG_BLK_SZ, (L + 7 + 1) / 2); if (P->l2 >= L) P->l2 = L - LG_BLK_SZ;
        P->l1 = n_max(LG_BLK_SZ, L - P->l2);
        P->R = n_pow2(P->l1); P->C = n_pow2(P->l2);
        P->M = n_min(1024, P->C); P->G = 4;
        while (P->M > 64 && e * P->M * P->R > cfg->mem) P->M /= 2;
        while (P->G > 1 && 2 * e * P->G * P->C > cfg->mem) P->G /= 2;
        ulong m3 = cfg->mem / (e * P->R); m3 = n_min(m3, 16 * P->M); m3 = n_min(m3, P->C);
        ulong p2 = P->M; while (2 * p2 <= m3) p2 *= 2;          /* a power of two: it has to divide C */
        P->M3 = n_max(n_min(p2, P->C), (ulong)BLK_SZ);
    }
    else
    {
        P->l2 = cfg->l2 ? cfg->l2 : n_max(LG_BLK_SZ, (L + 1) / 2 + 2);
        if (P->l2 >= L) P->l2 = L - LG_BLK_SZ;
        P->l1 = n_max(LG_BLK_SZ, L - P->l2);
        P->R = n_pow2(P->l1); P->C = n_pow2(P->l2);
        P->M = cfg->M ? cfg->M : 256; P->G = cfg->G ? cfg->G : 1;
        if (P->M > P->C) P->M = P->C;
        P->M3 = cfg->M3 ? cfg->M3 : P->M * 16; if (P->M3 > P->C) P->M3 = P->C; P->M3 -= P->M3 % P->M;
    }
    if (P->C < BLK_SZ) return 0;
    if (P->C % P->M3 || P->M3 % P->M || P->M3 % BLK_SZ) { fprintf(stderr, "ooc plan: bad M3 %lu (M %lu, C %lu)\n", P->M3, P->M, P->C); return 0; }
    P->Rout = n_round_up(n_cdiv(P->zlen, P->C), BLK_SZ); if (P->Rout > P->R) P->Rout = P->R;
    P->Rout = n_round_up(P->Rout, P->G);
    if (P->Rout > P->R) return 0;
    P->Ra = n_round_up(n_cdiv(P->alen, P->C), BLK_SZ); if (P->Ra > P->R) P->Ra = P->R;
    P->Rb = n_round_up(n_cdiv(P->blen, P->C), BLK_SZ); if (P->Rb > P->R) P->Rb = P->R;
    P->nJ = P->C / P->M; P->nG = P->Rout / P->G;
    P->tile_bytes = (size_t)P->np * P->G * P->M * sizeof(double);
    P->pack = !cfg->nopack && !getenv("OOC_NOPACK") && P->M % 32 == 0;
    P->nofault = cfg->nofault;
    P->st_bytes = P->pack ? n_round_up((size_t)P->np * P->G * P->M / 32 * 25 * 8, 4096) : P->tile_bytes;
    ulong Lt = P->l1 + P->l2;
    for (ulong l = 0; l < P->np; l++)
    {
        sd_fft_ctx_struct *Q = R->ffts + l;
        if (n_trailing_zeros(Q->mod.n - 1) < Lt) return 0;
        sd_fft_ctx_fit_depth(Q, n_max(P->l1, P->l2));
        ulong w = nmod_pow_ui(Q->primitive_root, (Q->mod.n - 1) >> Lt, Q->mod);     /* e(1/2^Lt) */
        ulong winv = nmod_inv(w, Q->mod);
        P->zeta[l] = flint_aligned_alloc(64, P->Rout * sizeof(double));
        P->zetainv[l] = flint_aligned_alloc(64, P->Rout * sizeof(double));
        for (ulong s = 0; s < P->Rout; s++)
        {
            ulong e = brev(tidx(P->l1, s), P->l1);
            P->zeta[l][s] = tod(nmod_pow_ui(w, e, Q->mod), Q->p);
            P->zetainv[l][s] = tod(nmod_pow_ui(winv, e, Q->mod), Q->p);
        }
        ulong m, cop = *crt_data_co_prime_red(R->crts + P->np - 1, l);
        NMOD_RED2(m, cop >> (FLINT_BITS - Lt), cop << Lt, Q->mod);
        P->scale[l] = tod(nmod_inv(m, Q->mod), Q->p);
    }
    return 1;
}

static void plan_clear(plan_t *P)
{
    for (ulong l = 0; l < P->np; l++) { flint_aligned_free(P->zeta[l]); flint_aligned_free(P->zetainv[l]); }
}

/* twist (or untwist) a column block: col[l][m][s] *= zeta_s^(m0 + m) for s < Rout; m outer so every access is
   sequential (a running factor per slot s) */
static void twist_start(const plan_t *P, ulong l, ulong m0, int inv, double *c);
static void twist_ld(const plan_t *P, double *blk, ulong colstride, ulong ld, ulong m0, ulong ncol, int inv);
static void twist(const plan_t *P, double *blk, ulong colstride, ulong m0, ulong ncol, int inv) { twist_ld(P, blk, colstride, ncol, m0, ncol, inv); }
/* columns m < ncol at blk + (l ld + m) colstride */
static void twist_ld(const plan_t *P, double *blk, ulong colstride, ulong ld, ulong m0, ulong ncol, int inv)
{
    double *cur = flint_aligned_alloc(64, P->Rout * sizeof(double));
    for (ulong l = 0; l < P->np; l++)
    {
        sd_fft_ctx_struct *Q = P->ctx->ffts + l;
        const double *z = inv ? P->zetainv[l] : P->zeta[l];
        twist_start(P, l, m0, inv, cur);
        vec8d n = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv);
        for (ulong m = 0; m < ncol; m++)
        {
            double *x = blk + (l * ld + m) * colstride;
            for (ulong s = 0; s < P->Rout; s += 8)
            {
                vec8d c = vec8d_load(cur + s);
                vec8d_store(x + s, vec8d_mulmod(vec8d_load(x + s), c, n, ninv));
                vec8d_store(cur + s, vec8d_mulmod(c, vec8d_load(z + s), n, ninv));
            }
        }
    }
    flint_aligned_free(cur);
}

/* starting twist factors zeta_s^m0 for s < Rout, one prime */
static void twist_start(const plan_t *P, ulong l, ulong m0, int inv, double *c)
{
    sd_fft_ctx_struct *Q = P->ctx->ffts + l;
    const double *z = inv ? P->zetainv[l] : P->zeta[l];
    for (ulong s = 0; s < P->Rout; s++) c[s] = tod(nmod_pow_ui(fromd(z[s], Q), m0, Q->mod), Q->p);
}


/* 8 x 8 transpose of doubles between rows given by pointers: out[i][k] = in[k][i]. On arm64 2 x 2 blocks are swapped
   in registers (vtrn1q/vtrn2q), straight from the source rows to the destination rows. */
#if defined(__aarch64__) && defined(OOC_NEON_TR8)      /* measured no faster on Graviton4 (session 5): off unless built with -DOOC_NEON_TR8 */
#include <arm_neon.h>
static inline void tr8(double *const *out, const double *const *in)
{
    for (int k = 0; k < 8; k += 2)
        for (int i = 0; i < 8; i += 2)
        {
            float64x2_t a = vld1q_f64(in[k] + i), b = vld1q_f64(in[k + 1] + i);
            vst1q_f64(out[i] + k, vtrn1q_f64(a, b)); vst1q_f64(out[i + 1] + k, vtrn2q_f64(a, b));
        }
}
#else
static inline void tr8(double *const *out, const double *const *in)
{
    double b[8][8];
    for (int k = 0; k < 8; k++) memcpy(b[k], in[k], 64);
    for (int i = 0; i < 8; i++) for (int k = 0; k < 8; k++) out[i][k] = b[k][i];
}
#endif

/* tile (l, s, m) <-> store slot: packed per run of M residues (one prime, one row) */
static inline size_t run_words(const plan_t *P) { return P->M / 32 * 25; }
static void tile_pack(const plan_t *P, unsigned char *dst, const double *tile)
{
    if (!P->pack) { memcpy(dst, tile, P->tile_bytes); return; }
    for (ulong l = 0; l < P->np; l++)
        pack50((uint64_t *)dst + l * P->G * run_words(P), tile + l * P->G * P->M, P->G * P->M, P->ctx->ffts + l);
}
static void tile_unpack(const plan_t *P, double *tile, const unsigned char *src)
{
    if (!P->pack) { memcpy(tile, src, P->tile_bytes); return; }
    unpack50(tile, (const uint64_t *)src, P->np * P->G * P->M);
}
/* one (prime l, row s) run of a tile straight from/to a row buffer */
static void run_pack(const plan_t *P, unsigned char *dst, ulong l, ulong s, const double *x)
{
    if (!P->pack) memcpy((double *)dst + (l * P->G + s) * P->M, x, P->M * sizeof(double));
    else pack50((uint64_t *)dst + (l * P->G + s) * run_words(P), x, P->M, P->ctx->ffts + l);
}
static void run_unpack(const plan_t *P, double *x, ulong l, ulong s, const unsigned char *src)
{
    if (!P->pack) memcpy(x, (const double *)src + (l * P->G + s) * P->M, P->M * sizeof(double));
    else unpack50(x, (const uint64_t *)src + (l * P->G + s) * run_words(P), P->M);
}


/* ---------------------------------------------------------------- residues without exponentiations per run
   resid() and resid_shift() each do modular powers (r_mulmod is a 128-bit %, a library division on arm64): about
   four per output run. Here the per-length constants are cached and the position factor 2^(64 w) advances by a
   fixed step from run to run (one multiply). Same values as resid(rc, x, n) and resid_shift(). */
typedef struct { size_t n; uint64_t Rq, R3, o1, o2, o3, Rn; } rcache_t;
static uint64_t resid_c(const resid_t *c, const uint64_t *x, size_t n, rcache_t *k)
{
    uint64_t p = c->p;
    if (k->n != n)
    {
        k->n = n;
        if (n < 64) k->Rn = r_powmod(c->R[1], n, p);
        else { size_t q = n / 4, l3 = n - 3 * q; k->Rq = r_powmod(c->R[1], q, p); k->R3 = r_powmod(c->R[1], l3, p);
               k->o1 = k->Rq; k->o2 = r_mulmod(k->Rq, k->Rq, p); k->o3 = r_mulmod(k->o2, k->Rq, p); }
    }
    if (n < 64) return r_mulmod(resid_seg(c, x, n), k->Rn, p);
    size_t q = n / 4, l3 = n - 3 * q;
    const uint64_t *x0 = x, *x1 = x + q, *x2 = x + 2 * q, *x3 = x + 3 * q;
    uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
    for (size_t i = 0; i < q; i++) {
        a0 = r_redc(c, (r128)a0 + x0[i]); a1 = r_redc(c, (r128)a1 + x1[i]);
        a2 = r_redc(c, (r128)a2 + x2[i]); a3 = r_redc(c, (r128)a3 + x3[i]);
    }
    for (size_t i = q; i < l3; i++) a3 = r_redc(c, (r128)a3 + x3[i]);
    uint64_t s0 = r_mulmod(a0, k->Rq, p), s1 = r_mulmod(a1, k->Rq, p), s2 = r_mulmod(a2, k->Rq, p), s3 = r_mulmod(a3, k->R3, p);
    uint64_t r = s0;
    r = r_addmod(r, r_mulmod(s1, k->o1, p), p); r = r_addmod(r, r_mulmod(s2, k->o2, p), p); r = r_addmod(r, r_mulmod(s3, k->o3, p), p);
    return r;
}

/* pass 1 for one operand X (xn limbs, rows used Rx) into tile store S */
typedef struct { const plan_t *P; ooc_obj_t *X; ulong xn, Rx, lim, j; } p1gen_t;
static void p1_gen(void *v, long r, iod_t *d)
{
    p1gen_t *c = v; const plan_t *P = c->P;
    ulong cst = (ulong)r * P->C + c->j * P->M, w0 = cst * P->bits / 64;
    d->o = c->X; d->len = 0;
    if ((ulong)r >= c->Rx || w0 >= c->xn) return;
    d->off = w0 * 8; d->len = n_min(c->lim, c->xn - w0) * 8;
}
#define MAXADDS 16
static void pass1(const plan_t *P, ooc_obj_t *X, ulong xn, ulong Rx, ooc_obj_t *S, int nth, const resid_t *rc, uint64_t *racc,
                  ooc_obj_t *const *ax, const unsigned long *axn, int nax)   /* [DISK] sums: nax more addends of X, summed residue-wise */
{
    if (nax > MAXADDS) { fprintf(stderr, "ooc: %d addends > %d\n", nax + 1, MAXADDS + 1); exit(1); }
    ulong runl = P->M * P->bits / 64;
    ulong colstride = P->R;                         /* sd_fft wants 2^l1 doubles per column */
    ulong Rx8 = n_round_up(Rx, 8);
    #pragma omp parallel num_threads(nth)
    {
        double *blk = bigbuf(P->np * P->M * colstride * sizeof(double));
        double *d = al4k(8 * P->np * P->M * sizeof(double));
        ulong lim = P->M * P->bits / 64 + 8;
        ulong GB = P->G >= 8 ? 1 : 8 / P->G; while (P->nG % GB) GB /= 2;      /* row groups per transpose block: 8 rows */
        double *tile = al4k(GB * P->tile_bytes);
        ulong rounding = (P->bits % 8 == 0) ? 4 : (P->bits % 4 == 0) ? 8 : 16;
        uint64_t myres = 0;
        rring_t rr; rr_init(&rr, lim * 8);
        wring_t ww; wr_init(&ww, P->st_bytes);
        p1gen_t gc = {P, X, xn, Rx, lim, 0};
        rring_t rrx[MAXADDS]; p1gen_t gcx[MAXADDS]; double *dt = nax ? al4k(P->np * P->M * sizeof(double)) : 0;
        for (int a = 0; a < nax; a++) { rr_init(&rrx[a], lim * 8); p1gen_t g = {P, ax[a], axn[a], Rx, lim, 0}; gcx[a] = g; }
        rcache_t rk = {0}; uint64_t rstep = rc ? r_powmod(rc->R[1], P->C * P->bits / 64, rc->p) : 0;   /* 2^(64 w0) from row to row */
        #pragma omp for schedule(dynamic, 1)
        for (ulong j = 0; j < P->nJ; j++)
        {
            gc.j = j; rr_start(&rr, (long)Rx8, p1_gen, &gc);
            for (int a = 0; a < nax; a++) { gcx[a].j = j; rr_start(&rrx[a], (long)Rx8, p1_gen, &gcx[a]); }
            uint64_t rpw = rc ? r_powmod(rc->R[1], j * P->M * P->bits / 64, rc->p) : 0;             /* row 0 of this column block */
            for (ulong r0 = 0; r0 < Rx; r0 += 8)
            {
                for (ulong k = 0; k < 8; k++)
                {
                    double *dk = d + k * P->np * P->M;
                    uint64_t pw = rpw; if (rc) rpw = r_mulmod(rpw, rstep, rc->p);                 /* 2^(64 w0) of this row */
                    size_t len; ulong *ab = (ulong *)rr_next(&rr, &len);
                    ulong stop = ((64 * lim - 33) / P->bits) & -rounding; if (stop > P->M) stop = P->M;
                    if (!len) memset(dk, 0, P->np * P->M * sizeof(double));
                    else {
                        ulong have = len / 8;
                        if (have < lim) memset(ab + have, 0, (lim - have) * 8);
                        if (rc) myres = r_addmod(myres, r_mulmod(resid_c(rc, ab, n_min(runl, have), &rk), pw, rc->p), rc->p);
                        P->to_ffts(P->ctx->ffts, dk, P->M, ab, lim, P->M, P->ctx->vec_two_pow_tab[n_cdiv(P->np, VEC_SZ) - 1],
                                   0, stop, stop, P->M);
                    }
                    rr_done(&rr);
                    for (int a = 0; a < nax; a++) {      /* [DISK] sums: the other addends' residues, added mod each prime */
                        size_t la; ulong *xa = (ulong *)rr_next(&rrx[a], &la);
                        if (la) {
                            ulong have = la / 8;
                            if (have < lim) memset(xa + have, 0, (lim - have) * 8);
                            if (rc) myres = r_addmod(myres, r_mulmod(resid_c(rc, xa, n_min(runl, have), &rk), pw, rc->p), rc->p);
                            P->to_ffts(P->ctx->ffts, dt, P->M, xa, lim, P->M, P->ctx->vec_two_pow_tab[n_cdiv(P->np, VEC_SZ) - 1],
                                       0, stop, stop, P->M);
                            for (ulong l = 0; l < P->np; l++) {
                                double pl = P->ctx->ffts[l].p; double *x = dk + l * P->M, *y = dt + l * P->M;
                                for (ulong m = 0; m < P->M; m++) x[m] = vec1d_reduce_pm1n_to_pmhn(x[m] + y[m], pl);
                            }
                        }
                        rr_done(&rrx[a]);
                    }
                    if (!len && !nax) continue;
                }
                for (ulong l = 0; l < P->np; l++)
                    for (ulong m0 = 0; m0 < P->M; m0 += 8)        /* 8 rows x 8 columns at a time */
                    {
                        const double *in[8]; double *out[8];
                        for (ulong k = 0; k < 8; k++) in[k] = d + (k * P->np + l) * P->M + m0;
                        for (ulong i = 0; i < 8; i++) out[i] = blk + (l * P->M + m0 + i) * colstride + r0;
                        tr8(out, in);
                    }
            }
            while (rr.con < rr.end) { rr_next(&rr, 0); rr_done(&rr); }    /* rows past Rx in the last group of 8 */
            for (int a = 0; a < nax; a++) while (rrx[a].con < rrx[a].end) { rr_next(&rrx[a], 0); rr_done(&rrx[a]); }
            for (ulong l = 0; l < P->np; l++)
                for (ulong m = 0; m < P->M; m++)
                    sd_fft_trunc(P->ctx->ffts + l, blk + (l * P->M + m) * colstride, P->l1, Rx, P->Rout);
            twist(P, blk, colstride, j * P->M, P->M, 0);
            ulong tw = P->tile_bytes / sizeof(double);
            for (ulong g0 = 0; g0 < P->nG; g0 += GB)
            {
                if (GB * P->G == 8)    /* 8 rows x 8 columns at a time: whole cache lines both ways */
                    for (ulong l = 0; l < P->np; l++)
                        for (ulong m0 = 0; m0 < P->M; m0 += 8)
                        {
                            const double *in[8]; double *out[8];
                            for (ulong i = 0; i < 8; i++) in[i] = blk + (l * P->M + m0 + i) * colstride + g0 * P->G;
                            for (ulong r = 0; r < 8; r++) out[r] = tile + (r / P->G) * tw + l * P->G * P->M + (r % P->G) * P->M + m0;
                            tr8(out, in);
                        }
                else
                for (ulong l = 0; l < P->np; l++)
                    for (ulong m = 0; m < P->M; m++)
                    {
                        const double *col = blk + (l * P->M + m) * colstride + g0 * P->G;
                        double *t = tile + l * P->G * P->M + m;
                        for (ulong gg = 0; gg < GB; gg++)
                            for (ulong s = 0; s < P->G; s++) t[gg * tw + s * P->M] = col[gg * P->G + s];
                    }
                for (ulong gg = 0; gg < GB; gg++)
                {
                    tile_pack(P, wr_slot(&ww), tile + gg * tw);
                    wr_go(&ww, S, ((g0 + gg) * P->nJ + j) * P->st_bytes, P->st_bytes);
                }
            }
        }
        if (rc) { _Pragma("omp critical") *racc = r_addmod(*racc, myres, rc->p); }
        rr_free(&rr); wr_free(&ww);
        for (int a = 0; a < nax; a++) rr_free(&rrx[a]);
        if (dt) flint_aligned_free(dt);
        free(blk); flint_aligned_free(d); flint_aligned_free(tile);
    }
}

/* pass 2 reads: row group g, both stores (t < nJ: SA, else SB) */
/* a row group's tiles are contiguous in the store: pass 2 moves K2 of them per request */
typedef struct { const plan_t *P; ooc_obj_t *SA, *SB; ulong g, K2; int only_b; } p2gen_t;
static void p2_gen(void *v, long t, iod_t *d)
{
    p2gen_t *c = v; const plan_t *P = c->P; ulong nb = P->nJ / c->K2;
    int side = c->only_b ? 1 : (ulong)t >= nb; ulong jb = c->only_b ? (ulong)t : (ulong)t % nb;
    d->o = side ? c->SB : c->SA; d->off = (c->g * P->nJ + jb * c->K2) * P->st_bytes; d->len = c->K2 * P->st_bytes;
}
static ulong p2_k2(const plan_t *P)
{
    ulong k = getenv("OOC_K2") ? (ulong)atoi(getenv("OOC_K2")) : 16;
    if (k < 1) k = 1; if (k > P->nJ) k = P->nJ; while (P->nJ % k) k--;
    return k;
}

/* pass 2: rows of SA (and SB, unless Bhat already holds B's full transform) */
static void pass2(const plan_t *P, ooc_obj_t *SA, ooc_obj_t *SB, int b_done, int nth)
{
    #pragma omp parallel num_threads(nth)
    {
        /* with B's transform cached (b_done) its tiles are not gathered into rows: after A's forward row transforms
           they stream through the ring and multiply into A's rows tile by tile, so pass 2 holds one row buffer */
        double *ra = bigbuf(P->np * P->G * P->C * sizeof(double));
        double *rb = b_done ? 0 : bigbuf(P->np * P->G * P->C * sizeof(double));
        double *bt = al4k(P->M * sizeof(double));
        ulong K2 = p2_k2(P), nb = P->nJ / K2; int nsl = IO_QD / (int)K2 > 2 ? IO_QD / (int)K2 : 2;
        rring_t rr; rr_init_n(&rr, K2 * P->st_bytes, nsl);
        wring_t ww; wr_init_n(&ww, K2 * P->st_bytes, nsl);
        p2gen_t gc = {P, SA, SB, 0, K2, 0};
        #pragma omp for schedule(dynamic, 1)
        for (ulong g = 0; g < P->nG; g++)
        {
            gc.g = g; rr_start(&rr, 2 * (long)nb, p2_gen, &gc);
            for (int side = 0; side < (b_done ? 1 : 2); side++)
            {
                double *rw = side ? rb : ra;
                for (ulong jb = 0; jb < nb; jb++)
                {
                    const unsigned char *src0 = rr_next(&rr, 0);
                    for (ulong jj = 0, j = jb * K2; jj < K2; jj++, j++)
                    {
                        const unsigned char *src = src0 + jj * P->st_bytes;
                        for (ulong l = 0; l < P->np; l++)
                            for (ulong s = 0; s < P->G; s++)
                                run_unpack(P, rw + (l * P->G + s) * P->C + j * P->M, l, s, src);
                    }
                    rr_done(&rr);
                }
            }
            if (b_done)
            {
                for (ulong l = 0; l < P->np; l++)
                    for (ulong s = 0; s < P->G; s++)
                        sd_fft_trunc(P->ctx->ffts + l, ra + (l * P->G + s) * P->C, P->l2, P->C, P->C);
                for (ulong jb = 0; jb < nb; jb++)                   /* B's tiles, as they arrive */
                {
                    const unsigned char *src0 = rr_next(&rr, 0);
                    for (ulong jj = 0, j = jb * K2; jj < K2; jj++, j++)
                        for (ulong l = 0; l < P->np; l++)
                        {
                            sd_fft_ctx_struct *Q = P->ctx->ffts + l;
                            vec8d n = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv);
                            for (ulong s = 0; s < P->G; s++)
                            {
                                run_unpack(P, bt, l, s, src0 + jj * P->st_bytes);
                                double *a = ra + (l * P->G + s) * P->C + j * P->M;
                                for (ulong k = 0; k < P->M; k += 8)
                                    vec8d_store(a + k, vec8d_mulmod(vec8d_load(a + k), vec8d_load(bt + k), n, ninv));
                            }
                        }
                    rr_done(&rr);
                }
                for (ulong l = 0; l < P->np; l++)
                    for (ulong s = 0; s < P->G; s++)
                        sd_ifft_trunc(P->ctx->ffts + l, ra + (l * P->G + s) * P->C, P->l2, P->C);
            }
            else
            for (ulong l = 0; l < P->np; l++)
            {
                sd_fft_ctx_struct *Q = P->ctx->ffts + l;
                vec8d n = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv), sc = vec8d_set_d(P->scale[l]);
                for (ulong s = 0; s < P->G; s++)
                {
                    double *a = ra + (l * P->G + s) * P->C, *b = rb + (l * P->G + s) * P->C;
                    sd_fft_trunc(Q, a, P->l2, P->C, P->C);
                    sd_fft_trunc(Q, b, P->l2, P->C, P->C);
                    for (ulong k = 0; k < P->C; k += 8)
                    {
                        vec8d x = vec8d_mulmod(vec8d_load(a + k), vec8d_load(b + k), n, ninv);
                        x = vec8d_mulmod(x, sc, n, ninv);
                        vec8d_store(a + k, x);
                    }
                    sd_ifft_trunc(Q, a, P->l2, P->C);
                }
            }
            for (ulong jb = 0; jb < nb; jb++)
            {
                unsigned char *dst0 = wr_slot(&ww);
                for (ulong jj = 0, j = jb * K2; jj < K2; jj++, j++)
                    for (ulong l = 0; l < P->np; l++)
                        for (ulong s = 0; s < P->G; s++)
                            run_pack(P, dst0 + jj * P->st_bytes, l, s, ra + (l * P->G + s) * P->C + j * P->M);
                wr_go(&ww, SA, (g * P->nJ + jb * K2) * P->st_bytes, K2 * P->st_bytes);
            }
        }
        rr_free(&rr); wr_free(&ww);
        free(ra); if (rb) free(rb); flint_aligned_free(bt);
    }
}

/* B's full transform (row ffts and the scale folded in) into SB in place: reuse across products */
static void pass2_b_only(const plan_t *P, ooc_obj_t *SB, int nth)
{
    #pragma omp parallel num_threads(nth)
    {
        double *rb = bigbuf(P->np * P->G * P->C * sizeof(double));
        ulong K2 = p2_k2(P), nb = P->nJ / K2; int nsl = IO_QD / (int)K2 > 2 ? IO_QD / (int)K2 : 2;
        rring_t rr; rr_init_n(&rr, K2 * P->st_bytes, nsl);
        wring_t ww; wr_init_n(&ww, K2 * P->st_bytes, nsl);
        p2gen_t gc = {P, 0, SB, 0, K2, 1};
        #pragma omp for schedule(dynamic, 1)
        for (ulong g = 0; g < P->nG; g++)
        {
            gc.g = g; rr_start(&rr, (long)nb, p2_gen, &gc);
            for (ulong jb = 0; jb < nb; jb++)
            {
                const unsigned char *src0 = rr_next(&rr, 0);
                for (ulong jj = 0, j = jb * K2; jj < K2; jj++, j++)
                    for (ulong l = 0; l < P->np; l++)
                        for (ulong s = 0; s < P->G; s++)
                            run_unpack(P, rb + (l * P->G + s) * P->C + j * P->M, l, s, src0 + jj * P->st_bytes);
                rr_done(&rr);
            }
            for (ulong l = 0; l < P->np; l++)
            {
                sd_fft_ctx_struct *Q = P->ctx->ffts + l;
                vec8d n = vec8d_set_d(Q->p), ninv = vec8d_set_d(Q->pinv), sc = vec8d_set_d(P->scale[l]);
                for (ulong s = 0; s < P->G; s++)
                {
                    double *b = rb + (l * P->G + s) * P->C;
                    sd_fft_trunc(Q, b, P->l2, P->C, P->C);
                    for (ulong k = 0; k < P->C; k += 8) vec8d_store(b + k, vec8d_mulmod(vec8d_load(b + k), sc, n, ninv));
                }
            }
            for (ulong jb = 0; jb < nb; jb++)
            {
                unsigned char *dst0 = wr_slot(&ww);
                for (ulong jj = 0, j = jb * K2; jj < K2; jj++, j++)
                    for (ulong l = 0; l < P->np; l++)
                        for (ulong s = 0; s < P->G; s++)
                            run_pack(P, dst0 + jj * P->st_bytes, l, s, rb + (l * P->G + s) * P->C + j * P->M);
                wr_go(&ww, SB, (g * P->nJ + jb * K2) * P->st_bytes, K2 * P->st_bytes);
            }
        }
        rr_free(&rr); wr_free(&ww);
        free(rb);
    }
}


/* ---------------------------------------------------------------- CRT by Garner's mixed radix
   fft_small's from_ffts forms each coefficient as sum_l X_l (P/p_l), np multi-limb products of n limbs, then reduces
   mod P. Garner gets the same integer (the coefficient is < P, so it is unique) from the plain residues
   x_l = X_l (P/p_l mod p_l): digits t_i = (...((x_i - t_0) p_0^-1 - t_1) p_1^-1 ... - t_(i-1)) p_(i-1)^-1 mod p_i
   (np(np-1)/2 modular products, done in doubles 8 coefficients at a time), then x = t_0 + p_0 (t_1 + p_1 (t_2 + ...))
   by Horner on limbs (~np^2/2 single-limb products), no reduction mod P. Bounds: FLINT's mulmod keeps products
   in (-4 n^2, 4 n^2) within (-7/4 n, 7/4 n); the inverses are kept in [-n/2, n/2], the digits in [0, n). */
typedef struct { int np; ulong n; ulong pu[8]; double p[8], pinv[8], cop[8], inv[8][8]; } garner_t;
static void garner_init(garner_t *G, const plan_t *P)
{
    mpn_ctx_struct *R = P->ctx; G->np = (int)P->np; G->n = R->crts[P->np - 1].coeff_len;
    for (int l = 0; l < G->np; l++)
    {
        sd_fft_ctx_struct *Q = R->ffts + l;
        G->pu[l] = Q->mod.n; G->p[l] = Q->p; G->pinv[l] = Q->pinv;
        ulong c = *crt_data_co_prime_red(R->crts + P->np - 1, l), cr; NMOD_RED(cr, c, Q->mod);
        G->cop[l] = vec1d_reduce_0n_to_pmhn((double)cr, Q->p);
    }
    for (int i = 0; i < G->np; i++) for (int j = 0; j < i; j++)
        G->inv[j][i] = vec1d_reduce_0n_to_pmhn((double)n_invmod(G->pu[j] % G->pu[i], G->pu[i]), G->p[i]);
}
/* digits of BLK_SZ coefficients: T[i*BLK_SZ + j] in [0, p_i), from the transform values of block I */
static void garner_digits(const garner_t *G, uint64_t *T, double *d, ulong dstride, ulong I)
{
    double t[8][BLK_SZ] __attribute__((aligned(64)));
    for (ulong j0 = 0; j0 < BLK_SZ; j0 += 8)
        for (int i = 0; i < G->np; i++)
        {
            vec8d n = vec8d_set_d(G->p[i]), ninv = vec8d_set_d(G->pinv[i]);
            const double *x = sd_fft_ctx_blk_index(d + i * dstride, I);
            vec8d a = vec8d_reduce_to_pm1n(vec8d_load(x + j0), n, ninv);
            a = vec8d_mulmod(a, vec8d_set_d(G->cop[i]), n, ninv);
            for (int j = 0; j < i; j++)
                a = vec8d_mulmod(vec8d_sub(a, vec8d_load(t[j] + j0)), vec8d_set_d(G->inv[j][i]), n, ninv);
            vec8d_store(t[i] + j0, vec8d_reduce_to_0n(a, n, ninv));
        }
    for (int i = 0; i < G->np; i++) for (ulong j = 0; j < BLK_SZ; j++) T[i * BLK_SZ + j] = d2u52(t[i][j]);
}
/* the coefficient from its digits: r[0..n) */
static inline void garner_value(const garner_t *G, const uint64_t *T, ulong j, ulong *r)
{
    int np = G->np; ulong len = 1;
    r[0] = T[(np - 1) * BLK_SZ + j];
    for (int i = np - 2; i >= 0; i--)
    {
        unsigned __int128 c = T[i * BLK_SZ + j];
        for (ulong k = 0; k < len; k++) { c += (unsigned __int128)r[k] * G->pu[i]; r[k] = (ulong)c; c >>= 64; }
        if (c) r[len++] = (ulong)c;
    }
    for (ulong k = len; k < G->n; k++) r[k] = 0;
}
static inline void add_limbs(ulong *z, const ulong *a, ulong k)          /* z[0..k) += a[0..k), carry out dropped (as FLINT's multi_add) */
{
    unsigned char c = 0; for (ulong i = 0; i < k; i++) c = _addcarry_ulong(c, z[i], a[i], &z[i]);
}
/* drop-in for fft_small's from_ffts as pass 3 calls it: start_easy 0, stop_easy = zlen, overhang given */
static void garner_from_ffts(const garner_t *G, ulong *z, ulong zn, ulong zlen, double *d, ulong dstride, ulong bits, ulong *overhang)
{
    ulong n = G->n, zn_stop = zlen * bits / 64; (void)zn;
    uint64_t T[8 * BLK_SZ];
    memset(z, 0, zn_stop * sizeof(ulong));
    for (ulong i = 0; i < n; i++) overhang[i] = 0;
    if (!zlen) return;
    ulong stop = zlen - BLK_SZ;
    for (ulong i = 0; i <= stop; i += BLK_SZ)
    {
        garner_digits(G, T, d, dstride, i / BLK_SZ);
        for (ulong j = 0; j < BLK_SZ; j++)
        {
            ulong r[10];
            garner_value(G, T, j, r);
            ulong toff = ((i + j) * bits) / FLINT_BITS, tshift = ((i + j) * bits) % FLINT_BITS, m = n;
            if (tshift) { r[n] = r[n - 1] >> (64 - tshift); for (ulong k = n; k >= 2; k--) r[k - 1] = (r[k - 1] << tshift) | (r[k - 2] >> (64 - tshift)); r[0] <<= tshift; m = n + 1; }
            if (i < stop || toff + m <= zn_stop) { add_limbs(z + toff, r, m); continue; }
            /* the last block: what passes zn_stop goes to the overhang (as fft_small) */
            if (!tshift) r[n] = 0;
            unsigned char cf = 0; ulong k = 0;
            for (; k < zn_stop - toff; k++) cf = _addcarry_ulong(cf, z[toff + k], r[k], &z[toff + k]);
            for (; k <= n; k++) cf = _addcarry_ulong(cf, overhang[k - (zn_stop - toff)], r[k], &overhang[k - (zn_stop - toff)]);
        }
    }
}

/* pass 3 reads: column block j3, tiles (jj, g) in that order */
/* one stream per thread over the column blocks it claims (shared counter), so the ring reads ahead into the next
   block while this one computes */
typedef struct { const plan_t *P; ooc_obj_t *SA; _Atomic ulong *next; ulong nJ3, per, claimed[8], nclaimed; rring_t *rr; } p3gen_t;
static void p3_gen(void *v, long t, iod_t *d)
{
    p3gen_t *c = v; const plan_t *P = c->P;
    ulong b = (ulong)t / c->per, w = (ulong)t % c->per;
    while (c->nclaimed <= b) { c->claimed[c->nclaimed % 8] = atomic_fetch_add(c->next, 1); c->nclaimed++; }
    ulong j3 = c->claimed[b % 8];
    d->o = c->SA; d->len = 0;
    if (j3 >= c->nJ3) { c->rr->end = t; return; }
    ulong jj = w / P->nG, g = w % P->nG, j = j3 * (P->M3 / P->M) + jj;
    d->off = (g * P->nJ + j) * P->st_bytes; d->len = P->st_bytes;
}


/* ---------------------------------------------------------------- pass 3 output without read-modify-writes
   Run k of the output is limbs [k runl, (k+1) runl) (k = r nJ3 + j3), written by whichever thread has column block
   j3. Its bytes are cut at page boundaries: the page holding the boundary B_k = (k+1) runl 8 with run k+1 is
   assembled in RAM from run k's tail and run k+1's head (an "edge page"), the overhang of run k (n limbs, landing
   at B_k) is added into it, and it is written once, whole; the rest of each run is whole pages written directly.
   So pass 3 issues no reads and the fix-up pass goes away. An edge page lives from the first of its two runs to
   the second, i.e. about (threads + 1) x R_out pages at a time (column blocks are taken in order). Overhangs that
   do not fit their edge page, and carries out of a page, are rare and done afterwards as before. */
typedef struct { unsigned char page[4096]; ooc_job_t job; } epage_t;
typedef struct {
    const plan_t *P; ooc_obj_t *Z; ulong *OH; ulong n, runl, K;          /* K: runs that hold output limbs */
    _Atomic(epage_t *) *pg; _Atomic unsigned char *cnt; unsigned char *slow, *cy; _Atomic long pend; _Atomic long live, peak; int force_slow;
} edge_t;
static void job_epage(ooc_job_t *j) { ooc_obj_rw(j->o, j->off, j->buf, 4096, 1); }
static int edge_ok(const plan_t *P, const ooc_obj_t *Z)
{
    ulong runl = P->M3 * P->bits / 64;
    return !getenv("OOC_RMW3") && Z->kind == 1 && Z->direct && Z->base % 4096 == 0 && runl * 8 >= 8192;
}
static void edge_init(edge_t *E, const plan_t *P, ooc_obj_t *Z, ulong *OH)
{
    memset(E, 0, sizeof *E);
    E->P = P; E->Z = Z; E->OH = OH; E->n = P->ctx->crts[P->np - 1].coeff_len; E->runl = P->M3 * P->bits / 64;
    E->K = n_cdiv(P->zn, E->runl); E->force_slow = getenv("OOC_EDGESLOW") != 0;
    E->pg = calloc(E->K + 1, sizeof *E->pg); E->cnt = calloc(E->K + 1, 1); E->slow = calloc(E->K + 1, 1); E->cy = calloc(E->K + 1, 1);
}
/* the edge page of boundary k: whole page with run k's tail and run k+1's head; add the overhang, write it */
static void edge_complete(edge_t *E, ulong k, epage_t *e)
{
    size_t B = (size_t)(k + 1) * E->runl * 8, pb = B & ~(size_t)4095;
    ulong *L = (ulong *)e->page, i0 = (B - pb) / 8, nl = 4096 / 8;
    const ulong *oh = E->OH + k * E->n;
    if (!E->slow[k])
    {
        unsigned char cf = flint_mpn_add_inplace_c(L + i0, E->n, (ulong *)oh, E->n, 0);
        for (ulong i = i0 + E->n; cf && i < nl; i++) cf = ++L[i] == 0;
        E->cy[k] = cf;                                  /* carry out of the page: after the pass */
    }
    e->job.fn = job_epage; e->job.o = E->Z; e->job.off = pb; e->job.buf = e->page; e->job.own = e; e->job.pend = &E->pend;
    atomic_fetch_sub(&E->live, 1);
    io_detach(&e->job);
}
static void edge_put(edge_t *E, ulong k, size_t off, const void *src, size_t len)
{
    epage_t *e = atomic_load(&E->pg[k]);
    if (!e)
    {
        epage_t *x = al4k(sizeof *x); memset(x->page, 0, 4096); memset(&x->job, 0, sizeof x->job);
        if (atomic_compare_exchange_strong(&E->pg[k], &e, x)) { e = x; long l = atomic_fetch_add(&E->live, 1) + 1; long pk = atomic_load(&E->peak); while (l > pk && !atomic_compare_exchange_weak(&E->peak, &pk, l)) ; }
        else flint_aligned_free(x);
    }
    if (len) memcpy(e->page + off, src, len);
    if (atomic_fetch_add_explicit(&E->cnt[k], 1, memory_order_acq_rel) == 1) edge_complete(E, k, e);
}
/* write run k (its limbs at zr, zr's address = (k runl 8) mod 4096 within an aligned buffer) */
static void edge_run(edge_t *E, wring_t *ww, ulong k, const ulong *zr)
{
    const plan_t *P = E->P; size_t s = (size_t)k * E->runl * 8, e = (size_t)n_min((k + 1) * E->runl, P->zn) * 8;
    const unsigned char *b = (const unsigned char *)zr;          /* byte x of Z is b[x - s] */
    size_t i0 = 0, i1 = e;
    if (k >= 1)                                                  /* head into edge page k-1 (and does k-1's overhang fit it?) */
    {
        size_t pb = s & ~(size_t)4095, pe = pb + 4096, h1 = e < pe ? e : pe;      /* the page holding B_(k-1) = s */
        if (s + E->n * 8 > h1 || E->force_slow) E->slow[k - 1] = 1;      /* force_slow: test hook OOC_EDGESLOW */               /* set before the page can complete: we hold one of its two pieces */
        edge_put(E, k - 1, s - pb, b, h1 - s);
        i0 = pe;
    }
    if (k + 1 < E->K) i1 = e & ~(size_t)4095;                  /* the tail goes to edge page k */
    if (i1 > i0) wr_go_at(ww, E->Z, i0, (void *)(b + (i0 - s)), i1 - i0);
    else wr_go_at(ww, E->Z, 0, 0, 0);                            /* keep the ring's slot order: an empty write */
    if (k + 1 < E->K) { size_t pb = e & ~(size_t)4095; edge_put(E, k, 0, b + (pb - s), e - pb); }
}

/* pass 3: columns back to coefficients, CRT, main parts into Z, overhangs into OH */
static void pass3(const plan_t *P, ooc_obj_t *SA, ooc_obj_t *Z, ulong *OH, int nth, const resid_t *rc, uint64_t *racc, edge_t *E)
{
    ulong colstride = P->R, n = P->ctx->crts[P->np - 1].coeff_len, nJ3 = P->C / P->M3;
    ulong runl = P->M3 * P->bits / 64;
    _Atomic ulong next = 0;
    /* Garner measured slower than fft_small's CRT on Graviton4 (pass 3 +7%, session 5): opt-in, OOC_GARNER=1 */
    garner_t GR; garner_init(&GR, P); int usegar = getenv("OOC_GARNER") && P->np <= 8;
    #pragma omp parallel num_threads(nth)
    {
        double *blk = bigbuf(P->np * P->M3 * colstride * sizeof(double));
        double *d = al4k(8 * P->np * P->M3 * sizeof(double));
        ulong GB = P->G >= 8 ? 1 : 8 / P->G; while (P->nG % GB) GB /= 2;      /* row groups per transpose block: 8 rows */
        ulong tw = P->tile_bytes / sizeof(double);
        double *tile = al4k(GB * P->tile_bytes);
        /* read-ahead: one sub-block (nG tiles) deep, so a sub-block's tiles arrive while the one before computes */
        /* deeper (OOC_QD3=nG) measured no faster on 2 drives and costs RAM, so the default is the usual depth */
        int depth = getenv("OOC_QD3") ? atoi(getenv("OOC_QD3")) : IO_QD;
        rring_t rr; rr_init_n(&rr, P->st_bytes, depth);
        wring_t ww; wr_init(&ww, (runl + n + 8) * sizeof(ulong) + 4096);
        p3gen_t gc = {P, SA, &next, nJ3, P->M3 / P->M * P->nG, {0}, 0, &rr};
        uint64_t myres = 0;
        rcache_t rkz = {0}, rko = {0};
        uint64_t rstep = rc ? r_powmod(rc->R[1], nJ3 * runl, rc->p) : 0, rrun = rc ? r_powmod(rc->R[1], runl, rc->p) : 0;   /* next row's run; the overhang's shift */
        rr_start(&rr, LONG_MAX, p3_gen, &gc);
        for (ulong bi = 0;; bi++)
        {
            if (rr.con >= rr.end) break;                       /* no block left for this thread */
            ulong j3 = gc.claimed[bi % 8];
            for (ulong jj = 0; jj < P->M3 / P->M; jj++)
            {
                for (ulong g0 = 0; g0 < P->nG; g0 += GB)
                {
                    for (ulong gg = 0; gg < GB; gg++) { tile_unpack(P, tile + gg * tw, rr_next(&rr, 0)); rr_done(&rr); }
                    if (GB * P->G == 8)
                        for (ulong l = 0; l < P->np; l++)
                            for (ulong m0 = 0; m0 < P->M; m0 += 8)
                            {
                                const double *in[8]; double *out[8];
                                for (ulong r = 0; r < 8; r++) in[r] = tile + (r / P->G) * tw + l * P->G * P->M + (r % P->G) * P->M + m0;
                                for (ulong i = 0; i < 8; i++) out[i] = blk + (l * P->M3 + jj * P->M + m0 + i) * colstride + g0 * P->G;
                                tr8(out, in);
                            }
                    else
                    for (ulong l = 0; l < P->np; l++)
                        for (ulong m = 0; m < P->M; m++)
                        {
                            double *col = blk + (l * P->M3 + jj * P->M + m) * colstride + g0 * P->G;
                            const double *t = tile + l * P->G * P->M + m;
                            for (ulong gg = 0; gg < GB; gg++)
                                for (ulong s = 0; s < P->G; s++) col[gg * P->G + s] = t[gg * tw + s * P->M];
                        }
                }
                /* this sub-block's columns are complete: untwist and inverse column transforms now, while the ring
                   reads the next sub-block */
                twist_ld(P, blk + jj * P->M * colstride, colstride, P->M3, j3 * P->M3 + jj * P->M, P->M, 1);
                for (ulong l = 0; l < P->np; l++)
                    for (ulong m = jj * P->M; m < (jj + 1) * P->M; m++)
                        sd_ifft_trunc(P->ctx->ffts + l, blk + (l * P->M3 + m) * colstride, P->l1, P->Rout);
            }
            uint64_t rpw = rc ? r_powmod(rc->R[1], j3 * runl, rc->p) : 0;     /* 2^(64 w0) of run (r = 0, j3) */
            for (ulong r0 = 0; r0 < P->Rout; r0 += 8)
            {
                if (r0 * P->C + j3 * P->M3 >= P->zlen) break;
                for (ulong l = 0; l < P->np; l++)
                    for (ulong m0 = 0; m0 < P->M3; m0 += 8)       /* 8 columns x 8 rows at a time */
                    {
                        const double *in[8]; double *out[8];
                        for (ulong i = 0; i < 8; i++) in[i] = blk + (l * P->M3 + m0 + i) * colstride + r0;
                        for (ulong k = 0; k < 8; k++) out[k] = d + (k * P->np + l) * P->M3 + m0;
                        tr8(out, in);
                    }
                for (ulong k = 0; k < 8; k++)
                {
                    ulong r = r0 + k, c0 = r * P->C + j3 * P->M3;
                    if (c0 >= P->zlen) break;
                    ulong w0 = c0 * P->bits / 64;
                    ulong *oh = OH + (r * nJ3 + j3) * n;
                    ulong *zr = (ulong *)wr_slot(&ww);
                    if (E) zr += (w0 * 8 % 4096) / 8;             /* so that page boundaries of Z fall on page boundaries of the buffer */
                    if (usegar) garner_from_ffts(&GR, zr, runl, P->M3, d + k * P->np * P->M3, P->M3, P->bits, oh);
                    else P->from_ffts(zr, runl, P->M3, P->ctx->ffts, d + k * P->np * P->M3, P->M3, P->ctx->crts, P->bits, 0, P->M3, oh);
                    if (OOC_FAULT == 1 && r == 1 && j3 == 0) zr[3] ^= 1ull << 17;      /* test hook: one flipped bit */
                    if (OOC_FAULT == 2 && !P->nofault && r == 0 && j3 == 0) zr[0] ^= 1;   /* test hook: the lowest limb */
                    if (rc) {      /* value written here plus the overhang that will land at the next run */
                        uint64_t v = r_mulmod(resid_c(rc, oh, n, &rko), rrun, rc->p);
                        if (w0 < P->zn) v = r_addmod(v, resid_c(rc, zr, n_min(runl, P->zn - w0), &rkz), rc->p);
                        myres = r_addmod(myres, r_mulmod(v, rpw, rc->p), rc->p);
                        rpw = r_mulmod(rpw, rstep, rc->p);
                    }
                    if (w0 < P->zn) { if (E) edge_run(E, &ww, r * nJ3 + j3, zr); else wr_go(&ww, Z, w0 * 8, n_min(runl, P->zn - w0) * 8); }
                }
            }
        }
        if (rc) { _Pragma("omp critical") *racc = r_addmod(*racc, myres, rc->p); }
        rr_free(&rr); wr_free(&ww);
        free(blk); flint_aligned_free(d); flint_aligned_free(tile);
    }
}

/* add each run's overhang (n limbs) into the start of the next run with a small read-modify-write at the run
   boundary, in chunks of runs on the I/O pool (the page locks in ooc_obj_rw serialise RMWs of a shared page).
   Carries past the n limbs are rare (they need a run of all-ones limbs); they are collected and propagated
   afterwards, one at a time. Run k covers coefficients [k M3, (k+1) M3) = limbs [k runl, (k+1) runl); its
   overhang lands at (k+1) runl. */
typedef struct { const plan_t *P; ooc_obj_t *Z; const ulong *OH; unsigned char *cy; ulong n, runl; } fixctx_t;
static void fixup_runs(ooc_job_t *jb)
{
    fixctx_t *c = jb->ctx; const plan_t *P = c->P; ulong n = c->n, t[64];
    for (ulong k = jb->a0; k < jb->a1; k++)
    {
        const ulong *oh = c->OH + k * n; ulong at = (k + 1) * c->runl, i;
        for (i = 0; i < n && !oh[i]; i++) ;
        if (i == n) continue;
        if (at >= P->zn) { fprintf(stderr, "ooc fixup: product overflowed its %lu limbs\n", P->zn); exit(1); }
        ulong len = n_min(n, P->zn - at);
        ooc_obj_rw(c->Z, at * 8, t, len * 8, 0);
        unsigned char cf = flint_mpn_add_inplace_c(t, len, (ulong *)oh, len, 0);
        for (ulong j = len; j < n; j++) if (oh[j]) { fprintf(stderr, "ooc fixup: overhang past the end\n"); exit(1); }
        ooc_obj_rw(c->Z, at * 8, t, len * 8, 1);
        c->cy[k] = cf;
    }
}
/* after pass 3 with edge pages: wait for the page writes; the rare overhangs that did not fit their page (old
   RMW path), carries out of a page, and the check that no overhang lands past the end */
static void edge_finish(edge_t *E)
{
    const plan_t *P = E->P; struct timespec ts = {0, 50000};
    while (atomic_load(&E->pend) > 0) nanosleep(&ts, 0);
    for (ulong k = 0; k + 1 < E->K; k++) if (atomic_load(&E->cnt[k]) != 2) { fprintf(stderr, "ooc pass 3: edge page %lu has %d pieces\n", k, (int)E->cnt[k]); exit(1); }
    ulong nruns = n_cdiv(P->zlen, P->M3); fixctx_t c = {P, E->Z, E->OH, E->cy, E->n, E->runl};
    for (ulong k = 0; k < nruns; k++)
    {
        if (k + 1 < E->K && !E->slow[k]) continue;
        unsigned char save = 0; ooc_job_t jb = {0}; jb.ctx = &c; jb.a0 = k; jb.a1 = k + 1;
        if (k + 1 < E->K) { save = E->cy[k]; E->cy[k] = 0; }
        fixup_runs(&jb);                                 /* also stops with an error if an overhang lands past the end */
        if (k + 1 < E->K && E->cy[k]) { E->cy[k] = 0; ulong pos = (k + 1) * E->runl + E->n, t;   /* carry past the n limbs */
            for (;; pos++) { if (pos >= P->zn) { fprintf(stderr, "ooc fixup: carry past the end\n"); exit(1); }
                             ooc_obj_rw(E->Z, pos * 8, &t, 8, 0); t++; ooc_obj_rw(E->Z, pos * 8, &t, 8, 1); if (t) break; } }
        if (k + 1 < E->K) E->cy[k] = save;
    }
    for (ulong k = 0; k + 1 < E->K; k++) if (E->cy[k])      /* carry out of an edge page */
    {
        size_t B = (size_t)(k + 1) * E->runl * 8; ulong pos = ((B & ~(size_t)4095) + 4096) / 8, t;
        for (;; pos++) { if (pos >= P->zn) { fprintf(stderr, "ooc fixup: carry past the end\n"); exit(1); }
                         ooc_obj_rw(E->Z, pos * 8, &t, 8, 0); t++; ooc_obj_rw(E->Z, pos * 8, &t, 8, 1); if (t) break; }
    }
    free(E->pg); free((void *)E->cnt); free(E->slow); free(E->cy);
}
static void fixup(const plan_t *P, ooc_obj_t *Z, const ulong *OH, int nth)
{
    ulong n = P->ctx->crts[P->np - 1].coeff_len, runl = P->M3 * P->bits / 64;
    ulong nruns = n_cdiv(P->zlen, P->M3);
    unsigned char *cy = calloc(nruns + 1, 1);
    fixctx_t c = {P, Z, OH, cy, n, runl};
    pthread_once(&IO_ONCE, io_init);
    if (IO_NTH > 0 && Z->kind != 0)
    {
        ulong ch = 256, nj = n_cdiv(nruns, ch);
        ooc_job_t *jb = calloc(nj, sizeof *jb);
        for (ulong i = 0; i < nj; i++) { jb[i].fn = fixup_runs; jb[i].ctx = &c; jb[i].a0 = i * ch; jb[i].a1 = n_min(nruns, (i + 1) * ch); jb[i].o = 0; io_submit(&jb[i]); }
        for (ulong i = 0; i < nj; i++) io_wait(&jb[i]);
        free(jb);
    }
    else
    {
        #pragma omp parallel for num_threads(nth) schedule(static, 1)
        for (ulong i = 0; i < n_cdiv(nruns, 256); i++)
        {
            ooc_job_t jb = {0}; jb.ctx = &c; jb.a0 = i * 256; jb.a1 = n_min(nruns, (i + 1) * 256);
            fixup_runs(&jb);
        }
    }
    for (ulong k = 0; k < nruns; k++) if (cy[k])
    {
        ulong pos = (k + 1) * runl + n, t;
        for (;; pos++)
        {
            if (pos >= P->zn) { fprintf(stderr, "ooc fixup: carry past the end\n"); exit(1); }
            ooc_obj_rw(Z, pos * 8, &t, 8, 0); t++; ooc_obj_rw(Z, pos * 8, &t, 8, 1);
            if (t) break;
        }
    }
    free(cy);
}

int ooc_plan_info(unsigned long an, unsigned long bn, const ooc_cfg_t *cfg, ooc_stats_t *st)
{
    plan_t P;
    if (!plan_init(&P, an, bn, cfg)) return 0;
    st->np = P.np; st->bits = P.bits; st->l1 = P.l1; st->l2 = P.l2; st->Rout = P.Rout;
    st->store_bytes = 2 * (size_t)P.nG * P.nJ * P.st_bytes;
    plan_clear(&P);
    return 1;
}

/* Limits, checked from first principles rather than trusting plan_init's own guards:
   - transform length 2^(l1+l2) <= 2^v for every prime used, v = its 2-adic order (roots of unity exist);
   - CRT headroom: each product coefficient is a sum of min(alen, blen) terms below 2^(2 bits), so
     log2(prod of the np primes) - 2 bits - log2(min(alen, blen)) > 0 (no wraparound); also FLINT's exact bn bound;
   - index arithmetic in ulong/size_t: coefficient index x bits < 2^64 (limb offsets in pass 1/3), tile index x
     tile bytes and every byte offset < 2^63 (off_t), limb counts x 8 < 2^63;
   - sub-transform depths below FLINT's twiddle tables (SD_FFT_CTX_W2TAB_SIZE);
   - per-thread buffers (pass 1, 2, 3) against cfg->mem, at most 2x over (the tile shape has floors). */
int ooc_plan_limits(ulong an, ulong bn, const ooc_cfg_t *cfg, ooc_limits_t *L, char *why, size_t wl)
{
    memset(L, 0, sizeof *L); why[0] = 0;
    mpn_ctx_struct *R = hp_ctx();
    ulong np, bits; to_ffts_func tf;
    ulong kf = ooc_kf(cfg);
    if (!hp_pick(R, an * kf, bn * kf, &np, &bits, &tf, 0) || !tf) { snprintf(why, wl, "no CRT profile for min(an,bn) = %lu limbs", n_min(an, bn)); return 0; }
    L->np = np; L->bits = bits;
    L->alen = n_cdiv(64 * an, bits); L->blen = n_cdiv(64 * bn, bits);
    ulong zlen = L->alen + L->blen - 1;
    L->Lt = n_max(n_clog2(zlen), 2 * LG_BLK_SZ);
    L->adic = 64; L->prod_bits = 0;
    for (ulong l = 0; l < np; l++)
    {
        ulong v = n_trailing_zeros(R->ffts[l].mod.n - 1); if (v < L->adic) L->adic = v;
        L->prod_bits += log2((double)R->ffts[l].mod.n);
    }
    L->headroom_bits = L->prod_bits - 2.0 * bits - log2((double)n_min(L->alen, L->blen)) - log2((double)kf);
    if (L->Lt > L->adic) { snprintf(why, wl, "transform length 2^%lu > 2-adic order %lu of a prime", L->Lt, L->adic); return -1; }
    if (!(L->headroom_bits > 0)) { snprintf(why, wl, "CRT headroom %.2f bits", L->headroom_bits); return -1; }
    for (ulong i = 0; i < R->profiles_size; i++)
        if (R->profiles[i].np == np && R->profiles[i].bits == bits && n_min(an, bn) > R->profiles[i].bn_bound)
        { snprintf(why, wl, "min(an,bn) above FLINT's bn bound %lu", R->profiles[i].bn_bound); return -1; }
    plan_t P;
    if (!plan_init(&P, an, bn, cfg)) { snprintf(why, wl, "plan_init refused"); return 0; }
    L->l1 = P.l1; L->l2 = P.l2; L->R = P.R; L->C = P.C; L->M = P.M; L->G = P.G; L->M3 = P.M3; L->Rout = P.Rout;
    ulong n = P.ctx->crts[P.np - 1].coeff_len, nJ3 = P.C / P.M3;
    L->tiles = (size_t)P.nG * P.nJ; L->tile_bytes = P.tile_bytes;     /* tile_bytes: a tile in RAM (the engine keeps it >= 256 KB); on disk it is st_bytes */
    L->store_bytes = 2 * L->tiles * P.st_bytes;
    L->oh_bytes = (size_t)P.Rout * nJ3 * n * 8;
    size_t e = P.np * sizeof(double);
    size_t t1 = e * P.M * P.R, t2 = (cfg->bhat ? 1 : 2) * e * P.G * P.C, t3 = e * P.M3 * P.R;   /* cached transform: B streams in pass 2 */
    L->thread_bytes = t1 > t2 ? (t1 > t3 ? t1 : t3) : (t2 > t3 ? t2 : t3);
    pthread_once(&IO_ONCE, io_init);
    L->thread_bytes += ring_bytes(n_max(P.st_bytes, (P.M3 * P.bits / 64 + n + 8) * 8));   /* read-ahead and write-behind slots */
    if (getenv("OOC_QD3")) { size_t t3r = (size_t)atoi(getenv("OOC_QD3")) * P.st_bytes;     /* a deeper pass-3 ring */
      if (t3 + t3r > L->thread_bytes) L->thread_bytes = t3 + t3r + ring_bytes((P.M3 * P.bits / 64 + n + 8) * 8) / 2; }
    L->idx_bits = log2((double)P.R * (double)P.C) + log2((double)P.bits);
    plan_clear(&P);
    double lim63 = 9.2e18;
    if (L->idx_bits >= 64) { snprintf(why, wl, "coefficient index x bits %.1f bits", L->idx_bits); return -1; }
    if ((double)L->tiles * P.st_bytes >= lim63 || (double)(an + bn + 8) * 8 >= lim63) { snprintf(why, wl, "byte offsets past 2^63"); return -1; }
    if (n_max(L->l1, L->l2) >= SD_FFT_CTX_W2TAB_SIZE) { snprintf(why, wl, "sub-transform depth %lu", n_max(L->l1, L->l2)); return -1; }
    if (cfg->mem && L->thread_bytes > 2 * cfg->mem) { snprintf(why, wl, "per-thread buffers %.1f GB > 2 x %.1f GB", L->thread_bytes / 1e9, cfg->mem / 1e9); return -1; }
    return 1;
}

/* bytes an object moved to or from the drives (RAM objects: none) */
static size_t dio(const ooc_obj_t *o) { return o->kind == 0 ? 0 : ooc_obj_read_bytes(o) + ooc_obj_write_bytes(o); }

/* a transform store of 'bytes': as much as *ram allows in RAM (whole tiles), the rest from tmp (disk) */
static ooc_obj_t *mkstore(const plan_t *P, ooc_tmp_t *tmp, const char *name, size_t bytes, size_t *ram, size_t *ramb, size_t *diskb)
{
    size_t r = *ram >= bytes ? bytes : *ram / P->st_bytes * P->st_bytes;
    *ram -= r; *ramb += r; *diskb += bytes - r;
    if (r == bytes) return ooc_obj_ram(bytes);
    if (!r) return tmp->make(tmp, name, bytes);
    return ooc_obj_hybrid(bytes, r, tmp->make(tmp, name, bytes - r));
}

int ooc_mul(ooc_obj_t *Z, ooc_obj_t *A, ulong an, ooc_obj_t *B, ulong bn, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, ooc_stats_t *st)
{
    plan_t P;
    if (!plan_init(&P, an, bn, cfg)) return 0;
    int nth = cfg->threads ? cfg->threads : omp_get_max_threads();
    size_t sbytes = (size_t)P.nG * P.nJ * P.st_bytes, ram = cfg->ram, rb0 = 0, db0 = 0;
    ooc_obj_t *SA = mkstore(&P, tmp, "sa", sbytes, &ram, &rb0, &db0), *SB = mkstore(&P, tmp, "sb", sbytes, &ram, &rb0, &db0);
    ulong n = P.ctx->crts[P.np - 1].coeff_len, nJ3 = P.C / P.M3;
    ulong *OH = calloc((size_t)P.Rout * nJ3 * n, 8);
    resid_t RC, *rc = 0; uint64_t ra = 0, rb = 0, rz = 0;
    if (cfg->prime) { resid_init(&RC, cfg->prime); rc = &RC; }
    double t0 = ooc_now();
    if (OOC_IOPASS < 0) OOC_IOPASS = getenv("OOC_IOPASS") != 0;
    ioh_t h0, h1, h2, h3; ioh_snap(&h0);
    pass1(&P, A, cfg->a0n && cfg->a0n < an ? cfg->a0n : an, P.Ra, SA, nth, rc, &ra, cfg->adds, cfg->addn, cfg->nadd);
    pass1(&P, B, bn, P.Rb, SB, nth, rc, &rb, 0, 0, 0);
    double t1 = ooc_now(); ioh_snap(&h1);
    pass2(&P, SA, SB, 0, nth);
    double t2 = ooc_now(); ioh_snap(&h2);
    edge_t E, *Ep = edge_ok(&P, Z) ? &E : 0; if (Ep) edge_init(Ep, &P, Z, OH);
    pass3(&P, SA, Z, OH, nth, rc, &rz, Ep);
    double t3 = ooc_now(); ioh_snap(&h3);
    if (OOC_IOPASS) { ioh_print("pass 1", &h0, &h1); ioh_print("pass 2", &h1, &h2); ioh_print("pass 3", &h2, &h3); }
    if (Ep) edge_finish(Ep); else fixup(&P, Z, OH, nth);
    double t4 = ooc_now();
    int ok = !rc || r_mulmod(ra, rb, rc->p) == rz;
    if (st)
    {
        st->ra = ra; st->rb = rb; st->rz = rz; st->checked = rc != 0; st->check_ok = ok;
        st->np = P.np; st->bits = P.bits; st->l1 = P.l1; st->l2 = P.l2; st->Rout = P.Rout;
        st->t_pass1 = t1 - t0; st->t_pass2 = t2 - t1; st->t_pass3 = t3 - t2; st->t_fixup = t4 - t3;
        st->store_bytes = 2 * sbytes; st->ram_bytes = rb0; st->disk_bytes = db0;
        st->io_bytes = dio(SA) + dio(SB) + dio(A) + dio(B) + dio(Z);
    }
    free(OH); ooc_obj_free(SA); ooc_obj_free(SB); plan_clear(&P);
    if (!ok) { fprintf(stderr, "ooc_mul: RESIDUE CHECK FAILED (an=%lu bn=%lu p=%lu)\n", an, bn, (ulong)cfg->prime); return -1; }
    return 1;
}

/* ---------------------------------------------------------------- cached transform of B
   For a fixed B (a power of 3 at one depth) multiplied by many A's of at most an_max limbs: the plan is made for
   an_max x bn, B's transform (passes 1 and 2, scale folded in) is kept in its own store, and each product does
   only A's pass 1, the pointwise pass and pass 3. Saves B's pass 1 and B's row transforms per product. */
struct ooc_bhat { plan_t P; ooc_obj_t *SB; uint64_t rb; ulong bn, an_max; unsigned long prime; ulong kf;
                  int pbp; ulong pbp_l1, pbp_l2, pbp_Rb, pbp_Rout_max; size_t pbp_row_pbytes, pbp_pbytes; };

#include "ooc_pbp.c"

ooc_bhat_t *ooc_bhat_new(ooc_obj_t *B, ulong bn, ulong an_max, ooc_tmp_t *tmp, const ooc_cfg_t *cfg)
{
    ooc_bhat_t *H = calloc(1, sizeof *H);
    if (!plan_init(&H->P, an_max, bn, cfg)) { free(H); return NULL; }
    if (opbp_bhat_build(H, B, bn, an_max, tmp, cfg)) return H;
    int nth = cfg->threads ? cfg->threads : omp_get_max_threads();
    size_t sbytes = (size_t)H->P.nG * H->P.nJ * H->P.st_bytes;
    H->SB = tmp->make(tmp, "sbhat", sbytes);
    resid_t RC, *rc = 0; uint64_t rb = 0;
    if (cfg->prime) { resid_init(&RC, cfg->prime); rc = &RC; }
    pass1(&H->P, B, bn, H->P.Rb, H->SB, nth, rc, &rb, 0, 0, 0);
    pass2_b_only(&H->P, H->SB, nth);
    H->rb = rb; H->bn = bn; H->an_max = an_max; H->prime = cfg->prime; H->kf = ooc_kf(cfg);
    return H;
}
size_t ooc_bhat_bytes(const ooc_bhat_t *H) { return H->pbp ? H->P.np * H->pbp_pbytes : (size_t)H->P.nG * H->P.nJ * H->P.st_bytes; }
void ooc_bhat_free(ooc_bhat_t *H) { if (!H) return; ooc_obj_free(H->SB); plan_clear(&H->P); free(H); }

int ooc_mul_bhat(ooc_obj_t *Z, ooc_obj_t *A, ulong an, ooc_bhat_t *H, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, ooc_stats_t *st)
{
    if (an > H->an_max || !an) return 0;
    if (ooc_kf(cfg) > H->kf) return 0;                /* [DISK] sums: more addends than its CRT headroom was built for */
    if (H->pbp) return opbp_mul_bhat(Z, A, an, H, tmp, cfg, st);
    plan_t P = H->P;                                  /* same transform domain, smaller A */
    P.nofault = cfg->nofault;
    P.an = an; P.alen = n_cdiv(64 * an, P.bits); P.zlen = P.alen + P.blen - 1; P.zn = an + P.bn;
    P.Ra = n_round_up(n_cdiv(P.alen, P.C), BLK_SZ); if (P.Ra > P.R) P.Ra = P.R;
    /* only the rows this product needs: the truncated transform's first Rout rows are a prefix of the cached
       transform's rows (tile store row groups g < nG), so A's transform, the pointwise pass and pass 3 stop there
       (the cache is sized for an_max, which the engine sets to 1.585 K against q of 0.29 K .. K) */
    { ulong ro = n_round_up(n_cdiv(P.zlen, P.C), BLK_SZ); if (ro > P.R) ro = P.R; ro = n_round_up(ro, P.G);
      if (!getenv("OOC_FULLROWS") && ro < P.Rout) { P.Rout = ro; P.nG = P.Rout / P.G; } }
    int nth = cfg->threads ? cfg->threads : omp_get_max_threads();
    size_t sbytes = (size_t)P.nG * P.nJ * P.st_bytes, ram = cfg->ram, rb0 = 0, db0 = 0;
    ooc_obj_t *SA = mkstore(&P, tmp, "sa", sbytes, &ram, &rb0, &db0);
    ulong n = P.ctx->crts[P.np - 1].coeff_len, nJ3 = P.C / P.M3;
    ulong *OH = calloc((size_t)P.Rout * nJ3 * n, 8);
    resid_t RC, *rc = 0; uint64_t ra = 0, rz = 0;
    if (H->prime) { resid_init(&RC, H->prime); rc = &RC; }
    double t0 = ooc_now();
    if (OOC_IOPASS < 0) OOC_IOPASS = getenv("OOC_IOPASS") != 0;
    ioh_t h0, h1, h2, h3; ioh_snap(&h0);
    pass1(&P, A, cfg->a0n && cfg->a0n < an ? cfg->a0n : an, P.Ra, SA, nth, rc, &ra, cfg->adds, cfg->addn, cfg->nadd);
    double t1 = ooc_now(); ioh_snap(&h1);
    size_t rd_sb0 = ooc_obj_read_bytes(H->SB);
    pass2(&P, SA, H->SB, 1, nth);
    double t2 = ooc_now(); ioh_snap(&h2);
    edge_t E, *Ep = edge_ok(&P, Z) ? &E : 0; if (Ep) edge_init(Ep, &P, Z, OH);
    pass3(&P, SA, Z, OH, nth, rc, &rz, Ep);
    double t3 = ooc_now(); ioh_snap(&h3);
    if (OOC_IOPASS) { ioh_print("pass 1", &h0, &h1); ioh_print("pass 2", &h1, &h2); ioh_print("pass 3", &h2, &h3); }
    if (Ep) edge_finish(Ep); else fixup(&P, Z, OH, nth);
    double t4 = ooc_now();
    int ok = !rc || r_mulmod(ra, H->rb, rc->p) == rz;
    if (st)
    {
        st->ra = ra; st->rb = H->rb; st->rz = rz; st->checked = rc != 0; st->check_ok = ok;
        st->np = P.np; st->bits = P.bits; st->l1 = P.l1; st->l2 = P.l2; st->Rout = P.Rout;
        st->t_pass1 = t1 - t0; st->t_pass2 = t2 - t1; st->t_pass3 = t3 - t2; st->t_fixup = t4 - t3;
        st->store_bytes = sbytes; st->ram_bytes = rb0; st->disk_bytes = db0;
        st->io_bytes = dio(SA) + dio(A) + dio(Z)
                     + (H->SB->kind == 0 ? 0 : ooc_obj_read_bytes(H->SB) - rd_sb0);     /* B's transform read once in pass 2 (its disk part) */
    }
    free(OH); ooc_obj_free(SA);
    if (!ok) { fprintf(stderr, "ooc_mul_bhat: RESIDUE CHECK FAILED (an=%lu bn=%lu)\n", an, P.bn); return -1; }
    return 1;
}
