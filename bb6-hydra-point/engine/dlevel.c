// dlevel.c (included by hydra.c): the disk level of the recursion.
// Depths whose K exceeds RAMK limbs ("disk depths", 0..DD-1) keep their numbers in striped files ("dnums") on the
// directories given with -D. A disk node does what A() does, with ooc_mul for the product (on its own thread,
// concurrent with the subtree), streamed adds and loads; the deepest disk node's B() runs entirely in RAM through
// the in-RAM engine. Every dnum is write-once, named by its node path, and carries a residue mod a 61-bit prime
// that is recorded when it is written and checked whenever it is read in full.
#include <omp.h>

typedef struct dnum_s { char name[64]; ooc_obj_t *o; size_t n, cap; uint64_t res; size_t trunc; } dnum_t;   // trunc: stored mod 2^(64 trunc) (0 = exact)
#define RNONE UINT64_MAX            /* residue not checkable (truncated reads) */
typedef struct { dnum_t *d; size_t off, n; } dview_t;        // limbs [off, off + n) of d

static const char *DIRS[64]; static int NDIRS; static int DIRECT = 1; static size_t STRIPE = 4u << 20;
static uint64_t RAMK = UINT64_MAX;   // K above which a depth is a disk depth
// DD (number of disk depths) is declared in hydra.c, before mark()
static int OOCTH = 0;                // threads per disk product (0: auto)
static size_t OOCMEM = (size_t)4 << 30;   // per-thread buffer budget of a disk product (-X GB)
static double DSTAT_MUL, DSTAT_ADD, DSTAT_IO, DSTAT_ADDB, DSTAT_ADDT; static size_t DSTAT_NMUL, DSTAT_BYTES;
static pthread_mutex_t DLOCK = PTHREAD_MUTEX_INITIALIZER;
static FILE *DLOG;
static int THROTTLE = 1;            // -I 0: no I/O priority for the chain
static int DADDTH = 32;             // threads for the chain's streamed adds, loads and stores (-J)
static pthread_t MAIN_TH;
// the chain's streams (main thread only) take priority over background products
static void chain_io(int on) { if (THROTTLE && pthread_equal(pthread_self(), MAIN_TH)) ooc_throttle(on); }
// [DISK] main thread's time in the disk recursion, by kind (count, seconds, bytes): printed with -v
enum { MT_ALLOC, MT_LOAD, MT_RAMA, MT_STORE, MT_FREE, MT_SEG, MT_MAN, MT_ADD, MT_JOIN, MT_POW, MT_NORM, MT_SPAWN, MT_CERT, MT_NK };
static const char *MT_NAME[MT_NK] = {"RAM-subtree buffers", "load into RAM", "RAM subtree (A)", "store from RAM", "free buffers",
  "segment check", "manifest put", "disk add", "wait for product", "wait for power", "normalize", "start product", "certificate take/join"};
static double MT_S[MT_NK]; static size_t MT_N[MT_NK], MT_B[MT_NK];
static inline double mt0(void) { return pthread_equal(pthread_self(), MAIN_TH) ? now() : -1; }
static inline void mt1(int k, double t0, size_t bytes) { if (t0 < 0) return; MT_S[k] += now() - t0; MT_N[k]++; MT_B[k] += bytes; }
static void mt_print(void) {
  fprintf(stderr, "main thread in the disk recursion (count, seconds, GB):");
  for (int k = 0; k < MT_NK; k++) if (MT_N[k]) fprintf(stderr, " %s %zu %.2f s %.1f GB;", MT_NAME[k], MT_N[k], MT_S[k], MT_B[k] / 1e9);
  fprintf(stderr, "\n");
}

static void dfail(const char *what, const char *name) {
  fprintf(stderr, "INTEGRITY FAILURE: %s (%s)\n", what, name);
  if (DLOG) { fprintf(DLOG, "INTEGRITY FAILURE: %s (%s)\n", what, name); fflush(DLOG); }
  exit(3);
}
static dnum_t *dnum_new(const char *name, size_t cap) {
  dnum_t *d = calloc(1, sizeof *d);
  snprintf(d->name, sizeof d->name, "%s", name);
  d->cap = cap; d->o = ooc_obj_named(DIRS, NDIRS, d->name, cap * 8, STRIPE, DIRECT, 1);
  return d;
}
static void dnum_free(dnum_t *d) {
  if (!d) return;
  ooc_obj_free(d->o); ooc_obj_unlink(DIRS, NDIRS, d->name); free(d);
}
static dview_t dv(dnum_t *d, size_t off, size_t n) { dview_t v = {d, off, n}; return v; }
static void drw(dview_t v, size_t off, limb *buf, size_t n, int wr) {
  ooc_obj_rw(v.d->o, (v.off + off) * 8, buf, n * 8, wr);
}
#define DCH ((size_t)1 << 20)        /* streaming chunk, limbs */
static uint64_t rsum(const uint64_t *r, size_t k) { uint64_t s = 0; for (size_t i = 0; i < k; i++) s = r_addmod(s, r[i], PRIME); return s; }

// length of v without its top zero limbs
static size_t dnorm(dview_t v) {
  size_t n = v.n; limb *b = malloc(4096 * 8);
  while (n) {
    size_t c = n < 4096 ? n : 4096;
    drw(v, n - c, b, c, 0);
    size_t k = c; while (k && !b[k - 1]) k--;
    if (k) { n = n - c + k; break; }
    n -= c;
  }
  free(b);
  return n;
}
// RAM -> new dnum (records the residue)
static dnum_t *dstore(const char *name, const limb *x, size_t n) {
  dnum_t *d = dnum_new(name, n + 1);
  chain_io(1);
  size_t nch = (n + DCH - 1) / DCH; uint64_t *rc = calloc(nch + 1, 8);
  #pragma omp parallel for schedule(dynamic, 1) num_threads(DADDTH)
  for (size_t c = 0; c < nch; c++) {
    size_t w = c * DCH, len = n - w < DCH ? n - w : DCH;
    ooc_obj_rw(d->o, w * 8, (void *)(x + w), len * 8, 1);
    if (PRIME) rc[c] = resid_shift(&RC, resid(&RC, x + w, len), w);
  }
  d->n = n; d->res = PRIME ? rsum(rc, nch) : 0; free(rc);
  chain_io(0);
  return d;
}
// dnum view -> RAM; returns the residue of what was read
static uint64_t dload(dview_t v, limb *x) {
  chain_io(1);
  size_t n = v.n, nch = (n + DCH - 1) / DCH; uint64_t *rc = calloc(nch + 1, 8);
  #pragma omp parallel for schedule(dynamic, 1) num_threads(DADDTH)
  for (size_t c = 0; c < nch; c++) {
    size_t w = c * DCH, len = n - w < DCH ? n - w : DCH;
    drw(v, w, x + w, len, 0);
    if (PRIME) rc[c] = resid_shift(&RC, resid(&RC, x + w, len), w);
  }
  uint64_t r = PRIME ? rsum(rc, nch) : 0; free(rc);
  chain_io(0);
  return r;
}
// residue of a dnum's stored limbs, streamed (no full copy in RAM)
static uint64_t dresid(const dnum_t *d) {
  size_t n = d->n, nch = (n + DCH - 1) / DCH; uint64_t *rc = calloc(nch + 1, 8);
  #pragma omp parallel num_threads(DADDTH)
  {
    static __thread limb *vb; if (!vb) vb = aligned_alloc(4096, DCH * 8);
    #pragma omp for schedule(dynamic, 1)
    for (size_t c = 0; c < nch; c++) {
      size_t w = c * DCH, len = n - w < DCH ? n - w : DCH;
      ooc_obj_rw(d->o, w * 8, vb, len * 8, 0);
      rc[c] = resid_shift(&RC, resid(&RC, vb, len), w);
    }
  }
  uint64_t r = rsum(rc, nch); free(rc); return r;
}
// ---- [DISK] sums (-DSUM): a value at the disk depths is a sum of up to DVMAX addends (views of whole dnums, all
// aligned at limb 0) and is never added up. A(x, K) needs no carries between ranges: x = q'' L^K + r'' with q'' the
// sum of every addend's limbs [K, top) and r'' the sum of every addend's limbs [0, K), each taken on its own, and
// H^k(2^k q + r) = 3^k q + H^k(r) holds for every r >= 0 (r'' may pass L^K by a few bits; B(r'', K) is still exact).
// The product's first pass sums the residues of its q ranges (ooc cfg.nadd), the RAM-subtree load sums its low
// ranges with carries in RAM, the certificate's residues are sums of the addends' residues, and the root is added
// up once at the end. Off: every value is one dnum and the node's add runs as before.
#define DVMAX 16
typedef struct { int k; dview_t a[DVMAX]; } dval_t;
static int DSUMS = 1; static size_t DSTAT_SUMKEPT, DSTAT_SUMMAX;   // default on (session 9: 2^38 bit-exact and certified on the run box); -NOSUM: off
static dval_t dval1(dview_t v) { dval_t x; memset(&x, 0, sizeof x); x.k = 1; x.a[0] = v; return x; }
static size_t dval_max(const dval_t *v) { size_t m = 0; for (int i = 0; i < v->k; i++) if (v->a[i].n > m) m = v->a[i].n; return m; }
static size_t dval_n(const dval_t *v) { return dval_max(v) + (v->k > 1); }      // bound on the sum's length
static dval_t dval_range(const dval_t *v, size_t lo, size_t len) {   // limbs [lo, lo + len) of every addend (empty ones dropped, one kept)
  dval_t x; memset(&x, 0, sizeof x);
  for (int i = 0; i < v->k; i++) {
    const dview_t *a = &v->a[i]; size_t n = a->n > lo ? a->n - lo : 0; if (n > len) n = len;
    if (n || (i == v->k - 1 && !x.k)) x.a[x.k++] = dv(a->d, a->off + lo, n);
  }
  return x;
}
static uint64_t dval_res(const dval_t *v) {   // residue of the sum, if every addend is a whole dnum
  uint64_t s = 0;
  for (int i = 0; i < v->k; i++) { const dview_t *a = &v->a[i]; if (a->off || a->n != a->d->n) return RNONE; s = r_addmod(s, a->d->res, PRIME); }
  return s;
}
// the sum's n limbs into x (x has n + 1 limbs); returns the residue of everything read
static uint64_t dval_load(const dval_t *v, limb *x, size_t n) {
  if (v->k == 1) return dload(v->a[0], x);
  uint64_t r = dload(v->a[0], x); if (v->a[0].n < n + 1) memset(x + v->a[0].n, 0, (n + 1 - v->a[0].n) * 8);
  for (int i = 1; i < v->k; i++) {
    dview_t a = v->a[i]; size_t m = a.n; if (m > n) dfail("addend longer than its sum's bound", a.d->name);
    size_t nch = (m + DCH - 1) / DCH; limb *cy = calloc(nch + 1, 8); uint64_t *rc = calloc(nch + 1, 8);
    chain_io(1);
    #pragma omp parallel num_threads(DADDTH)
    {
      static __thread limb *vb; if (!vb) vb = aligned_alloc(4096, DCH * 8);
      #pragma omp for schedule(dynamic, 1)
      for (size_t c = 0; c < nch; c++) {
        size_t w = c * DCH, len = m - w < DCH ? m - w : DCH;
        drw(a, w, vb, len, 0);
        if (PRIME) rc[c] = resid_shift(&RC, resid(&RC, vb, len), w);
        cy[c] = mpn_add_n(x + w, x + w, vb, len);
      }
    }
    chain_io(0);
    for (size_t c = 0; c < nch; c++) if (cy[c]) {         // carry-outs in order (one that runs further is rare)
      size_t pos = (c + 1) * DCH < m ? (c + 1) * DCH : m;
      for (;; pos++) { if (pos > n) dfail("sum longer than its bound", a.d->name); if (++x[pos]) break; }
    }
    if (PRIME) r = r_addmod(r, rsum(rc, nch), PRIME);
    free(cy); free(rc);
  }
  return r;
}
static void dval_low(const dval_t *v, size_t nl, limb *out) {    // the sum's low nl limbs (mod 2^(64 nl))
  memset(out, 0, nl * 8); limb t[64];
  for (int i = 0; i < v->k; i++) { size_t m = v->a[i].n < nl ? v->a[i].n : nl; if (!m) continue; memset(t, 0, sizeof t); drw(v->a[i], 0, t, m, 0); mpn_add_n(out, out, t, nl); }
}

// new dnum = a + b, truncated to bl limbs if bl; checks res(out) = res(a) + res(b) over what it read and wrote.
// ra/rb receive the residues of the inputs as read.
static double DADD_T[6], DADD_IO[4];   // thread-seconds: read a, read b, compute, write   // open, loop, carries, norm, residue re-read, chunk count
static dnum_t *dadd(const char *name, dview_t a, dview_t b, size_t bl, uint64_t *ra, uint64_t *rb) {
  size_t n = a.n > b.n ? a.n : b.n, m = bl && bl < n + 1 ? bl : n + 1;
  double q0 = now();
  dnum_t *d = dnum_new(name, m + 1);
  double q1 = now();
  chain_io(1); double tA = now();
  size_t nch = (n + DCH - 1) / DCH; unsigned char *cy = calloc(nch + 1, 1);
  uint64_t *RA = calloc(nch + 1, 8), *RB = calloc(nch + 1, 8), *RO = calloc(nch + 1, 8);
  #pragma omp parallel num_threads(DADDTH)
  {
    // per-thread 4 KB-aligned buffers kept for the run: unaligned ones sent every O_DIRECT access through a bounce
    // buffer, and allocating/freeing 8 MB per call costs page faults and TLB shootdowns in a ~600-thread process
    static __thread limb *tx, *ty;
    if (!tx) { tx = aligned_alloc(4096, DCH * 8); ty = aligned_alloc(4096, DCH * 8); }
    limb *x = tx, *y = ty;
    if (omp_get_thread_num() == 0 && omp_get_num_threads() > DADD_T[4]) DADD_T[4] = omp_get_num_threads();
    #pragma omp for schedule(dynamic, 1)
    for (size_t c = 0; c < nch; c++) {
      size_t w = c * DCH, len = n - w < DCH ? n - w : DCH;
      size_t la = a.n > w ? (a.n - w < len ? a.n - w : len) : 0, lb = b.n > w ? (b.n - w < len ? b.n - w : len) : 0;
      double r0 = now();
      if (la) drw(a, w, x, la, 0);
      double r1 = now();
      if (lb) drw(b, w, y, lb, 0);
      double r2 = now();
      if (PRIME) { RA[c] = la ? resid_shift(&RC, resid(&RC, x, la), w) : 0; RB[c] = lb ? resid_shift(&RC, resid(&RC, y, lb), w) : 0; }
      memset(x + la, 0, (len - la) * 8); memset(y + lb, 0, (len - lb) * 8);
      cy[c] = (unsigned char)mpn_add_n(x, x, y, len);
      if (PRIME) RO[c] = r_addmod(resid_shift(&RC, resid(&RC, x, len), w), cy[c] ? resid_shift(&RC, 1, w + len) : 0, PRIME);
      double r3 = now();
      if (w < m) ooc_obj_rw(d->o, w * 8, x, (m - w < len ? m - w : len) * 8, 1);
      double r4 = now();
      _Pragma("omp critical") { DADD_IO[0] += r1 - r0; DADD_IO[1] += r2 - r1; DADD_IO[2] += r3 - r2; DADD_IO[3] += r4 - r3; }
    }
  }
  double q2 = now();
  // carries into the next chunk (the value is unchanged; only the representation)
  limb t[512]; limb top = 0;
  for (size_t c = 0; c < nch; c++) if (cy[c]) {
    size_t w = (c + 1) * DCH;
    if (w >= n) { top = 1; continue; }
    for (size_t pos = w; ; pos += 512) {
      size_t len = n - pos < 512 ? n - pos : 512;
      if (pos >= m) break;
      size_t wl = m - pos < len ? m - pos : len;
      ooc_obj_rw(d->o, pos * 8, t, wl * 8, 0);
      limb cc = mpn_add_1(t, t, wl, 1);
      ooc_obj_rw(d->o, pos * 8, t, wl * 8, 1);
      if (!cc) break;
      if (pos + len >= n) { top = 1; break; }
    }
  }
  if (n < m) ooc_obj_rw(d->o, n * 8, &top, 8, 1);
  free(cy);
  double q3 = now();
  uint64_t sa = 0, sb = 0, so = 0;
  if (PRIME) {
    sa = rsum(RA, nch); sb = rsum(RB, nch); so = rsum(RO, nch);
    if (ra) *ra = sa; if (rb) *rb = sb;
    if (r_addmod(sa, sb, PRIME) != so) dfail("add residue", name);
  }
  free(RA); free(RB); free(RO);
  chain_io(0);
  pthread_mutex_lock(&DLOCK); DSTAT_ADDB += 8.0 * (a.n + b.n + m); DSTAT_ADDT += now() - tA; pthread_mutex_unlock(&DLOCK);
  d->n = dnorm(dv(d, 0, m));
  double q4 = now();
  DADD_T[0] += q1 - q0; DADD_T[1] += q2 - q1; DADD_T[2] += q3 - q2; DADD_T[3] += q4 - q3; DADD_T[5] += nch;
  // residue of the stored (possibly truncated) value
  if (PRIME) {
    if (!bl) d->res = so;
    else d->res = dresid(d);                   // streamed: at depths 2-3 the truncated value is TBs
  }
  return d;
}
// new dnum = a * b (b may be a RAM power), checked; truncated to bl if bl
static ooc_obj_t *dtmp_make(ooc_tmp_t *t, const char *name, size_t bytes) { (void)t; ooc_obj_t *o = ooc_obj_files(DIRS, NDIRS, name, bytes, STRIPE, DIRECT); ooc_obj_bg(o, THROTTLE); return o; }
static size_t DSMALL = 1u << 20;     // disk products below this many output limbs are done in RAM
// cached transforms of the disk powers (one per power, built on first use, kept within BHAT_GB of disk)
static dnum_t *DPOW_D[4096]; static uint64_t DPOW_K[4096]; static int NDPOW;
static int BHAT_D;   // -HK: cache only the powers of disk depths >= BHAT_D (the small, much-reused ones)
static uint64_t BHAT_NO;   // [DISK] -HX d,d,...: disk depths whose 3^K transform is not cached (bit d)
static double BHAT_GB = 1e9, BHAT_USED; static size_t NBHAT_HIT, NBHAT_BUILD;
typedef struct { const dnum_t *p; ooc_bhat_t *h; } bh_t; static bh_t BH[256]; static int NBH;
// disk budget for the multiplies' transform stores: a product reserves its store bytes before it starts and waits
// while other products hold the budget (-U TB; 0 = no limit). A product larger than the whole budget runs alone.
static double DISK_BUDGET, DISK_HELD; static int DISK_USERS;
static pthread_cond_t DISK_CV = PTHREAD_COND_INITIALIZER;
static void disk_acquire(double b) {
  if (DISK_BUDGET <= 0) return;
  pthread_mutex_lock(&DLOCK);
  while (DISK_USERS && DISK_HELD + b > DISK_BUDGET) pthread_cond_wait(&DISK_CV, &DLOCK);
  DISK_HELD += b; DISK_USERS++;
  pthread_mutex_unlock(&DLOCK);
}
// RAM budget for the disk products' buffers (-XB GB; default 40% of physical RAM), enforced by the engine. Each
// thread of a product holds up to ~-X of buffers (pass 3 sizes its blocks to it, pass 2 holds G rows of both
// operands), plus one overhang array per product, and one product can be in flight at each disk depth plus one
// power build: at the target 9 at once, and 9 x 48 threads x 4.3 GB would be 1.85 TB.
// Each product uses -O threads and the per-thread buffer size (-X, halved down to 0.5 GB) that needs the least RAM
// at that thread count (smaller blocks mean a larger overhang array, so there is a minimum), among those whose disk
// tiles stay at least 256 KB: smaller buffers shrink the tiles, and at the target's largest shapes 1 GB buffers gave
// 16 KB tiles and 0.6 GB/s of writes (XFS converting unwritten extents per write; pre-flight, 2026-11-11). dplan_check adds up the
// largest need at each disk depth plus the largest power build; if that exceeds the budget it lowers -O until it
// fits, and refuses to start if it would go below 4. At run time a product that would take the total past the
// budget waits (it cannot happen while one product per depth runs). Results do not depend on threads or buffers.
static double RAM_BUDGET, RAM_HELD, RAM_PEAK; static int RAM_WAITS;
// [DISK lane] RAM for the disk products' transform stores (-XR GB; default 0 = all on disk). dplan_check splits it
// per depth, deepest disk depth first: each depth gets up to its largest product's T(a) store (both stores where no
// cached 3^K transform is used). One product per depth is in flight, so a product simply uses its depth's share;
// tiles past it go to the drives. Saves 4 disk passes per byte held (T(a) written, read, T(c) written, read).
static double RAMST_GB; static size_t RAMST[MAXD], STNEED[MAXD]; static double DSTAT_RAMST;
static pthread_cond_t RAM_CV = PTHREAD_COND_INITIALIZER;
#define RAM_MINTH 4
static size_t TILE_MIN = (size_t)256 << 10;   // [DISK] -XT KB: smallest tile in RAM (64 = 51 KB packed: ~2.1 instead of ~4.3 GB per thread at full size, ~6% slower, ~10% more processor)
static void prod_plan(size_t an, size_t bn, size_t an_max, ooc_cfg_t *cfg, double *need) {
  double best = 1e300; size_t bm = OOCMEM;
  for (size_t m = OOCMEM; m >= (size_t)5e8; m /= 2) {
    cfg->mem = m;
    ooc_limits_t L1, L2; char why[200]; double tb = 0, fx = 0, sel;
    if (ooc_plan_limits(an >= bn ? an : bn, an >= bn ? bn : an, cfg, &L1, why, sizeof why) == 1) { tb = L1.thread_bytes; fx = L1.oh_bytes; }
    sel = fx + OOCTH * tb;
    if (m < OOCMEM && L1.tile_bytes < TILE_MIN) break;             // tiles too small from here down
    ooc_cfg_t c2 = *cfg; c2.bhat = 1;                                              // [DISK] its pass 2 holds one row buffer
    if (an_max && ooc_plan_limits(an_max, bn, &c2, &L2, why, sizeof why) == 1) {   // with a cached transform: chosen by the power alone
      sel = L2.oh_bytes + OOCTH * (double)L2.thread_bytes;
      if (L2.thread_bytes > tb) tb = L2.thread_bytes; if (L2.oh_bytes > fx) fx = L2.oh_bytes;
    }
    if (sel < best * 0.999) { best = sel; bm = m; *need = fx + OOCTH * tb; }
  }
  if (best == 1e300) *need = 0;
  cfg->mem = bm; cfg->threads = OOCTH;
}
static void ram_acquire(double need) {
  pthread_mutex_lock(&DLOCK);
  int waited = 0;
  while (RAM_BUDGET > 0 && RAM_HELD > 0 && RAM_HELD + need > RAM_BUDGET) { waited = 1; pthread_cond_wait(&RAM_CV, &DLOCK); }
  RAM_WAITS += waited; RAM_HELD += need; if (RAM_HELD > RAM_PEAK) RAM_PEAK = RAM_HELD;
  pthread_mutex_unlock(&DLOCK);
}
static void ram_release(double need) {
  pthread_mutex_lock(&DLOCK); RAM_HELD -= need; pthread_cond_broadcast(&RAM_CV); pthread_mutex_unlock(&DLOCK);
}
static size_t DSTAT_MEMMIN = SIZE_MAX;
static size_t DSTAT_THMIN = SIZE_MAX;
static void disk_release(double b) {
  if (DISK_BUDGET <= 0) return;
  pthread_mutex_lock(&DLOCK); DISK_HELD -= b; DISK_USERS--; pthread_cond_broadcast(&DISK_CV); pthread_mutex_unlock(&DLOCK);
}
static ooc_bhat_t *bhat_for(const dnum_t *p, size_t an_max, ooc_tmp_t *tmp, const ooc_cfg_t *cfg) {
  pthread_mutex_lock(&DLOCK);
  for (int i = 0; i < NBH; i++) if (BH[i].p == p) { ooc_bhat_t *h = BH[i].h; pthread_mutex_unlock(&DLOCK); if (h) NBHAT_HIT++; return h; }
  pthread_mutex_unlock(&DLOCK);
  ooc_stats_t st; ooc_cfg_t c = *cfg;
  ooc_bhat_t *h = 0;
  uint64_t K = 0; for (int i = 0; i < NDPOW; i++) if (DPOW_D[i] == p) K = DPOW_K[i];
  if ((!BHAT_D || (K && K <= KMAX[BHAT_D])) && ooc_plan_info(an_max, p->n, &c, &st) && BHAT_USED + st.store_bytes / 2 <= BHAT_GB * 1e9) {
    ooc_obj_t *B = ooc_obj_view(p->o, 0); ooc_obj_bg(B, THROTTLE);
    h = ooc_bhat_new(B, p->n, an_max, tmp, &c);
    ooc_obj_free(B);
  }
  pthread_mutex_lock(&DLOCK);
  if (h) { BHAT_USED += ooc_bhat_bytes(h); NBHAT_BUILD++; }
  BH[NBH].p = p; BH[NBH].h = h; NBH++;
  pthread_mutex_unlock(&DLOCK);
  return h;
}
static dnum_t *dmulv(const char *name, const dval_t *av, dview_t b, size_t bl, uint64_t *ra, uint64_t *rb, size_t an_max);
static dnum_t *dmul(const char *name, dview_t a, dview_t b, size_t bl, uint64_t *ra, uint64_t *rb, size_t an_max) { dval_t v = dval1(a); return dmulv(name, &v, b, bl, ra, rb, an_max); }
// product (sum of av's addends) x b; av of one addend: as before
static dnum_t *dmulv(const char *name, const dval_t *av, dview_t b, size_t bl, uint64_t *ra, uint64_t *rb, size_t an_max) {
  dview_t a = av->a[0]; a.n = dval_n(av);         // a.n: the sum's length bound (addend 0's own length is av->a[0].n)
  size_t zn = a.n + b.n;
  if (zn <= DSMALL || !a.n || !b.n) {
    limb *x = xalloc(a.n + 1), *y = xalloc(b.n + 1), *z = xalloc(zn + 1);
    uint64_t rx = dval_load(av, x, a.n), ry = dload(b, y);
    if (a.n && b.n) mul(z, x, a.n, y, b.n); else memset(z, 0, (zn + 1) * 8);
    size_t m = norm(z, bl && bl < zn ? bl : zn);
    if (PRIME && a.n && b.n && r_mulmod(rx, ry, PRIME) != resid(&RC, z, zn)) dfail("product residue (small)", name);
    if (ra) *ra = rx; if (rb) *rb = ry;
    dnum_t *d = dstore(name, z, m);
    free(x); free(y); free(z);
    return d;
  }
  dnum_t *d = dnum_new(name, zn + 1);
  ooc_obj_t *A = ooc_obj_view(a.d->o, a.off * 8), *Bo = ooc_obj_view(b.d->o, b.off * 8), *Zo = ooc_obj_view(d->o, 0);
  ooc_obj_bg(A, THROTTLE); ooc_obj_bg(Bo, THROTTLE); ooc_obj_bg(Zo, THROTTLE);
  ooc_tmp_t tmp = {dtmp_make, 0};
  ooc_cfg_t cfg = {0}; cfg.threads = OOCTH; cfg.prime = PRIME; cfg.mem = OOCMEM;
  ooc_obj_t *AX[DVMAX]; unsigned long AXN[DVMAX];                  // [DISK] sums: the other addends of a
  if (DSUMS && name[0] == 't') cfg.kmax = DD + 2;                   // node products (and their cached transforms): headroom for a sum
  if (av->k > 1) { for (int i = 1; i < av->k; i++) { AX[i - 1] = ooc_obj_view(av->a[i].d->o, av->a[i].off * 8); ooc_obj_bg(AX[i - 1], THROTTLE); AXN[i - 1] = av->a[i].n; }
                   cfg.nadd = av->k - 1; cfg.adds = AX; cfg.addn = AXN; cfg.a0n = av->a[0].n; }
  { int dd = name[0] == 't' ? (int)strlen(name) - 2 : -1; if (dd >= 0 && dd < MAXD) cfg.ram = RAMST[dd]; }   // [DISK] node products: the depth's RAM store share
  cfg.nofault = name[0] != 't';      // [DISK] OOC_FAULT=2 (a test hook) hits node products only, not the power squarings
  ooc_stats_t st; double t0 = now();
  int rv = 0, swapped = 0;
  double rheld = 0;
  int bh_ok = an_max && b.off == 0 && b.n == b.d->n && a.n <= an_max;
  { int dd = name[0] == 't' ? (int)strlen(name) - 2 : -1; if (dd >= 0 && dd < 64 && (BHAT_NO >> dd & 1)) bh_ok = 0; }   // [DISK] -HX
  prod_plan(a.n, b.n, bh_ok ? an_max : 0, &cfg, &rheld);
  ooc_stats_t pi; double need = 0;
  if (ooc_plan_info(a.n >= b.n ? a.n : b.n, a.n >= b.n ? b.n : a.n, &cfg, &pi)) need = (double)pi.store_bytes;   // both stores
  need = need > (double)cfg.ram ? need - (double)cfg.ram : 0;                                                          // [DISK] less what sits in RAM
  disk_acquire(need);
  ram_acquire(rheld);
  pthread_mutex_lock(&DLOCK); if ((size_t)cfg.threads < DSTAT_THMIN) DSTAT_THMIN = cfg.threads; if (cfg.mem < DSTAT_MEMMIN) DSTAT_MEMMIN = cfg.mem; pthread_mutex_unlock(&DLOCK);
  ooc_bhat_t *H = bh_ok ? bhat_for(b.d, an_max, &tmp, &cfg) : 0;
  if (H) rv = ooc_mul_bhat(Zo, A, a.n, H, &tmp, &cfg, &st);
  else if (a.n >= b.n || cfg.nadd) rv = ooc_mul(Zo, A, a.n, Bo, b.n, &tmp, &cfg, &st);   // [DISK] a sum stays the first operand
  else { rv = ooc_mul(Zo, Bo, b.n, A, a.n, &tmp, &cfg, &st); swapped = 1; }
  ram_release(rheld);
  disk_release(need);
  if (rv == 0) dfail("no out-of-core plan", name);
  if (rv < 0) dfail("product residue", name);
  if (swapped) { uint64_t t = st.ra; st.ra = st.rb; st.rb = t; }
  if (PRIME && b.off == 0 && b.n == b.d->n && b.d->res && st.rb != b.d->res) dfail("read residue (power operand)", b.d->name);
  pthread_mutex_lock(&DLOCK); DSTAT_MUL += now() - t0; DSTAT_NMUL++; DSTAT_BYTES += st.io_bytes; DSTAT_RAMST += st.ram_bytes; pthread_mutex_unlock(&DLOCK);
  ooc_obj_free(A); ooc_obj_free(Bo); ooc_obj_free(Zo);
  for (int i = 0; i < cfg.nadd; i++) ooc_obj_free(AX[i]);
  if (ra) *ra = st.ra; if (rb) *rb = st.rb;
  d->n = dnorm(dv(d, 0, bl && bl < zn ? bl : zn));
  if (PRIME) {
    if (!bl || bl >= zn) d->res = st.rz;
    else d->res = dresid(d);                   // streamed: at depths 2-3 the truncated value is TBs
  }
  return d;
}
// d = s * 3^64 (2-limb constant) into a new dnum, chunks in parallel: each chunk's low limbs are written as they
// come and its 2-limb carry-out kept; the carries are then added in at the next chunk's start in order (a carry
// that runs further is rare). The stored value is re-read and its residue checked against res(s) res(3^64).
static dnum_t *dmul3_64(const char *name, dnum_t *s) {
  pc_t *c = pow3(1); limb k[2] = {c->p[0], c->n > 1 ? c->p[1] : 0};
  size_t n = s->n, nch = (n + DCH - 1) / DCH; dnum_t *d = dnum_new(name, n + 3);
  limb (*hi)[2] = calloc(nch + 1, sizeof *hi); uint64_t *rc = calloc(nch + 1, 8);
  #pragma omp parallel num_threads(DADDTH)
  {
    limb *x = malloc((DCH + 2) * 8), *z = malloc((DCH + 4) * 8);
    #pragma omp for schedule(dynamic, 1)
    for (size_t ci = 0; ci < nch; ci++) {
      size_t w = ci * DCH, len = n - w < DCH ? n - w : DCH;
      drw(dv(s, 0, n), w, x, len, 0);
      if (PRIME) rc[ci] = resid_shift(&RC, resid(&RC, x, len), w);
      if (len >= 2) mpn_mul(z, x, len, k, 2); else mpn_mul(z, k, 2, x, len);   // len + 2 limbs
      ooc_obj_rw(d->o, w * 8, z, len * 8, 1);
      hi[ci][0] = z[len]; hi[ci][1] = z[len + 1];
    }
    free(x); free(z);
  }
  limb top[3] = {0, 0, 0};
  for (size_t ci = 0; ci < nch; ci++) {                  // add chunk ci's carry-out at the next chunk's start
    size_t at = (ci + 1) * DCH < n ? (ci + 1) * DCH : n;
    if (at >= n) { limb t[3] = {hi[ci][0], hi[ci][1], 0}; mpn_add(top, top, 3, t, 3); continue; }
    limb t[2]; ooc_obj_rw(d->o, at * 8, t, 16, 0);
    limb cy = mpn_add_n(t, t, hi[ci], 2); ooc_obj_rw(d->o, at * 8, t, 16, 1);
    for (size_t pos = at + 2; cy; pos++) {               // rare: a carry past the two limbs
      if (pos >= n) { limb one[3] = {1, 0, 0}; mpn_add(top, top, 3, one, 3); break; }
      limb u; ooc_obj_rw(d->o, pos * 8, &u, 8, 0); u++; ooc_obj_rw(d->o, pos * 8, &u, 8, 1); cy = u == 0;
    }
  }
  ooc_obj_rw(d->o, n * 8, top, 24, 1);
  d->n = dnorm(dv(d, 0, n + 3));
  if (PRIME) {
    uint64_t rs = rsum(rc, nch);
    if (rs != s->res) dfail("read residue (power)", s->name);
    d->res = dresid(d);
    if (r_mulmod(rs, resid(&RC, k, 2), PRIME) != d->res) dfail("x 3^64 residue", name);
  }
  free(hi); free(rc);
  return d;
}

// ---- manifest: every live disk number, keyed by role and node path (A = node output, B = subtree output,
// T = product, P = power, X = input). Each change rewrites DIRS[0]/manifest atomically after fdatasync of the files,
// so a crash leaves a consistent set; resume (-r) replays the recursion and skips what the manifest already holds.
typedef struct { char key[72]; dnum_t *d; int hc; cert_sum_t cs; } ment_t;   // cs: certificate sum of the entry's subtree
// certificate records (manifest lines G and Q): a checked segment, and the high limbs q of a right-edge node's input
typedef struct { char key[72]; int last; uint64_t steps; cert_sum_t s; uint64_t rin[CERT_NP], rout[CERT_NP], rpre[CERT_NP];
                 uint64_t prelen; int nlow; limb low[64]; } seg_t;
typedef struct { char key[72]; uint64_t K; int nq; limb q[64]; } qrec_t;
static seg_t SEGS[256]; static int NSEGS; static qrec_t QRECS[256]; static int NQRECS;
static ment_t MAN[4096]; static int NMAN; static int CKPT, RESUME; static uint64_t CHAIN = 1469598103934665603ull, NCKPT;
static pthread_mutex_t MLOCK = PTHREAD_MUTEX_INITIALIZER;
static uint64_t RUN_N, RUN_X; static size_t RUN_BL;
static const char *DROP[16]; static int NDROP;
static void man_write_locked(void) {
  if (!CKPT) return;
  char tmp[4200], fin[4200]; snprintf(tmp, sizeof tmp, "%s/manifest.tmp", DIRS[0]); snprintf(fin, sizeof fin, "%s/manifest", DIRS[0]);
  FILE *f = fopen(tmp, "w"); if (!f) { perror(tmp); exit(1); }
  fprintf(f, "hydra-manifest 1\nN %lu\nX %lu\nBL %zu\nRAMK %lu\nNDIRS %d\nSTRIPE %zu\nPRIME %lu\n", (unsigned long)RUN_N, (unsigned long)RUN_X, RUN_BL,
          (unsigned long)RAMK, NDIRS, STRIPE, (unsigned long)PRIME);
  if (DSUMS) fprintf(f, "SUMS 1\n");
  if (HAVE_CERTP) fprintf(f, "CERTP %lu %lu %lu %lu\n", (unsigned long)CERT_P[0], (unsigned long)CERT_P[1], (unsigned long)CERT_P[2], (unsigned long)CERT_P[3]);
  for (int i = 0; i < NSEGS; i++) { seg_t *g = &SEGS[i];
    fprintf(f, "G %s %d %lu %lu %lu %lu %lu %lu", g->key, g->last, (unsigned long)g->steps, (unsigned long)g->s.steps,
            (unsigned long)g->s.a[0], (unsigned long)g->s.a[1], (unsigned long)g->s.a[2], (unsigned long)g->s.a[3]);
    for (int k = 0; k < CERT_NP; k++) fprintf(f, " %lu %lu %lu", (unsigned long)g->rin[k], (unsigned long)g->rout[k], (unsigned long)g->rpre[k]);
    fprintf(f, " %lu %d", (unsigned long)g->prelen, g->nlow); for (int k = 0; k < g->nlow; k++) fprintf(f, " %lx", (unsigned long)g->low[k]); fprintf(f, "\n"); }
  for (int i = 0; i < NQRECS; i++) { qrec_t *q = &QRECS[i];
    fprintf(f, "Q %s %lu %d", q->key, (unsigned long)q->K, q->nq); for (int k = 0; k < q->nq; k++) fprintf(f, " %lx", (unsigned long)q->q[k]); fprintf(f, "\n"); }
  uint64_t h = CHAIN;                                     // running hash: FNV-1a over every manifest state
  for (int i = 0; i < NMAN; i++) {
    fprintf(f, "E %s %s %zu %zu %lu %zu\n", MAN[i].key, MAN[i].d->name, MAN[i].d->n, MAN[i].d->cap, (unsigned long)MAN[i].d->res, MAN[i].d->trunc);
    char line[256]; int L = snprintf(line, sizeof line, "%s %s %zu %lu;", MAN[i].key, MAN[i].d->name, MAN[i].d->n, (unsigned long)MAN[i].d->res);
    for (int k = 0; k < L; k++) { h ^= (unsigned char)line[k]; h *= 1099511628211ull; }
    if (MAN[i].hc) fprintf(f, "S %s %lu %lu %lu %lu %lu\n", MAN[i].key, (unsigned long)MAN[i].cs.steps, (unsigned long)MAN[i].cs.a[0],
                           (unsigned long)MAN[i].cs.a[1], (unsigned long)MAN[i].cs.a[2], (unsigned long)MAN[i].cs.a[3]);
  }
  CHAIN = h; NCKPT++;
  fprintf(f, "CHAIN %016lx %lu\nEND\n", (unsigned long)CHAIN, (unsigned long)NCKPT);
  fflush(f); fdatasync(fileno(f)); fclose(f);
  if (rename(tmp, fin)) { perror("rename manifest"); exit(1); }
  if (DLOG) { fprintf(DLOG, "%.3f ckpt %lu entries %d chain %016lx\n", now(), (unsigned long)NCKPT, NMAN, (unsigned long)CHAIN); fflush(DLOG); }
}
static int man_find(const char *key) { for (int i = 0; i < NMAN; i++) if (!strcmp(MAN[i].key, key)) return i; return -1; }
static void man_put_cs(const char *key, dnum_t *d, const cert_sum_t *cs) {
  double tm = mt0();
  ooc_obj_sync(d->o);
  pthread_mutex_lock(&MLOCK);
  int i = man_find(key); if (i < 0) { if (NMAN == 4096) { fprintf(stderr, "manifest full\n"); exit(1); } i = NMAN++; }
  snprintf(MAN[i].key, sizeof MAN[i].key, "%s", key); MAN[i].d = d;
  MAN[i].hc = cs != 0; if (cs) MAN[i].cs = *cs;
  man_write_locked();
  pthread_mutex_unlock(&MLOCK);
  mt1(MT_MAN, tm, 0);
}
static void man_put(const char *key, dnum_t *d) { man_put_cs(key, d, 0); }
// the entry's certificate sum; a run with a certificate must have one for every subtree it skips
static void man_cs(const char *key, cert_sum_t *cs) {
  if (!CERT) return;
  pthread_mutex_lock(&MLOCK); int i = man_find(key); int ok = i >= 0 && MAN[i].hc; if (ok) *cs = MAN[i].cs; pthread_mutex_unlock(&MLOCK);
  if (!ok) dfail("checkpoint entry has no certificate sum", key);
}
static void seg_put(const seg_t *g) {
  pthread_mutex_lock(&MLOCK);
  int i = 0; while (i < NSEGS && strcmp(SEGS[i].key, g->key)) i++;
  if (i == NSEGS) { if (NSEGS == 256) { fprintf(stderr, "too many segments\n"); exit(1); } NSEGS++; }
  SEGS[i] = *g; man_write_locked();
  pthread_mutex_unlock(&MLOCK);
}
static const seg_t *seg_get(const char *key) { for (int i = 0; i < NSEGS; i++) if (!strcmp(SEGS[i].key, key)) return &SEGS[i]; return 0; }
static void q_put(const qrec_t *q) {
  pthread_mutex_lock(&MLOCK);
  int i = 0; while (i < NQRECS && strcmp(QRECS[i].key, q->key)) i++;
  if (i == NQRECS) { if (NQRECS == 256) { fprintf(stderr, "too many q records\n"); exit(1); } NQRECS++; }
  QRECS[i] = *q; man_write_locked();
  pthread_mutex_unlock(&MLOCK);
}
static dnum_t *man_get(const char *key) {
  pthread_mutex_lock(&MLOCK); int i = man_find(key); dnum_t *d = i < 0 ? 0 : MAN[i].d; pthread_mutex_unlock(&MLOCK); return d;
}
// drop a key; free (and delete) its number unless keep
static void man_del(const char *key, int keep) {
  pthread_mutex_lock(&MLOCK);
  int i = man_find(key);
  if (i >= 0) { dnum_t *d = MAN[i].d; MAN[i] = MAN[--NMAN]; man_write_locked(); pthread_mutex_unlock(&MLOCK); if (!keep) dnum_free(d); return; }
  pthread_mutex_unlock(&MLOCK);
}
static void man_rekey_cs(const char *from, const char *to, const cert_sum_t *cs) {
  pthread_mutex_lock(&MLOCK);
  int i = man_find(from);
  if (i >= 0) { int j = man_find(to); if (j >= 0) { fprintf(stderr, "rekey clash %s\n", to); exit(1); }
                snprintf(MAN[i].key, sizeof MAN[i].key, "%s", to); if (cs) { MAN[i].hc = 1; MAN[i].cs = *cs; } man_write_locked(); }
  pthread_mutex_unlock(&MLOCK);
}
// resume: read the manifest, check the run parameters, reopen every number
static void man_rekey(const char *from, const char *to) { man_rekey_cs(from, to, 0); }
// [DISK] sums: a value of k addends is k entries, key, key+1, .., key+(k-1); the certificate sum sits on the first
static void kj(char *b, size_t bn, const char *key, int j) { if (j) snprintf(b, bn, "%s+%d", key, j); else snprintf(b, bn, "%s", key); }
static int man_get_val(const char *key, dval_t *v) {
  pthread_mutex_lock(&MLOCK);
  memset(v, 0, sizeof *v);
  for (int j = 0; j < DVMAX; j++) { char k[80]; kj(k, sizeof k, key, j); int i = man_find(k); if (i < 0) break; v->a[v->k++] = dv(MAN[i].d, 0, MAN[i].d->n); }
  pthread_mutex_unlock(&MLOCK);
  return v->k > 0;
}
static void man_drop_locked(const char *key, int keep) {   // every entry of the value at key
  for (int j = 0; j < DVMAX; j++) { char k[80]; kj(k, sizeof k, key, j); int i = man_find(k); if (i < 0) break; dnum_t *d = MAN[i].d; MAN[i] = MAN[--NMAN]; if (!keep) dnum_free(d); }
}
// the value v (whole dnums already in the manifest under other keys) under key, and the entries at drop1, drop2
// removed without freeing their numbers: one manifest write, so a crash sees either the old keys or the new
static void man_set_val(const char *key, const dval_t *v, const cert_sum_t *cs, const char *drop1, const char *drop2) {
  double tm = mt0();
  pthread_mutex_lock(&MLOCK);
  if (drop1) man_drop_locked(drop1, 1);
  if (drop2) man_drop_locked(drop2, 1);
  for (int j = 0; j < v->k; j++) {
    const dview_t *a = &v->a[j]; if (a->off || a->n != a->d->n) { fprintf(stderr, "man_set_val: %s is not a whole number\n", a->d->name); exit(1); }
    char k[80]; kj(k, sizeof k, key, j); int i = man_find(k); if (i < 0) { if (NMAN == 4096) { fprintf(stderr, "manifest full\n"); exit(1); } i = NMAN++; }
    snprintf(MAN[i].key, sizeof MAN[i].key, "%s", k); MAN[i].d = a->d; MAN[i].hc = j == 0 && cs; if (j == 0 && cs) MAN[i].cs = *cs;
  }
  man_write_locked();
  pthread_mutex_unlock(&MLOCK);
  mt1(MT_MAN, tm, 0);
}
static void man_rekey_val(const char *from, const char *to, const cert_sum_t *cs) {
  pthread_mutex_lock(&MLOCK);
  int any = 0;
  for (int j = 0; j < DVMAX; j++) {
    char kf[80], kt[80]; kj(kf, sizeof kf, from, j); kj(kt, sizeof kt, to, j);
    int i = man_find(kf); if (i < 0) break;
    if (man_find(kt) >= 0) { fprintf(stderr, "rekey clash %s\n", kt); exit(1); }
    snprintf(MAN[i].key, sizeof MAN[i].key, "%s", kt); if (j == 0 && cs) { MAN[i].hc = 1; MAN[i].cs = *cs; } any = 1;
  }
  if (any) man_write_locked();
  pthread_mutex_unlock(&MLOCK);
}
static void man_del_val(const char *key, int keep) { pthread_mutex_lock(&MLOCK); int n0 = NMAN; man_drop_locked(key, keep); if (NMAN != n0) man_write_locked(); pthread_mutex_unlock(&MLOCK); }

static int man_load(void) {
  char fin[4200]; snprintf(fin, sizeof fin, "%s/manifest", DIRS[0]);
  FILE *f = fopen(fin, "r"); if (!f) return 0;
  static char line[1 << 14]; int ok = 0, msums = 0;
  typedef struct { char key[80]; cert_sum_t cs; } sl_t; static sl_t SL[4096]; int nsl = 0;
  while (fgets(line, sizeof line, f)) {
    unsigned long v; char key[80], file[80]; size_t n, cap; unsigned long res;
    unsigned long u[4], w[2];
    if (sscanf(line, "CERTP %lu %lu %lu %lu", &u[0], &u[1], &u[2], &u[3]) == 4) { for (int k = 0; k < 4; k++) CERT_P[k] = u[k]; HAVE_CERTP = 1; }
    if (line[0] == 'S' && line[1] == ' ' && nsl < 4096 &&
        sscanf(line, "S %79s %lu %lu %lu %lu %lu", SL[nsl].key, &w[0], &u[0], &u[1], &u[2], &u[3]) == 6) {
      SL[nsl].cs.steps = w[0]; for (int k = 0; k < 4; k++) SL[nsl].cs.a[k] = u[k]; nsl++; }
    if (line[0] == 'G' && line[1] == ' ') {
      seg_t g; memset(&g, 0, sizeof g); char *p = line + 2; int c;
      if (sscanf(p, "%71s %d %lu %lu%n", g.key, &g.last, &w[0], &w[1], &c) < 4) { fprintf(stderr, "resume: bad G line\n"); exit(2); }
      g.steps = w[0]; g.s.steps = w[1]; p += c;
      for (int k = 0; k < 4; k++) { sscanf(p, "%lu%n", &u[0], &c); g.s.a[k] = u[0]; p += c; }
      for (int k = 0; k < 4; k++) { unsigned long a, b, e; sscanf(p, "%lu %lu %lu%n", &a, &b, &e, &c); g.rin[k] = a; g.rout[k] = b; g.rpre[k] = e; p += c; }
      sscanf(p, "%lu %d%n", &w[0], &g.nlow, &c); g.prelen = w[0]; p += c;
      for (int k = 0; k < g.nlow && k < 64; k++) { sscanf(p, "%lx%n", &u[0], &c); g.low[k] = u[0]; p += c; }
      SEGS[NSEGS++] = g;
    }
    if (line[0] == 'Q' && line[1] == ' ') {
      qrec_t q; memset(&q, 0, sizeof q); char *p = line + 2; int c;
      sscanf(p, "%71s %lu %d%n", q.key, &w[0], &q.nq, &c); q.K = w[0]; p += c;
      for (int k = 0; k < q.nq && k < 64; k++) { sscanf(p, "%lx%n", &u[0], &c); q.q[k] = u[0]; p += c; }
      QRECS[NQRECS++] = q;
    }
    if (sscanf(line, "N %lu", &v) == 1 && v != RUN_N) { fprintf(stderr, "resume: N differs\n"); exit(2); }
    if (!strncmp(line, "SUMS 1", 6)) msums = 1;
    if (sscanf(line, "X %lu", &v) == 1 && v != RUN_X) { fprintf(stderr, "resume: X differs\n"); exit(2); }
    if (sscanf(line, "BL %lu", &v) == 1 && v != RUN_BL) { fprintf(stderr, "resume: BL differs\n"); exit(2); }
    if (sscanf(line, "RAMK %lu", &v) == 1 && v != RAMK) { fprintf(stderr, "resume: RAMK differs\n"); exit(2); }
    if (sscanf(line, "NDIRS %lu", &v) == 1 && (int)v != NDIRS) { fprintf(stderr, "resume: NDIRS differs\n"); exit(2); }
    if (sscanf(line, "STRIPE %lu", &v) == 1 && v != STRIPE) { fprintf(stderr, "resume: STRIPE differs\n"); exit(2); }
    if (sscanf(line, "PRIME %lu", &v) == 1) { PRIME = v; if (PRIME) resid_init(&RC, PRIME); }
    if (sscanf(line, "CHAIN %lx %lu", &v, &n) == 2) { CHAIN = v; NCKPT = n; }
    size_t tr = 0;
    if (sscanf(line, "E %79s %79s %zu %zu %lu %zu", key, file, &n, &cap, &res, &tr) >= 5) {
      dnum_t *d = calloc(1, sizeof *d); snprintf(d->name, sizeof d->name, "%s", file);
      d->n = n; d->cap = cap; d->res = res; d->trunc = tr;
      d->o = ooc_obj_named(DIRS, NDIRS, d->name, cap * 8, STRIPE, DIRECT, 2);
      if (!d->o) { fprintf(stderr, "resume: missing files for %s (%s)\n", key, file); exit(2); }
      snprintf(MAN[NMAN].key, sizeof MAN[NMAN].key, "%s", key); MAN[NMAN].d = d; NMAN++;
    }
    if (!strncmp(line, "END", 3)) ok = 1;
  }
  fclose(f);
  if (!ok) { fprintf(stderr, "resume: manifest incomplete\n"); exit(2); }
  for (int j = 0; j < nsl; j++) { int i = man_find(SL[j].key); if (i >= 0) { MAN[i].hc = 1; MAN[i].cs = SL[j].cs; } }
  for (int k = 0; k < NDROP; k++) {            // -drop KEY|FILE: forget an entry (e.g. one that failed its residue check)
    int i = man_find(DROP[k]);
    if (i < 0) for (int j = 0; j < NMAN; j++) if (!strcmp(MAN[j].d->name, DROP[k])) i = j;
    if (i < 0) { fprintf(stderr, "resume: -drop %s: no such entry\n", DROP[k]); exit(2); }
    fprintf(stderr, "resume: dropping %s (%s); its subtree will be recomputed\n", MAN[i].key, MAN[i].d->name);
    char dk[80]; snprintf(dk, sizeof dk, "%s", MAN[i].key);
    dnum_t *d = MAN[i].d; MAN[i] = MAN[--NMAN]; dnum_free(d);
    if (!strchr(dk, '+')) man_drop_locked(dk, 0);     // [DISK] sums: the other addends of that value go with it
  }
  if (NDROP) { pthread_mutex_lock(&MLOCK); man_write_locked(); pthread_mutex_unlock(&MLOCK); }
  if (PRIME) {                                  // every entry against its recorded residue, before anything uses it
    double t0 = now(), bytes = 0; int bad = 0;
    for (int i = 0; i < NMAN; i++) {
      bytes += 8.0 * MAN[i].d->n;
      if (dresid(MAN[i].d) != MAN[i].d->res) { fprintf(stderr, "INTEGRITY FAILURE: checkpoint entry %s (%s) does not match its residue; resume with -drop %s\n", MAN[i].key, MAN[i].d->name, MAN[i].key); bad++; }
    }
    if (DLOG) { fprintf(DLOG, "%.3f resume verified %d entries, %.1f GB in %.1f s, %d bad\n", now(), NMAN, bytes / 1e9, now() - t0, bad); fflush(DLOG); }
    if (bad) exit(3);
  }
  if (msums != DSUMS) { fprintf(stderr, "resume: the run was started %s sums at the disk depths; resume the same way (-NOSUM turns them off)\n", msums ? "with" : "without"); exit(2); }
  if (DLOG) { fprintf(DLOG, "%.3f resume from ckpt %lu, %d entries, chain %016lx\n", now(), (unsigned long)NCKPT, NMAN, (unsigned long)CHAIN); fflush(DLOG); }
  return 1;
}

// ---- disk powers: P_K = P_floor(K/2)^2 (x 3^64 if K is odd); the half is a RAM power below RAMK
// low limbs each disk power needs (0 = all), from the slots, pushed down the squaring chain K -> K/2
static uint64_t DPL_K[4096]; static size_t DPL_L[4096]; static int NDPL;
static size_t *dplen(uint64_t K) { for (int i = 0; i < NDPL; i++) if (DPL_K[i] == K) return &DPL_L[i]; DPL_K[NDPL] = K; DPL_L[NDPL] = SIZE_MAX; return &DPL_L[NDPL++]; }   // SIZE_MAX: not set
static void dplen_plan(void) {
  for (int d = 0; d < DD; d++) for (int i = 0; i < NPW[d]; i++) if (PW[d][i].needed) {
    size_t *L = dplen(PW[d][i].K), want = PW[d][i].pfull ? 0 : PW[d][i].plen;
    *L = *L == SIZE_MAX ? want : (*L == 0 || want == 0 ? 0 : (*L > want ? *L : want));
  }
  for (int pass = 0; pass < 64; pass++)                       // propagate to the half powers (fixed point)
    for (int i = 0; i < NDPL; i++) if (DPL_K[i] / 2 > RAMK && DPL_L[i] != SIZE_MAX) {
      size_t *H = dplen(DPL_K[i] / 2), w = DPL_L[i];
      *H = *H == SIZE_MAX ? w : (*H == 0 || w == 0 ? 0 : (*H > w ? *H : w));
    }
}
static uint64_t PRE_K, PRE_L, PRIME2; static int PRE_TH, PRE_BAD;
static void pretest_square(uint64_t K, const dnum_t *h, size_t hn, const dnum_t *sq, double secs);
static dnum_t *dpow3(uint64_t K) {
  for (int i = 0; i < NDPOW; i++) if (DPOW_K[i] == K) return DPOW_D[i];
  char key[64]; snprintf(key, sizeof key, "P%lu", (unsigned long)K);
  dnum_t *m = man_get(key);
  if (m) { DPOW_K[NDPOW] = K; DPOW_D[NDPOW] = m; NDPOW++; return m; }
  size_t L = *dplen(K); if (L == SIZE_MAX) L = 0;                      // keep only the low L limbs (0: all)
  dnum_t *h;
  if (K / 2 <= RAMK) { pc_t *e = pow3(K / 2); char nm[64]; snprintf(nm, sizeof nm, "q%lu", (unsigned long)(K / 2)); h = dstore(nm, e->p, e->n); }
  else h = dpow3(K / 2);
  if (h->trunc && (!L || L > h->trunc)) dfail("half power stored too short", h->name);
  size_t hn = L && h->n > L ? dnorm(dv(h, 0, L)) : h->n;
  char nm[64]; snprintf(nm, sizeof nm, "s%lu", (unsigned long)K);
  if (K == PRE_K && PRE_TH) OOCTH = PRE_TH;
  double tq = now();
  dnum_t *sq = dmul(nm, dv(h, 0, hn), dv(h, 0, hn), L, 0, 0, 0);          // (h mod 2^L)^2 mod 2^L
  if (K == PRE_K) pretest_square(K, h, hn, sq, now() - tq);
  if (K / 2 <= RAMK) dnum_free(h);
  dnum_t *P = sq;
  if (K & 1) {
    snprintf(nm, sizeof nm, "p%lu", (unsigned long)K); P = dmul3_64(nm, sq); dnum_free(sq);
    if (L && P->n > L) { P->n = dnorm(dv(P, 0, L)); if (PRIME) P->res = dresid(P); }
  }
  P->trunc = L;
  if (VERB) fprintf(stderr, "disk power K=%lu: %zu limbs%s\n", (unsigned long)K, P->n, L ? " (truncated)" : "");
  man_put(key, P);
  DPOW_K[NDPOW] = K; DPOW_D[NDPOW] = P; NDPOW++;
  return P;
}

// ---- the disk recursion
typedef struct { dval_t q; dview_t p; size_t bl, an_max; char name[64]; dnum_t *T; uint64_t rq; pthread_t th; } dprod_t;
static cpu_set_t ALLBUT0; static int HAVE_ALLBUT0;
static int DCPUS; static cpu_set_t DISKSET; static int HAVE_DISKSET;   // [DISK] -DC n: the disk products' own cpus
static void unpin_self(void) {     // threads made by the (pinned) main thread inherit its cpu; give them the rest
  if (HAVE_DISKSET) pthread_setaffinity_np(pthread_self(), sizeof DISKSET, &DISKSET);
  else if (HAVE_ALLBUT0) pthread_setaffinity_np(pthread_self(), sizeof ALLBUT0, &ALLBUT0);
}
static void *dprod_main(void *v) {
  unpin_self(); dprod_t *j = v; double t0 = now(); size_t an = dval_n(&j->q);
  if (DLOG) { pthread_mutex_lock(&DLOCK); fprintf(DLOG, "%.3f product %s start %zu x %zu limbs, %d addends\n", t0, j->name, an, j->p.n, j->q.k); fflush(DLOG); pthread_mutex_unlock(&DLOCK); }   // [DISK] for the rehearsal's time line
  j->T = dmulv(j->name, &j->q, j->p, j->bl, &j->rq, 0, j->an_max);
  if (DLOG) { pthread_mutex_lock(&DLOCK); fprintf(DLOG, "%.3f product %s end %.1f s, %.2f GB out\n", now(), j->name, now() - t0, (an + j->p.n) * 8 / 1e9); fflush(DLOG); pthread_mutex_unlock(&DLOCK); }
  char k[72]; snprintf(k, sizeof k, "T%s", j->name + 1); man_put(k, j->T); return 0;
}
static dval_t dB(int d, dval_t r, uint64_t K, size_t bl, const char *path, uint64_t *rr, cert_sum_t *cs);
static void seg_check_v(const char *key, const dval_t *in, const dval_t *out, size_t prelen, const cert_sum_t *s, uint64_t steps);

// out = H^(64K)(in) [mod 2^(64 bl)]; *rin receives the residue of the input as read
// ---- certificate: residues of numbers from their bytes (libcert's own residue code, its 4 primes), in parallel
// chunks; also the residue of the first `pre` limbs (the next segment's input) in the same pass.
static void cres_add(uint64_t acc[CERT_NP], const uint64_t r[CERT_NP], uint64_t at) {   // acc += r 2^(64 at)
  uint64_t zero[CERT_NP] = {0}, t[CERT_NP]; const uint64_t *p = cert_primes(CERT);
  cert_resid_join(CERT, zero, at, r, t);
  for (int k = 0; k < CERT_NP; k++) { acc[k] += t[k]; if (acc[k] >= p[k]) acc[k] -= p[k]; }
}
static void cres(dview_t v, const limb *mem, size_t n, size_t pre, uint64_t all[CERT_NP], uint64_t pfx[CERT_NP]) {
  // v (on disk) or mem (in RAM): all = residue of n limbs, pfx = of the first min(pre, n)
  if (pre > n) pre = n;
  size_t nch = (n + DCH - 1) / DCH; uint64_t (*ra)[CERT_NP] = calloc(nch + 1, sizeof *ra), (*rp)[CERT_NP] = calloc(nch + 1, sizeof *rp);
  #pragma omp parallel num_threads(DADDTH)
  {
    limb *vb = mem ? 0 : aligned_alloc(4096, DCH * 8);
    #pragma omp for schedule(dynamic, 1)
    for (size_t c = 0; c < nch; c++) {
      size_t w = c * DCH, len = n - w < DCH ? n - w : DCH;
      const limb *x = mem ? mem + w : vb;
      if (!mem) drw(v, w, vb, len, 0);
      uint64_t r[CERT_NP], z[CERT_NP] = {0};
      cert_resid(CERT, x, len, r); cres_add(ra[c], r, w);
      if (pre > w && pre < w + len) { cert_resid(CERT, x, pre - w, r); cres_add(rp[c], r, w); }
      else if (pre >= w + len) memcpy(rp[c], ra[c], sizeof rp[c]);
      (void)z;
    }
    free(vb);
  }
  memset(all, 0, CERT_NP * 8); if (pfx) memset(pfx, 0, CERT_NP * 8);
  for (size_t c = 0; c < nch; c++) { cres_add(all, ra[c], 0); if (pfx) cres_add(pfx, rp[c], 0); }
  free(ra); free(rp);
}
static int is_edge(const char *path) { if (path[0] != 'r') return 0; for (const char *c = path + 1; *c; c++) if (*c != '1') return 0; return 1; }
// one segment: the whole number `out` (o limbs; disk view or RAM) after `steps` steps from `in` (limbs; disk or RAM)
static double CERT_SEGT;
static void seg_check(const char *key, int last, dview_t in, const limb *inm, size_t inn, dview_t out, const limb *outm, size_t on,
                      size_t prelen, const cert_sum_t *s, uint64_t steps) {
  double t0 = now(), tm = mt0();
  seg_t g; memset(&g, 0, sizeof g); snprintf(g.key, sizeof g.key, "%s", key);
  g.last = last; g.steps = steps; g.s = *s; g.prelen = prelen;
  cres(in, inm, inn, 0, g.rin, 0);
  cres(out, outm, on, prelen, g.rout, g.rpre);
  if (last) { g.nlow = (int)(RUN_BL < 64 ? RUN_BL : 64);
    for (int k = 0; k < g.nlow; k++) { limb x = 0; if ((size_t)k < on) { if (outm) x = outm[k]; else drw(out, k, &x, 1, 0); } g.low[k] = x; } }
  int ok = s->steps == steps && cert_check(CERT, g.rin, g.rout, s);
  double dt = now() - t0; CERT_SEGT += dt;
  if (VERB) fprintf(stderr, "certificate segment %s: %s (%lu steps, %.2f TB out, residues %.1f s)\n", key, ok ? "OK" : "FAILED", (unsigned long)steps, on * 8 / 1e12, dt);
  if (DLOG) { fprintf(DLOG, "%.3f certificate segment %s %s steps %lu out_limbs %zu resid_s %.1f\n", now(), key, ok ? "OK" : "FAILED", (unsigned long)steps, on, dt); fflush(DLOG); }
  if (!ok) dfail("certificate segment does not check (recompute it: resume with -drop of its A entry)", key);
  seg_put(&g);
  mt1(MT_SEG, tm, (inn + on) * 8);
}

static dval_t dA(int d, dval_t in, uint64_t K, size_t bl, const char *path, uint64_t *rin, cert_sum_t *cs) {
  char kA[72], kB[72], kT[72];
  snprintf(kA, sizeof kA, "A%s", path); snprintf(kB, sizeof kB, "B%s", path); snprintf(kT, sizeof kT, "T%s", path);
  if (cs) cert_zero(cs);
  { dval_t m; if (man_get_val(kA, &m)) { if (rin) *rin = RNONE; if (cs) man_cs(kA, cs); return m; } }   // finished before a restart
  int one = in.k == 1; dview_t i0 = in.a[0];
  size_t n = dval_max(&in), nin = n;      // one addend: its exact length, as before; a sum: the longest addend
  double tm = mt0();
  if (bl) { if (n > K + bl) n = one ? dnorm(dv(i0.d, i0.off, K + bl)) : K + bl; if (bl >= n + !one + (size_t)(K * LOG2_15) + 2) bl = 0; }
  if (SEG && is_edge(path) && !bl) dfail("certificate segments need the right edge truncated (-b 1)", path);
  size_t qn = n > K ? n - K : 0, rn = n > K ? (one ? dnorm(dv(i0.d, i0.off, K)) : K) : n;
  mt1(MT_NORM, tm, 0);
  dprod_t J; memset(&J, 0, sizeof J);
  if (qn) {
    tm = mt0(); pw_t *s = getpow(d, K); mt1(MT_POW, tm, 0);
    size_t pn = s->dp->n;
    if (s->dp->trunc && (!bl || bl > s->dp->trunc)) dfail("disk power stored too short for this use", s->dp->name);
    if (bl && pn > bl) pn = dnorm(dv(s->dp, 0, bl));
    if (bl && qn > bl) qn = one ? dnorm(dv(i0.d, i0.off + K, bl)) : bl;
    J.q = dval_range(&in, K, qn); J.p = dv(s->dp, 0, pn); J.bl = bl; J.an_max = (size_t)(K * LOG2_3) + 8;
    snprintf(J.name, sizeof J.name, "t%s", path);
    J.T = man_get(kT); J.rq = RNONE;
    tm = mt0(); if (!J.T) pthread_create(&J.th, 0, dprod_main, &J); mt1(MT_SPAWN, tm, 0);
    if (SEG && is_edge(path)) {          // the final low limbs get 3^(64K) q from this node: keep q for the check
      qrec_t q; memset(&q, 0, sizeof q); snprintf(q.key, sizeof q.key, "%s", path); q.K = K;
      q.nq = (int)(qn < 64 ? qn : 64); if (J.q.k == 1) drw(J.q.a[0], 0, q.q, q.nq, 0); else dval_low(&J.q, (size_t)q.nq, q.q); q_put(&q);
    }
  }
  uint64_t rr = RNONE;
  cert_sum_t csb; cert_zero(&csb);
  dval_t b;
  if (man_get_val(kB, &b)) man_cs(kB, &csb);
  else b = dB(d, dval_range(&in, 0, rn), K, bl, path, &rr, &csb);
  char nm[64]; snprintf(nm, sizeof nm, "n%s", path);
  dval_t out;
  if (qn) {
    tm = mt0(); if (J.th) pthread_join(J.th, 0); mt1(MT_JOIN, tm, 0);
    if (!DSUMS && b.k == 1) {          // the node's add, as before
      double t0 = now(); uint64_t ra = 0, rb = 0;
      tm = mt0();
      dnum_t *o = dadd(nm, b.a[0], dv(J.T, 0, J.T->n), bl, &ra, &rb);
      mt1(MT_ADD, tm, (b.a[0].n + J.T->n + o->n) * 8);
      if (PRIME && (ra != b.a[0].d->res || rb != J.T->res)) dfail("read residue (add input)", nm);
      DSTAT_ADD += now() - t0;
      man_put_cs(kA, o, CERT ? &csb : 0); man_del(kT, 0); man_del(kB, 0);
      out = dval1(dv(o, 0, o->n));
    } else {                           // [DISK] sums: no add; the node's value is its product and the subtree's addends
      if (b.k + 1 > DVMAX) dfail("value with more addends than DVMAX", nm);
      memset(&out, 0, sizeof out); out.a[out.k++] = dv(J.T, 0, J.T->n);
      for (int i = 0; i < b.k; i++) out.a[out.k++] = b.a[i];
      man_set_val(kA, &out, CERT ? &csb : 0, kT, kB);
      pthread_mutex_lock(&DLOCK); DSTAT_SUMKEPT++; if ((size_t)out.k > DSTAT_SUMMAX) DSTAT_SUMMAX = out.k; pthread_mutex_unlock(&DLOCK);
    }
  } else { out = b; man_rekey_val(kB, kA, 0); }
  if (cs) *cs = csb;                  // the q part adds no steps: the subtree's sum
  if (rin) {                 // residue of the input as consumed: low parts (read by the subtree) + q 2^(64K)
    uint64_t r = rr;
    if (bl || n != nin || rr == RNONE || (qn && J.rq == RNONE)) r = RNONE;
    else if (qn && PRIME) r = r_addmod(r, resid_shift(&RC, J.rq, K), PRIME);
    *rin = r;
  }
  NNODE[d]++;
  return out;
}
// [DISK] the RAM subtree's input and output buffers, kept from one subtree to the next: a fresh malloc of GBs per
// subtree meant first-touch page faults on the main thread inside the chain and, at free, an munmap whose TLB
// shootdowns interrupt every cpu of the process (the pipeline's stages too). Grown when needed (pages touched in
// parallel on the chain pool), and zeroed in parallel on reuse, so the subtree sees what a fresh allocation gave it.
// env DSUB_FRESH=1: the old malloc/free per subtree.
#include <sys/mman.h>
static limb *RS_X, *RS_O; static size_t RS_XN, RS_ON;
static void rs_zero(limb *b, size_t n) {
  size_t nch = (n + DCH - 1) / DCH;
  #pragma omp parallel for schedule(dynamic, 1) num_threads(DADDTH)
  for (size_t c = 0; c < nch; c++) { size_t w = c * DCH, len = n - w < DCH ? n - w : DCH; memset(b + w, 0, len * 8); }
}
static limb *rs_get(limb **b, size_t *cap, size_t need) {
  if (*cap < need) {
    if (*b) munmap(*b, *cap * 8);
    size_t sz = (need * 8 + ((size_t)2 << 20) - 1) & ~(((size_t)2 << 20) - 1);
    void *m = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) { fprintf(stderr, "out of memory (RAM subtree buffer, %zu limbs)\n", need); exit(1); }
    madvise(m, sz, MADV_HUGEPAGE);
    *b = m; *cap = sz / 8;
  }
  rs_zero(*b, need);
  return *b;
}
// B on disk: r < 2^(64K). With SEG on the right edge: the first child is whole and ends a certificate segment;
// at the first RAM depth the second child is whole too (the last segment).
static dval_t dB(int d, dval_t r, uint64_t K, size_t bl, const char *path, uint64_t *rr, cert_sum_t *cs) {
  uint64_t k1 = split(K);
  char p0[64], p1[64]; snprintf(p0, sizeof p0, "%s0", path); snprintf(p1, sizeof p1, "%s1", path);
  int seg = SEG && bl && is_edge(path);
  cert_sum_t s0, s1; cert_zero(&s0); cert_zero(&s1);
  if (d + 1 >= DD) {                                  // the whole subtree in RAM
    static int fresh = -1; if (fresh < 0) fresh = getenv("DSUB_FRESH") != 0;
    size_t rn = dval_n(&r);              // [DISK] sums: the low parts' sum may pass K limbs by one
    size_t ocap = rn + bl + K + (size_t)(K * LOG2_15) + 8 + PSLACK;
    double tm = mt0();
    limb *x = fresh ? xalloc(rn + 2) : rs_get(&RS_X, &RS_XN, rn + 2);
    limb *o = fresh ? xalloc(ocap) : rs_get(&RS_O, &RS_ON, ocap);
    mt1(MT_ALLOC, tm, (rn + 2 + ocap) * 8);
    tm = mt0(); uint64_t res = dval_load(&r, x, rn); if (rr) *rr = res; mt1(MT_LOAD, tm, rn * 8);
    size_t on = 0;
    double ta = mt0();
    if (CERT) { cert_sum_t t; cert_take(CERT, &t); if (t.steps) dfail("certificate: leaves logged outside a RAM subtree", path); }
    if (rn) {
      m3_quiesce(d, TMP[d]);                          // M3: whole numbers in and out of the RAM subtree, as before
      size_t m = A(d + 1, x, norm(x, rn), k1, TMP[d], seg ? 0 : bl ? bl + (K - k1) : 0);
      if (CERT) cert_take(CERT, &s0);
      if (seg) {
        m = m3_drain(TMP[d], m);
        size_t n1 = m < K - k1 + bl ? m : norm(TMP[d], K - k1 + bl);
        seg_check(p0, 0, (dview_t){0}, x, rn, (dview_t){0}, TMP[d], m, K - k1 + bl, &s0, 64 * k1);
        on = m3_drain(o, A(d + 1, TMP[d], n1, K - k1, o, 0));
        if (CERT) cert_take(CERT, &s1);
        seg_check(p1, 1, (dview_t){0}, TMP[d], n1, (dview_t){0}, o, on, 0, &s1, 64 * (K - k1));
      } else {
        on = m3_drain(o, A(d + 1, TMP[d], m, K - k1, o, bl));
        if (CERT) cert_take(CERT, &s1);
      }
    }
    if (CERT) cert_join(CERT, &s0, &s1, cs);
    mt1(MT_RAMA, ta, 0);
    char nm[64], kb[72]; snprintf(nm, sizeof nm, "b%s", path); snprintf(kb, sizeof kb, "B%s", path);
    if (DLOG) { pthread_mutex_lock(&DLOCK); fprintf(DLOG, "%.3f subtree %s done %lu steps %.1f s\n", now(), path, (unsigned long)(64 * K), now() - ta); fflush(DLOG); pthread_mutex_unlock(&DLOCK); }   // [DISK]
    tm = mt0(); dnum_t *out = dstore(nm, o, on); mt1(MT_STORE, tm, on * 8);
    tm = mt0(); if (fresh) { free(x); free(o); } mt1(MT_FREE, tm, 0);
    man_put_cs(kb, out, CERT ? cs : 0);
    return dval1(dv(out, 0, out->n));
  }
  uint64_t r0 = RNONE, r1 = RNONE;
  char ka0[72], ka1[72], kb[72]; snprintf(ka0, sizeof ka0, "A%s", p0); snprintf(ka1, sizeof ka1, "A%s", p1); snprintf(kb, sizeof kb, "B%s", path);
  int memo0 = man_get(ka0) != 0;
  dval_t c0 = dA(d + 1, r, k1, seg ? 0 : bl ? bl + (K - k1) : 0, p0, &r0, &s0);
  if (seg && !(memo0 && seg_get(p0))) seg_check_v(p0, &r, &c0, K - k1, &s0, 64 * k1);
  dval_t c1 = dA(d + 1, c0, K - k1, bl, p1, &r1, &s1);
  if (PRIME && r1 != RNONE && r1 != dval_res(&c0)) dfail("read residue", c0.a[0].d->name);
  if (CERT) cert_join(CERT, &s0, &s1, cs);
  man_rekey_val(ka1, kb, CERT ? cs : 0); man_del_val(ka0, 0);
  if (rr) *rr = r0;
  return c1;
}
// [DISK] sums: certificate residues of a value = the sum of its addends' residues; pfx: of the first pre limbs
static void dval_cres(const dval_t *v, size_t pre, uint64_t all[CERT_NP], uint64_t pfx[CERT_NP]) {
  memset(all, 0, CERT_NP * 8); if (pfx) memset(pfx, 0, CERT_NP * 8);
  for (int i = 0; i < v->k; i++) { uint64_t a[CERT_NP], p[CERT_NP]; cres(v->a[i], 0, v->a[i].n, pre, a, pfx ? p : 0); cres_add(all, a, 0); if (pfx) cres_add(pfx, p, 0); }
}
// seg_check for a disk-level segment whose input and output are sums (never the last segment)
static void seg_check_v(const char *key, const dval_t *in, const dval_t *out, size_t prelen, const cert_sum_t *s, uint64_t steps) {
  if (in->k == 1 && out->k == 1) { seg_check(key, 0, in->a[0], 0, in->a[0].n, out->a[0], 0, out->a[0].n, prelen, s, steps); return; }
  double t0 = now(), tm = mt0();
  seg_t g; memset(&g, 0, sizeof g); snprintf(g.key, sizeof g.key, "%s", key);
  g.last = 0; g.steps = steps; g.s = *s; g.prelen = prelen;
  dval_cres(in, 0, g.rin, 0);
  dval_cres(out, prelen, g.rout, g.rpre);
  int ok = s->steps == steps && cert_check(CERT, g.rin, g.rout, s);
  double dt = now() - t0; CERT_SEGT += dt; size_t on = dval_n(out);
  if (VERB) fprintf(stderr, "certificate segment %s: %s (%lu steps, %.2f TB out in %d addends, residues %.1f s)\n", key, ok ? "OK" : "FAILED", (unsigned long)steps, on * 8 / 1e12, out->k, dt);
  if (DLOG) { fprintf(DLOG, "%.3f certificate segment %s %s steps %lu out_limbs %zu addends %d resid_s %.1f\n", now(), key, ok ? "OK" : "FAILED", (unsigned long)steps, on, out->k, dt); fflush(DLOG); }
  if (!ok) dfail("certificate segment does not check (recompute it: resume with -drop of its A entry)", key);
  seg_put(&g);
  mt1(MT_SEG, tm, (dval_n(in) + on) * 8);
}
// [DISK] sums: the root's value added up once (mod 2^(64 bl) if bl), as one dnum outside the manifest
static dnum_t *dval_sum(const char *name, const dval_t *v, size_t bl) {
  dnum_t *acc = 0;
  for (int i = 1; i < v->k; i++) {
    char nm[64]; snprintf(nm, sizeof nm, "%s%d", name, i); uint64_t ra = 0, rb = 0;
    dview_t a = acc ? dv(acc, 0, acc->n) : v->a[0];
    dnum_t *o = dadd(nm, a, v->a[i], bl, &ra, &rb);
    if (PRIME && !bl && (ra != a.d->res || rb != v->a[i].d->res)) dfail("read residue (sum)", nm);
    if (acc) dnum_free(acc);
    acc = o;
  }
  return acc;
}
// end of the run: the whole-run certificate (no -b), or every segment, their links and the final low limbs (-b)
static void dcert_final(dnum_t *root, const cert_sum_t *rcs, uint64_t K, size_t bl) {
  double t0 = now(); uint64_t nl = 0, stl = 0; cert_stats(CERT, &nl, &stl);
  cert_sum_t t; cert_take(CERT, &t); if (t.steps) dfail("certificate: leaves logged after the last subtree", "r");
  limb x0l[2]; dload(dv(MAN[man_find("X")].d, 0, MAN[man_find("X")].d->n), x0l);
  size_t x0n = MAN[man_find("X")].d->n;
  uint64_t rx[CERT_NP]; cert_resid(CERT, x0l, x0n, rx);
  int ok = 1, nseg = 0; char why[160] = "";
  { uint64_t sv[2], rr[CERT_NP];                                    // the first N mod 64 steps, by the checker itself
    if (!cert_start(CERT, RUN_X, (unsigned)(RUN_N % 64), sv, rr) || memcmp(rr, rx, sizeof rr) || sv[0] != x0l[0] || (x0n > 1 ? x0l[1] : 0) != sv[1]) {
      ok = 0; snprintf(why, sizeof why, "the stored start is not H^(N mod 64)(X)"); } }
  if (!bl) {
    uint64_t ro[CERT_NP]; cres(dv(root, 0, root->n), 0, root->n, 0, ro, 0);
    ok = ok && rcs->steps == 64 * K && cert_check(CERT, rx, ro, rcs); nseg = 1;
    if (!ok) snprintf(why, sizeof why, "whole run");
  } else {
    // the segments: the first child of each right-edge disk node r, r1, r11, ..., and the last piece r1^DD
    char key[80] = "r"; const uint64_t *prev = rx; uint64_t total = 0;
    mpz_t acc, t3, mod; mpz_init(acc); mpz_init(t3); mpz_init(mod); mpz_setbit(mod, 64 * bl);
    for (int j = 0; j <= DD && ok; j++) {
      char sk[80]; snprintf(sk, sizeof sk, "%s%s", key, j < DD ? "0" : "");
      const seg_t *g = seg_get(j < DD ? sk : key);
      if (!g) { ok = 0; snprintf(why, sizeof why, "segment %s missing", j < DD ? sk : key); break; }
      if (memcmp(g->rin, prev, sizeof g->rin)) { ok = 0; snprintf(why, sizeof why, "segment %s does not start where the one before ends", g->key); break; }
      if (g->s.steps != g->steps || !cert_check(CERT, g->rin, g->rout, &g->s)) { ok = 0; snprintf(why, sizeof why, "segment %s", g->key); break; }
      if ((j == DD) != g->last) { ok = 0; snprintf(why, sizeof why, "segment %s: wrong kind", g->key); break; }
      total += g->steps; prev = g->rpre; nseg++;
      if (j == DD) { mpz_import(t3, g->nlow, -1, 8, 0, 0, g->low); mpz_add(acc, acc, t3); }
      if (j < DD) strcat(key, "1");
    }
    if (ok && total != 64 * K) { ok = 0; snprintf(why, sizeof why, "segments cover %lu of %lu steps", (unsigned long)total, (unsigned long)(64 * K)); }
    // low limbs of the result: the last piece, plus 3^(64 K) q for every right-edge node whose input had high limbs
    for (int i = 0; ok && i < NQRECS; i++) {
      mpz_t b, q; mpz_init_set_ui(b, 3); mpz_init(q);
      mpz_powm_ui(t3, b, 64 * QRECS[i].K, mod); mpz_import(q, QRECS[i].nq, -1, 8, 0, 0, QRECS[i].q);
      mpz_mul(q, q, t3); mpz_add(acc, acc, q); mpz_clear(b); mpz_clear(q);
    }
    mpz_mod(acc, acc, mod);
    limb lo[64] = {0}; size_t ln = root->n < bl ? root->n : bl; dload(dv(root, 0, ln), lo);
    mpz_import(t3, ln, -1, 8, 0, 0, lo);
    if (ok && mpz_cmp(acc, t3)) { ok = 0; snprintf(why, sizeof why, "the result's low limbs differ from the certified pieces"); }
    mpz_clear(acc); mpz_clear(t3); mpz_clear(mod);
  }
  fprintf(stderr, "certificate: %s (%lu steps: the first %lu by the checker, %lu certified, %d segment%s, %lu leaves, %d checker threads, chain waited %lu times, residues %.1f s, final %.1f s)%s%s\n",
          ok ? "OK" : "FAILED", (unsigned long)RUN_N, (unsigned long)(RUN_N % 64), (unsigned long)(64 * K), nseg, nseg == 1 ? "" : "s", (unsigned long)nl, CERTTH, (unsigned long)stl, CERT_SEGT, now() - t0,
          ok ? "" : ": ", why);
  if (DLOG) { fprintf(DLOG, "%.3f certificate %s segments %d %s\n", now(), ok ? "OK" : "FAILED", nseg, why); fflush(DLOG); }
  if (!ok) { fprintf(stderr, "INTEGRITY FAILURE: run certificate\n"); exit(3); }
}

// ---- startup check of every disk product shape the run will meet (from mark()'s size walk, upper bounds): node
// products q x 3^K (truncated where the node is), the cached-transform plan of a power where one may be built, and
// the squarings that build the disk powers. Each is checked by ooc_plan_limits; any shape outside a limit stops the
// run here (exit 2) instead of mid-run. -plan prints the table and exits; -v prints it too.
static int PLANONLY; static double RAM_DNEED[MAXD];   // largest product RAM need per disk depth ([MAXD-1]: power builds)
typedef struct { const char *kind; int d; uint64_t K; size_t an, bn, bl, bhat_max; } shape_t;
static int dplan_one(const shape_t *s, double dfree, int print, double *maxstore) {
  ooc_cfg_t cfg = {0}; cfg.threads = OOCTH; cfg.mem = OOCMEM; cfg.bhat = !strcmp(s->kind, "bhat");   // [DISK]
  if (DSUMS && s->d >= 0) cfg.kmax = DD + 2;                       // [DISK] sums: CRT headroom for a sum of addends
  ooc_limits_t L; char why[200];
  size_t a = s->an >= s->bn ? s->an : s->bn, b = s->an >= s->bn ? s->bn : s->an;
  double need; prod_plan(s->an, s->bn, s->bhat_max, &cfg, &need);   // the threads and buffers it will get
  int th = OOCTH, rv = ooc_plan_limits(a, b, &cfg, &L, why, sizeof why);
  if (s->d >= 0 && need > RAM_DNEED[s->d]) RAM_DNEED[s->d] = need;
  if (s->d < 0 && need > RAM_DNEED[MAXD - 1]) RAM_DNEED[MAXD - 1] = need;
  double store = (double)L.store_bytes;
  if (rv == 1 && s->d >= 0 && s->d < MAXD) {   // [DISK] T(a) store (bhat plan: one of its two), or both stores without a cached transform
    double sa = !strcmp(s->kind, "bhat") ? store / 2 : (s->bhat_max ? 0 : store);
    if (sa > STNEED[s->d]) STNEED[s->d] = (size_t)sa;
  }
  if (rv == 1 && store > dfree) { rv = -1; snprintf(why, sizeof why, "transform stores %.2f TB > %.2f TB free on the drives", store / 1e12, dfree / 1e12); }
  if (rv == 1 && store > *maxstore) *maxstore = store;
  if (print > 0 || (rv != 1 && print == 0))
    fprintf(stderr, "%-6s %2d %14lu %14zu %14zu %14zu %7.2f | %lu %3lu %2lu %2lu %2lu %2lu %6.1f %5.1f %5.1f %8.3f %6.2f %6.2f %3d %6.0f %s\n",
            s->kind, s->d, (unsigned long)s->K, s->an, s->bn, s->bl, (s->an + s->bn) * 8 / 1e12,
            L.np, L.bits, L.l1, L.l2, L.Lt, L.adic, L.prod_bits, L.headroom_bits, L.idx_bits, store / 1e12,
            L.thread_bytes / 1e9, L.oh_bytes / 1e9, th, need / 1e9, rv == 1 ? "ok" : why);
  return rv == 1;
}
static void dplan_check(void) {
  static shape_t S[1 << 14]; int ns = 0;
  #define ADD(k_, d_, K_, a_, b_, l_, m_) do { shape_t t = {k_, d_, K_, a_, b_, l_, m_}; int dup = 0; \
    for (int u = 0; u < ns; u++) if (S[u].kind == t.kind && S[u].d == t.d && S[u].an == t.an && S[u].bn == t.bn) dup = 1; \
    if (!dup && ns < (1 << 14) && t.an + t.bn > DSMALL) S[ns++] = t; } while (0)
  for (int i = 0; i < NSEEN; i++) {
    int d = SEEN[i].d; uint64_t K = SEEN[i].K; size_t n = SEEN[i].n, bl = SEEN[i].bl;
    if (d >= DD || n <= K) continue;
    size_t qn = n - K; if (bl && qn > bl) qn = bl;
    size_t pf = (size_t)(K * LOG2_3) + 1, L = *dplen(K); if (L == SIZE_MAX) L = 0;
    size_t ps = L && L < pf ? L : pf, pn = bl && ps > bl ? bl : ps;
    size_t an_max = (size_t)(K * LOG2_3) + 8;
    int bh = (!BHAT_D || K <= KMAX[BHAT_D]) && pn == ps && qn <= an_max && !(d < 64 && (BHAT_NO >> d & 1));   // [DISK] -HX
    ADD("node", d, K, qn, pn, bl, bh ? an_max : 0);
    if (bh) ADD("bhat", d, K, an_max, pn, (size_t)0, an_max);
  }
  for (int i = 0; i < NDPL; i++) for (uint64_t K = DPL_K[i]; K / 2 > 0 && K > RAMK; K /= 2) {
    size_t L = *dplen(K); if (L == SIZE_MAX) L = 0;
    size_t hn = (size_t)((K / 2) * LOG2_3) + 1; if (L && hn > L) hn = L;
    ADD("square", -1, K, hn, hn, L, (size_t)0);
  }
  #undef ADD
  double dfree = 0; for (int i = 0; i < NDIRS; i++) { struct statvfs v; if (!statvfs(DIRS[i], &v)) dfree += (double)v.f_bavail * v.f_frsize; }
  int print = VERB || PLANONLY, bad = 0; double maxstore = 0;
  double tot = 0;
  #define RAMTOT() do { memset(RAM_DNEED, 0, sizeof RAM_DNEED); tot = 0; bad = 0; maxstore = 0; \
    for (int i = 0; i < ns; i++) bad += !dplan_one(&S[i], dfree, -1, &maxstore); \
    for (int d = 0; d < MAXD; d++) tot += RAM_DNEED[d]; } while (0)
  RAMTOT();
  if (RAM_BUDGET > 0 && tot > RAM_BUDGET && OOCTH > RAM_MINTH) {   // largest -O for which one product per disk depth + a power build fit
    int lo = RAM_MINTH, hi = OOCTH - 1;
    while (lo < hi) { OOCTH = (lo + hi + 1) / 2; RAMTOT(); if (tot <= RAM_BUDGET) lo = OOCTH; else hi = OOCTH - 1; }
    OOCTH = lo; RAMTOT();
  }
  #undef RAMTOT
  if (print) fprintf(stderr, "disk product shapes (%d), per-thread buffers up to %.1f GB, %d threads per product, %.1f TB free on %d drives, -U %.1f TB\n"
                     "kind    d              K       an limbs       bn limbs       bl limbs  out TB | np bits l1 l2 Lt 2adic Pbits  head idxbt store TB thr GB  OH GB thr RAM GB\n",
                     ns, OOCMEM / 1e9, OOCTH, dfree / 1e12, NDIRS, DISK_BUDGET / 1e12);
  maxstore = 0; for (int i = 0; i < ns; i++) dplan_one(&S[i], dfree, print, &maxstore);
  if (RAM_BUDGET > 0 && tot > RAM_BUDGET) { fprintf(stderr, "PLAN LIMIT: product buffers need %.1f GB with %d threads per product (one per disk depth + a power build), above the RAM budget of %.1f GB (-XB)\n", tot / 1e9, OOCTH, RAM_BUDGET / 1e9); bad++; }
  if (print) fprintf(stderr, "largest transform store %.2f TB; %d shapes outside the limits\n", maxstore / 1e12, bad);
  if (print) fprintf(stderr, "product buffers: %.1f GB if a product runs at every disk depth and a power build at once, %d threads each; RAM budget %.1f GB (-XB)\n",
                     tot / 1e9, OOCTH, RAM_BUDGET / 1e9);
  { double left = RAMST_GB * 1e9;              // [DISK] RAM stores, deepest disk depth first
    for (int d = DD - 1; d >= 0; d--) { double g = STNEED[d] < left ? STNEED[d] : left; RAMST[d] = (size_t)g; left -= g; }
    if (print && RAMST_GB > 0) { fprintf(stderr, "RAM for transform stores (-XR %.0f GB):", RAMST_GB); for (int d = 0; d < DD; d++) if (STNEED[d]) fprintf(stderr, " d%d %.3g of %.3g GB", d, RAMST[d] / 1e9, STNEED[d] / 1e9); fprintf(stderr, "\n"); } }
  ooc_pool_cap(0.05 * dfree);           // [DISK] store-file pool (reused, already-written files: no unwritten-extent conversion), up to 5% of the drives
  if (bad) { fprintf(stderr, "PLAN LIMIT: %d problem(s) above; nothing started\n", bad); exit(2); }
  if (PLANONLY) exit(0);
  if (getenv("HYDRA_RAMTEST")) RAM_BUDGET /= atof(getenv("HYDRA_RAMTEST"));   // test hook: a budget the plan did not check, to exercise the run-time wait
}

// ---- pre-flight test at full size (-pretest K -preL L [-preth T] [-Q2 seed]): builds the disk power 3^(64K) mod
// 2^(64L) exactly as the run does (dpow3: RAM power, then disk squarings), and checks the last squaring
// Z = h^2, h = 3^(64 floor(K/2)), independently of the multiply's own residue check: residues of h and of the
// whole Z mod the run's prime and a second random prime against 3^e mod p computed directly; the low 1024 limbs of
// Z against 3^e mod 2^65536 (GMP); the top 256 bits of Z against 3^e rounded to 512 bits (MPFR). Then the final
// truncated power's low limbs.
#include <mpfr.h>
static void dresid2(ooc_obj_t *o, size_t n, const resid_t *c1, const resid_t *c2, uint64_t *r1, uint64_t *r2) {
  size_t nch = (n + DCH - 1) / DCH; uint64_t *a = calloc(nch + 1, 8), *b = calloc(nch + 1, 8);
  #pragma omp parallel num_threads(DADDTH)
  {
    static __thread limb *vb; if (!vb) vb = aligned_alloc(4096, DCH * 8);
    #pragma omp for schedule(dynamic, 1)
    for (size_t c = 0; c < nch; c++) {
      size_t w = c * DCH, len = n - w < DCH ? n - w : DCH;
      ooc_obj_rw(o, w * 8, vb, len * 8, 0);
      a[c] = resid_shift(c1, resid(c1, vb, len), w); b[c] = resid_shift(c2, resid(c2, vb, len), w);
    }
  }
  uint64_t x = 0, y = 0;
  for (size_t c = 0; c < nch; c++) { x = r_addmod(x, a[c], c1->p); y = r_addmod(y, b[c], c2->p); }
  *r1 = x; *r2 = y; free(a); free(b);
}
static void pre_ok(const char *what, int ok) { fprintf(stderr, "PRETEST %-58s %s\n", what, ok ? "ok" : "FAIL"); if (DLOG) { fprintf(DLOG, "PRETEST %s %s\n", what, ok ? "ok" : "FAIL"); fflush(DLOG); } if (!ok) PRE_BAD++; }
static int low_ok(ooc_obj_t *o, uint64_t e) {             // low 1024 limbs == 3^e mod 2^65536
  limb x[1024]; ooc_obj_rw(o, 0, x, sizeof x, 0);
  mpz_t b, m, r; mpz_init_set_ui(b, 3); mpz_init(m); mpz_init(r); mpz_setbit(m, 65536);
  mpz_powm_ui(r, b, e, m);                                  // e < 2^64
  limb y[1024] = {0}; size_t ny = mpz_size(r); memcpy(y, mpz_limbs_read(r), ny * 8);
  int ok = !memcmp(x, y, sizeof x); mpz_clear(b); mpz_clear(m); mpz_clear(r); return ok;
}
static int top_ok(ooc_obj_t *o, size_t n, uint64_t e) {   // top 256 bits of the n-limb value == those of 3^e
  limb t[8]; ooc_obj_rw(o, (n - 8) * 8, t, sizeof t, 0);
  mpz_t z, m; mpz_init(z); mpz_init(m); mpz_import(z, 8, -1, 8, 0, 0, t);
  size_t zb = 64 * (n - 8) + mpz_sizeinbase(z, 2);
  mpfr_set_emax(mpfr_get_emax_max());
  mpfr_t f; mpfr_init2(f, 512); mpfr_ui_pow_ui(f, 3, e, MPFR_RNDN);
  mpfr_exp_t ex = mpfr_get_z_2exp(m, f);                  // 3^e ~ m 2^ex, m of 512 bits
  size_t fb = (size_t)(ex + 512);
  mpz_tdiv_q_2exp(m, m, 256); mpz_tdiv_q_2exp(z, z, mpz_sizeinbase(z, 2) - 256);
  int ok = zb == fb && !mpz_cmp(z, m);
  if (!ok) fprintf(stderr, "  top bits: value has %zu bits, 3^e has %zu\n", zb, fb);
  mpfr_clear(f); mpz_clear(z); mpz_clear(m); return ok;
}
static void pretest_square(uint64_t K, const dnum_t *h, size_t hn, const dnum_t *sq, double secs) {
  uint64_t eh = 64 * (K / 2), ez = 2 * eh;
  size_t zn = 2 * hn;
  fprintf(stderr, "PRETEST square K=%lu: %zu x %zu limbs (%.2f TB x %.2f TB -> %.2f TB) in %.1f s = %.3f s per GB of product\n",
          (unsigned long)K, hn, hn, hn * 8 / 1e12, hn * 8 / 1e12, zn * 8 / 1e12, secs, secs / (zn * 8 / 1e9));
  if (DLOG) { fprintf(DLOG, "PRETEST square K=%lu %zu x %zu limbs in %.1f s\n", (unsigned long)K, hn, hn, secs); fflush(DLOG); }
  pre_ok("h is the whole power (no truncation)", hn == h->n && !h->trunc);
  resid_t C2; resid_init(&C2, PRIME2);
  double t0 = now(); uint64_t h1, h2, z1, z2;
  dresid2(h->o, hn, &RC, &C2, &h1, &h2); dresid2(sq->o, zn, &RC, &C2, &z1, &z2);
  fprintf(stderr, "PRETEST residues of h and Z streamed in %.1f s (%.1f GB/s); primes %lu, %lu\n", now() - t0,
          (hn + zn) * 8 / 1e9 / (now() - t0), (unsigned long)PRIME, (unsigned long)PRIME2);
  pre_ok("h mod p1 == stored residue == 3^eh mod p1", h1 == h->res && h1 == r_powmod(3, eh, PRIME));
  pre_ok("h mod p2 == 3^eh mod p2", h2 == r_powmod(3, eh, PRIME2));
  pre_ok("Z mod p1 == 3^(2 eh) mod p1", z1 == r_powmod(3, ez, PRIME));
  pre_ok("Z mod p2 == 3^(2 eh) mod p2", z2 == r_powmod(3, ez, PRIME2));
  pre_ok("Z low 1024 limbs == 3^(2 eh) mod 2^65536", low_ok(sq->o, ez));
  pre_ok("h top 256 bits == those of 3^eh (MPFR)", top_ok(h->o, hn, eh));
  limb tz; size_t zt = zn; for (;;) { ooc_obj_rw(sq->o, (zt - 1) * 8, &tz, 8, 0); if (tz || zt == 1) break; zt--; }
  pre_ok("Z top 256 bits == those of 3^(2 eh) (MPFR)", top_ok(sq->o, zt, ez));
}
static int dpretest(void) {
  if (!NDIRS || !PRIME) { fprintf(stderr, "-pretest needs -D and residue checks\n"); return 2; }
  if (!PRIME2) PRIME2 = r_random_prime(PRIME ^ 0x5eedull);
  if (PRIME2 == PRIME) PRIME2 = r_random_prime(PRIME2 + 1);
  if (!OOCTH) { int nc = (int)sysconf(_SC_NPROCESSORS_ONLN); OOCTH = nc / 4 > 4 ? nc / 4 : 4; }
  _flint_set_num_workers(TH > 1 ? TH - 1 : 0);
  if (!RAM_BUDGET) RAM_BUDGET = -1;      // the pre-flight runs one product at a time: no budget unless -XB
  *dplen(PRE_K) = PRE_L;
  ooc_limits_t Lm; char why[200]; ooc_cfg_t cfg = {0}; cfg.threads = PRE_TH ? PRE_TH : OOCTH; cfg.mem = OOCMEM;
  size_t hn = (size_t)((PRE_K / 2) * LOG2_3) + 1;
  int lv = ooc_plan_limits(hn, hn, &cfg, &Lm, why, sizeof why);
  fprintf(stderr, "PRETEST plan for the last square: %lu primes, %lu bits, l1 %lu l2 %lu, 2-adic %lu, headroom %.1f bits, stores %.2f TB, %.2f GB per thread: %s\n",
          Lm.np, Lm.bits, Lm.l1, Lm.l2, Lm.adic, Lm.headroom_bits, Lm.store_bytes / 1e12, Lm.thread_bytes / 1e9, lv == 1 ? "inside the limits" : why);
  if (lv != 1) return 2;
  double t0 = now();
  dnum_t *P = dpow3(PRE_K);
  fprintf(stderr, "PRETEST power K=%lu built in %.1f s: %zu limbs (truncated to %lu)\n", (unsigned long)PRE_K, now() - t0, P->n, (unsigned long)PRE_L);
  pre_ok("power low 1024 limbs == 3^(64K) mod 2^65536", low_ok(P->o, 64 * PRE_K));
  pre_ok("power length <= L and its residue re-reads the same", P->n <= PRE_L && (!PRIME || dresid(P) == P->res));
  fprintf(stderr, "disk products %zu, %.1f s, %.1f GB moved; peak RSS see N= line\n", DSTAT_NMUL, DSTAT_MUL, DSTAT_BYTES / 1e9);
  fprintf(stderr, "PRETEST %s (%d failures)\n", PRE_BAD ? "FAILED" : "PASSED", PRE_BAD);
  return PRE_BAD ? 3 : 0;
}

// ---- pre-flight of one product shape (-multest AN BN [-Q2 seed]): two pseudo-random numbers of AN and BN limbs
// written to the drives, multiplied by dmul exactly as a node product (no truncation, no cached transform), then
// checked independently of the multiply's own residue check: residues of A, B and Z mod the run's prime and a second
// one; the low 1024 limbs of Z against a direct product of the low limbs; the top limbs against the operands' tops.
static uint64_t MT_AN, MT_BN;
static dnum_t *mt_fill(const char *name, size_t n, uint64_t seed) {
  dnum_t *d = dnum_new(name, n + 1);
  size_t nch = (n + DCH - 1) / DCH;
  #pragma omp parallel num_threads(DADDTH)
  {
    limb *w = aligned_alloc(4096, DCH * 8);
    #pragma omp for schedule(dynamic, 1)
    for (size_t c = 0; c < nch; c++) {
      size_t o = c * DCH, len = n - o < DCH ? n - o : DCH;
      uint64_t x = 0x9e3779b97f4a7c15ull * (c + 1) ^ seed;
      for (size_t i = 0; i < len; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; w[i] = x; }
      if (o + len == n) w[len - 1] |= 1ull << 63;                    // exactly n limbs
      ooc_obj_rw(d->o, o * 8, w, len * 8, 1);
    }
    free(w);
  }
  d->n = n; d->res = PRIME ? dresid(d) : 0;
  return d;
}
static int dmultest(void) {
  if (!NDIRS || !PRIME) { fprintf(stderr, "-multest needs -D and residue checks\n"); return 2; }
  if (!PRIME2) PRIME2 = r_random_prime(PRIME ^ 0x5eedull);
  if (!OOCTH) { int nc = (int)sysconf(_SC_NPROCESSORS_ONLN); OOCTH = nc / 2 > 4 ? nc / 2 : 4; }
  if (!RAM_BUDGET) RAM_BUDGET = -1;
  size_t an = MT_AN, bn = MT_BN;
  ooc_limits_t Lm; char why[200]; ooc_cfg_t cfg = {0}; cfg.threads = OOCTH; cfg.mem = OOCMEM; double need;
  prod_plan(an, bn, 0, &cfg, &need);
  int lv = ooc_plan_limits(an >= bn ? an : bn, an >= bn ? bn : an, &cfg, &Lm, why, sizeof why);
  fprintf(stderr, "MULTEST %zu x %zu limbs (%.2f + %.2f -> %.2f TB): %lu primes, %lu bits, l1 %lu l2 %lu, Lt %lu, 2-adic %lu, headroom %.1f bits, "
          "stores %.2f TB, %d threads x %.2f GB + overhang %.1f GB: %s\n", an, bn, an * 8 / 1e12, bn * 8 / 1e12, (an + bn) * 8 / 1e12,
          Lm.np, Lm.bits, Lm.l1, Lm.l2, Lm.Lt, Lm.adic, Lm.headroom_bits, Lm.store_bytes / 1e12, OOCTH, Lm.thread_bytes / 1e9, Lm.oh_bytes / 1e9,
          lv == 1 ? "inside the limits" : why);
  if (lv != 1) return 2;
  double t0 = now();
  dnum_t *A = mt_fill("mta", an, 1), *B = mt_fill("mtb", bn, 2);
  fprintf(stderr, "MULTEST operands written in %.1f s\n", now() - t0);
  uint64_t ra = 0, rb = 0; t0 = now();
  dnum_t *Z = dmul("mtz", dv(A, 0, an), dv(B, 0, bn), 0, &ra, &rb, 0);
  double secs = now() - t0; size_t zn = an + bn;
  fprintf(stderr, "MULTEST product in %.1f s = %.3f s per GB of product (%.1f GB moved by all products so far)\n", secs, secs / (zn * 8 / 1e9), DSTAT_BYTES / 1e9);
  if (DLOG) { fprintf(DLOG, "MULTEST product %zu x %zu in %.1f s\n", an, bn, secs); fflush(DLOG); }
  resid_t C2; resid_init(&C2, PRIME2);
  uint64_t a1, a2, b1, b2, z1, z2; t0 = now();
  dresid2(A->o, an, &RC, &C2, &a1, &a2); dresid2(B->o, bn, &RC, &C2, &b1, &b2); dresid2(Z->o, zn, &RC, &C2, &z1, &z2);
  fprintf(stderr, "MULTEST residues streamed in %.1f s; primes %lu, %lu\n", now() - t0, (unsigned long)PRIME, (unsigned long)PRIME2);
  pre_ok("A, B as read by the product == as written (p1)", a1 == A->res && b1 == B->res && ra == a1 && rb == b1);
  pre_ok("Z mod p1 == A B mod p1", z1 == r_mulmod(a1, b1, PRIME));
  pre_ok("Z mod p2 == A B mod p2", z2 == r_mulmod(a2, b2, PRIME2));
  { limb x[1024], y[1024], z[2048], w[1024];          // low limbs: exact from the low 1024 limbs of each
    ooc_obj_rw(A->o, 0, x, sizeof x, 0); ooc_obj_rw(B->o, 0, y, sizeof y, 0); ooc_obj_rw(Z->o, 0, w, sizeof w, 0);
    mpn_mul_n(z, x, y, 1024); pre_ok("Z low 1024 limbs == (A mod 2^65536)(B mod 2^65536) mod 2^65536", !memcmp(z, w, sizeof w)); }
  { enum { T = 64 }; limb x[T], y[T], z[2 * T], w[T];  // top: the top T limbs' product, carries from below reach at most the low few
    ooc_obj_rw(A->o, (an - T) * 8, x, sizeof x, 0); ooc_obj_rw(B->o, (bn - T) * 8, y, sizeof y, 0);
    size_t zt = zn; for (;;) { limb t; ooc_obj_rw(Z->o, (zt - 1) * 8, &t, 8, 0); if (t || zt == 1) break; zt--; }
    mpn_mul_n(z, x, y, T); size_t pt = 2 * T; while (pt && !z[pt - 1]) pt--;
    ooc_obj_rw(Z->o, (zt - T) * 8, w, sizeof w, 0);
    pre_ok("Z top 32 limbs == those of (A top 64 limbs)(B top 64 limbs)", zt - an - bn + 2 * T == pt && !memcmp(w + T - 32, z + pt - 32, 32 * 8)); }
  fprintf(stderr, "MULTEST %s (%d failures)\n", PRE_BAD ? "FAILED" : "PASSED", PRE_BAD);
  dnum_free(A); dnum_free(B); dnum_free(Z);
  return PRE_BAD ? 3 : 0;
}
