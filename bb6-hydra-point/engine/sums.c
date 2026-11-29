// sums.c (lane SUMS; speed/DESIGN.md "Sums instead of adds", reference model speed/sums_ref.py), included by hydra.c.
//
// -SM 1: above the pipeline no value is ever added up. A value is a list of addends aligned at limb 0 (a node's
// product and its B part, recursively, down to the bottom's output). Whoever needs limbs [lo, hi) of a value sums
// that range of every addend itself, as plain integers: each node's worker sums the [K, top) range of every addend
// and multiplies the sum by 3^(64K); the recursion goes on with every addend cut to [0, K); the main thread sums the
// [0, K) ranges at the bottom nodes (K <= PIPEK) and runs the old path there (the pipeline) on that sum mod 2^(64K).
// No carries: A(x, K) = q 3^(64K) + B(r, K) for ANY split x = q 2^(64K) + r with q, r >= 0, so a range's overflow
// stays in the top limb of its own sum, and the bottom's excess c = r >> 64K adds one addend c 3^(64K) (a table).
// Buffers: 2-4 products per depth used in turn (more than two give a lagging reader slack: a worker of a larger K can
// still owe its read when the smaller depth wants the buffer back), two bottom outputs, the root's input, the table. Each
// has a version (one per write) and reader counts per version; a writer waits for the readers of the version
// before. A job counts itself as a reader of an addend only if the addend can reach its range (exact length if
// written at post time, else the bound from the producing node; bounds only decide who reads, never a length).
// Roots: every whole-number A() with K > PIPEK at a RAM depth and no truncation. Around them the old path is kept on
// whole numbers (disk depths, truncated nodes, the top): the value is summed once at the root's exit.
// -SMS 1 (stress): random small delays in the workers, and every bottom output Y is kept as two addends,
// Y - (2^(64(n-1)) - 1) and 2^(64(n-1)) - 1 (all ones), so that nearly every range sum overflows into its top limb
// and the bottom's excess is large.
#define SM_MAXA 64
#define SM_RING 4
// reader slots per buffer: the writer of version v waits for rd[(v - 1) % SM_RDV]. A later version sharing that slot
// (v - 1 + SM_RDV) is posted SM_RDV jobs later at the earliest, and the ring of SM_RING jobs then needs this
// writer done: SM_RDV > SM_RING. (Two slots, parity, deadlocked: a worker can fall behind by several jobs, since a
// product that is provably empty is never waited for.)
#define SM_RDV 8
#define SM_NTK 64                          // bottom sizes K with a table of c 3^(64K), c < SM_MAXA
#define SM_MAXB 4                          // product buffers per depth, used in turn (-SMB; default 4 up to K = 2^16, 2 above)
#define SB_POUT (SM_MAXB * MAXD)           // 2 bottom outputs
#define SB_ONES (SM_MAXB * MAXD + 2)       // 2 all-ones addends (-SMS)
#define SB_IN (SM_MAXB * MAXD + 4)
#define SB_TAB (SM_MAXB * MAXD + 5)
#define SB_N (SB_TAB + SM_NTK * SM_MAXA)
typedef struct { int b; uint64_t ver; size_t ub; } smref_t;          // addend: buffer, version, length bound
typedef struct { int n; smref_t a[SM_MAXA]; } smval_t;                // a value: the sum of its addends
typedef struct {
  limb *p; size_t cap, len; int d;
  _Atomic uint64_t done; uint64_t posted;                            // versions written, assigned (main)
  _Atomic int64_t rd[SM_RDV];                                        // readers of version v in rd[v % SM_RDV]
  _Atomic int fw, nsleep;                                            // futex word (bumped on publish and on reads done), sleepers
  char pad[64];
} smbuf_t;
typedef struct {
  int na; smref_t a[SM_MAXA];                                        // the addends that may reach [lo, hi)
  size_t lo, hi;                                                     // q range; hi 0: to the top
  const pw_t *s;                                                     // 3^(64K)
  int ob; uint64_t over;                                             // output buffer and version
} smjob_t;
typedef struct {
  _Atomic uint64_t posted; char p0[56];
  _Atomic uint64_t done; char p1[56];
  _Atomic int bell, sleep; char p2[56];
  smjob_t j[SM_RING];
  limb *qb; size_t qcap; int nb; uint64_t nw; uint64_t spint;     // ... ; ticks to spin before a nap                        // product buffers in turn, writes posted
  // worker timers (ticks) and counts
  uint64_t c_idle, c_in, c_sum, c_rd, c_prod, c_chk;
  uint64_t n_job, n_prod, n_inpl, n_ovf, l_sum, n_add, n_tsum, n_fused, n_pre, c_pre, n_psum;
  limb *qa;                                                          // the pre-sum of the inputs that came first
  uint64_t lw_n[MAXD + 1], lw_t[MAXD + 1];                           // waits for an input, by the depth that produced it (MAXD: bottom outputs)
  volatile int where;                                                // debugging (env SMDEBUG): 0 idle, 1 inputs, 2 readers, 3 product
  char pad[64];
} smw_t;
static int SMDEP[MAXD], SMNB;                                        // -SMB n: product buffers per depth
static size_t SMTS;                                                  // -SMTS L: range sums of >= L limbs on the depth's team (0: off)
static int SMF;                                                      // -SMF 1: range sums fused into the team product's residue pass
static int SMPRE = 0;                                                // -SMP 1: pre-sums while waiting for inputs (run box r2: no measurable gain)
static uint64_t SMPK = 1ull << 22;                                   // -SMPK K: pre-sums only at K <= SMPK (their buffer is touched)
static size_t SMPS = 1u << 19;                                       // -SMPS L: range sums of >= L limbs on the worker's FLINT threads (0: off);
                                                                     // run box r2: 1.5-3x slower than one thread at L = 16-130 K limbs, faster from ~2^19
static smbuf_t SMB[SB_N] __attribute__((aligned(64)));
static smw_t SMW[MAXD] __attribute__((aligned(64)));
static limb *SMR, *SMRA; static int SMPO; static uint64_t SMTK[SM_NTK]; static int SMNTK;
// main thread (ticks): bottom sums by depth of the bottom node, waits there by depth of the product waited for,
// waits for the readers of a bottom output, for a full ring, posting, the roots' exit sums
static uint64_t SMC_SUM[MAXD], SMC_WAITD[MAXD], SMN_WAITD[MAXD], SMC_POUT, SMN_POUT, SMC_RING[MAXD], SMC_EXIT, SMC_POST[MAXD];
static uint64_t SMC_POW, SMN_BOT[MAXD], SML_SUM[MAXD], SMN_ADD[MAXD], SMN_ROOT, SMN_EXC, SMMAX_EXC, SMMAX_LIST, SMN_PRE[MAXD], SMC_PRE[MAXD];
static __thread uint64_t SM_RNG = 0x9e3779b97f4a7c15ull;
static inline uint64_t sm_rand(void) { uint64_t x = SM_RNG; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return SM_RNG = x; }
static inline void sm_jitter(void) {                                  // -SMS 1: random small delays (orderings)
  if (!SMSTRESS) return;
  uint64_t r = sm_rand();
  if ((r & 7) == 0) { for (int i = (int)(r >> 8 & 2047); i; i--) cpu_relax(); }
  else if ((r & 63) == 1) sched_yield();
}
static void sm_die(const char *what) { fprintf(stderr, "SM: %s\n", what); exit(1); }
// waits: main spins (it is the chain). A worker waiting on a buffer (its version written, or its readers done) spins
// for SM_SPINT ticks (spinning workers, K < SPINK: ~1 ms; the others ~20 us), then naps on that buffer's futex word
// (100 us timeout as the backstop). A publisher or reader bumps the buffer's word and makes the wake syscall only if
// someone sleeps on that buffer. No sched_yield loops (PIPE: system time and slower team products, M3 session 10);
// session 4 (pipe/LOG-style numbers in sums/LOG.md): one shared word woken on every publication cost wake latency at
// K = 128-256.
static uint64_t SM_HZ;                                              // ticks per second (setup)
// -SMW 0: the waits as measured in box session 4 (4096 spins, then a nap on one shared word that every publication
// and every release of inputs wakes), for comparison; -SMW 1 (default): per-buffer words and long spins
static int SMWNEW = 1; static _Atomic int SMSEQ, SMSLEEPERS;
static inline void sm_bump(smbuf_t *b) {
  if (!SMWNEW) { atomic_fetch_add(&SMSEQ, 1); if (atomic_load(&SMSLEEPERS)) syscall(SYS_futex, &SMSEQ, FUTEX_WAKE_PRIVATE, 1 << 20, NULL, NULL, 0); return; }
  atomic_fetch_add(&b->fw, 1); if (atomic_load(&b->nsleep)) syscall(SYS_futex, &b->fw, FUTEX_WAKE_PRIVATE, 1 << 20, NULL, NULL, 0); }
#define SM_SPIN(cond) do { for (long _i = 0; !(cond); _i++) { if (_i < (1L << 20) || (SPINONLY && MYSPIN)) cpu_relax(); else sched_yield(); } } while (0)   /* PIPE -WS 1: a pinned main / spinning worker spins only */
#define SM_BWAIT(b, cond, spint) do { if (cond) break; uint64_t _t0 = ticks(); \
    if (!SMWNEW) { for (long _i = 0; !(cond); _i++) { if (_i < 4096) { cpu_relax(); continue; } \
        int _v = atomic_load(&SMSEQ); atomic_fetch_add(&SMSLEEPERS, 1); \
        if (!(cond)) fnap(&SMSEQ, _v); atomic_fetch_sub(&SMSLEEPERS, 1); } break; } \
    for (long _i = 0; !(cond); _i++) { if ((_i & 63) || ticks() - _t0 < (spint) || (SPINONLY && MYSPIN)) { cpu_relax(); continue; } /* PIPE -WS 1: no naps on its own cpu */ \
      int _v = atomic_load(&(b)->fw); atomic_fetch_add(&(b)->nsleep, 1); \
      if (!(cond)) fnap(&(b)->fw, _v); atomic_fetch_sub(&(b)->nsleep, 1); } } while (0)
static void sm_bell(int d) { smw_t *s = &SMW[d]; atomic_fetch_add(&s->bell, 1); if (atomic_load(&s->sleep)) fwake(&s->bell); }
static inline void sm_unread(const smref_t *r) { atomic_fetch_sub_explicit(&SMB[r->b].rd[r->ver % SM_RDV], 1, memory_order_release); sm_bump(&SMB[r->b]); }
// SM_FUSED begin
#if defined(__x86_64__) && defined(__ADX__)
// Q[0..m) = a + b + c in one pass: two carry chains (adcx: CF, adox: OF), 4 limbs per iteration; returns the carry (< 3)
static limb sm_add3(limb *Q, const limb *a, const limb *b, const limb *c, size_t m) {
  size_t n4 = m / 4; limb cf = 0, of = 0;
  if (n4) {
    __asm__ volatile(
      "xor %%r10d, %%r10d\n\t"                       /* CF = OF = 0 */
      "1:\n\t"
      "mov (%[a]), %%r8\n\t"    "adcx (%[b]), %%r8\n\t"    "adox (%[c]), %%r8\n\t"    "mov %%r8, (%[q])\n\t"
      "mov 8(%[a]), %%r9\n\t"   "adcx 8(%[b]), %%r9\n\t"   "adox 8(%[c]), %%r9\n\t"   "mov %%r9, 8(%[q])\n\t"
      "mov 16(%[a]), %%r8\n\t"  "adcx 16(%[b]), %%r8\n\t"  "adox 16(%[c]), %%r8\n\t"  "mov %%r8, 16(%[q])\n\t"
      "mov 24(%[a]), %%r9\n\t"  "adcx 24(%[b]), %%r9\n\t"  "adox 24(%[c]), %%r9\n\t"  "mov %%r9, 24(%[q])\n\t"
      "lea 32(%[a]), %[a]\n\t" "lea 32(%[b]), %[b]\n\t" "lea 32(%[c]), %[c]\n\t" "lea 32(%[q]), %[q]\n\t"
      "lea -1(%%rcx), %%rcx\n\t"
      "jrcxz 2f\n\t"
      "jmp 1b\n\t"
      "2:\n\t"
      "mov $0, %[cf]\n\t" "adcx %[cf], %[cf]\n\t"    /* cf = CF (r = 0 + 0 + CF) */
      "mov $0, %[of]\n\t" "adox %[of], %[of]\n\t"    /* of = OF */
      : [a] "+r"(a), [b] "+r"(b), [c] "+r"(c), [q] "+r"(Q), "+c"(n4), [cf] "=&r"(cf), [of] "=&r"(of)
      : : "r8", "r9", "r10", "cc", "memory");
  }
  unsigned __int128 cy = (unsigned __int128)cf + of;
  for (size_t i = 0; i < m % 4; i++) { cy += (unsigned __int128)a[i] + b[i] + c[i]; Q[i] = (limb)cy; cy >>= 64; }
  return (limb)cy;
}
#define SM_HAVE_ADD3 1
#endif
// Q[0..m) = a[0] + .. + a[n-1] over their first m limbs (2 <= n <= 4); returns the carry out (< n)
static limb sm_fused(limb *Q, const limb *const *a, int n, size_t m) {
  if (n == 2) return mpn_add_n(Q, a[0], a[1], m);
#ifdef SM_HAVE_ADD3
  limb cy = sm_add3(Q, a[0], a[1], a[2], m);
  if (n == 4) cy += mpn_add_n(Q, Q, a[3], m);
  return cy;
#else
  limb cy = mpn_add_n(Q, a[0], a[1], m);
  for (int k = 2; k < n; k++) cy += mpn_add_n(Q, Q, a[k], m);
  return cy;
#endif
}
static int SM_OLDSUM = -1;   // env SM_OLDSUM=1: the sequential sum (memcpy of the longest + one mpn_add per addend)
// Q = the sum of the slices sp[k][0..sl[k]) as a plain integer; returns its normalized length. Q needs max sl + 1.
// 2..4 addends (the bottoms' usual 3-4): one fused pass over the limbs all of them have, then the longer tails.
static size_t sm_sum(limb *Q, const limb *const *sp, const size_t *sl, int ns) {
  size_t L = 0, m = (size_t)-1; int big = 0, nz = 0;
  for (int k = 0; k < ns; k++) if (sl[k]) { if (sl[k] > L) { L = sl[k]; big = k; } if (sl[k] < m) m = sl[k]; nz++; }
  if (!L) return 0;
  if (__builtin_expect(SM_OLDSUM < 0, 0)) SM_OLDSUM = getenv("SM_OLDSUM") && atoi(getenv("SM_OLDSUM")) > 0;
  if (nz >= 2 && nz <= 4 && !SM_OLDSUM) {
    const limb *a[4]; size_t al[4]; int n = 0, bi = 0;
    for (int k = 0; k < ns; k++) if (sl[k]) { if (k == big) bi = n; a[n] = sp[k]; al[n] = sl[k]; n++; }
    limb cy = sm_fused(Q, a, n, m);
    Q[L] = 0;
    if (L > m) {
      memmove(Q + m, a[bi] + m, (L - m) * sizeof(limb));
      for (int k = 0; k < n; k++) if (k != bi && al[k] > m) Q[L] += mpn_add(Q + m, Q + m, L - m, a[k] + m, al[k] - m);
      Q[L] += mpn_add_1(Q + m, Q + m, L - m, cy);
    } else Q[L] = cy;
    return norm(Q, L + 1);
  }
  memcpy(Q, sp[big], L * sizeof(limb)); Q[L] = 0;
  for (int k = 0; k < ns; k++) if (k != big && sl[k]) Q[L] += mpn_add(Q, Q, L, sp[k], sl[k]);
  return norm(Q, L + 1);
}
// SM_FUSED end

// the same sum split over FLINT's thread pool by limb chunks (want threads including the caller; the caller's FLINT
// worker count decides how many it gets), the chunks' carries passed up serially. Q needs L + 1 limbs, sl[k] <= L.
typedef struct { limb *Q; const limb *const *sp; const size_t *sl; int ns; size_t c0, c1; limb co; char pad[64]; } psj_t;
static void psum_fn(void *v) {
  psj_t *j = v; size_t c0 = j->c0, c1 = j->c1, w = c1 - c0; limb co = 0; int first = 1;
  for (int k = 0; k < j->ns && w; k++) {
    size_t e = j->sl[k] < c1 ? j->sl[k] : c1;
    if (e <= c0) continue;
    if (first) { memcpy(j->Q + c0, j->sp[k] + c0, (e - c0) * sizeof(limb)); if (e < c1) memset(j->Q + e, 0, (c1 - e) * sizeof(limb)); first = 0; }
    else co += mpn_add(j->Q + c0, j->Q + c0, w, j->sp[k] + c0, e - c0);
  }
  if (first && w) memset(j->Q + c0, 0, w * sizeof(limb));
  j->co = co;
}
static size_t sm_psum(limb *Q, const limb *const *sp, const size_t *sl, int ns, size_t L, int want) {
  thread_pool_handle *h = 0; slong nh = want > 1 ? flint_request_threads(&h, want - 1 > 31 ? 31 : want - 1) : 0;
  if (nh <= 0) { if (nh == 0 && h) flint_give_back_threads(h, 0); return sm_sum(Q, sp, sl, ns); }
  psj_t J[32]; int m = (int)nh + 1; size_t ch = ((L + m - 1) / m + 7) & ~(size_t)7;
  for (int i = 0; i < m; i++) { size_t c0 = (size_t)i * ch, c1 = c0 + ch; if (c0 > L) c0 = L; if (c1 > L) c1 = L; J[i] = (psj_t){Q, sp, sl, ns, c0, c1, 0, {0}}; }
  for (slong i = 0; i < nh; i++) thread_pool_wake(global_thread_pool, h[i], 0, psum_fn, &J[i + 1]);
  psum_fn(&J[0]);
  for (slong i = 0; i < nh; i++) thread_pool_wait(global_thread_pool, h[i]);
  flint_give_back_threads(h, nh);
  limb cy = 0;
  for (int i = 0; i < m; i++) { if (cy && J[i].c1 > J[i].c0) cy = mpn_add_1(Q + J[i].c0, Q + J[i].c0, J[i].c1 - J[i].c0, cy); cy += J[i].co; }
  Q[L] = cy;
  return norm(Q, L + 1);
}

// ---- workers ---------------------------------------------------------------------------------------------------
static void old_job(worker_t *w);
static void sm_job(worker_t *w, smw_t *s, smjob_t *j) {
  const int d = w->d; const size_t lo = j->lo, hi = j->hi;
  uint64_t t0 = ticks();
  sm_jitter();
  // inputs: wait until each addend is written; its slice of [lo, hi); addends that do not reach lo are let go now
  // while an input is still being computed, the ones already there are summed into the pre-sum (s->qa) and let go,
  // so that after the wait only the late ones are read (-SMP 0: off)
  const limb *sp[SM_MAXA]; size_t sl[SM_MAXA], L = 0; int ns = 0, held[SM_MAXA], si[SM_MAXA], npre = 0; size_t accn = 0;
  for (int i = 0; i < j->na; i++) {
    smbuf_t *b = &SMB[j->a[i].b]; uint64_t v = j->a[i].ver;
    s->where = 100 + j->a[i].b;
    if (atomic_load_explicit(&b->done, memory_order_acquire) < v && SMPRE && j->lo <= SMPK && ns + (npre > 0) >= 2) {
      uint64_t p0 = ticks(); int nnew = ns;
      if (npre) { sp[ns] = s->qa; sl[ns] = accn; ns++; }
      size_t Lp = 0; for (int k = 0; k < ns; k++) if (sl[k] > Lp) Lp = sl[k];
      if (Lp + 1 > s->qcap) sm_die("pre-sum longer than its buffer");
      accn = sm_sum(s->qb, sp, sl, ns);
      { limb *t = s->qa; s->qa = s->qb; s->qb = t; }
      for (int k = 0; k < nnew; k++) { sm_unread(&j->a[si[k]]); held[si[k]] = 0; npre++; s->n_pre++; }
      ns = 0; L = accn;
      s->c_pre += ticks() - p0;
    }
    if (atomic_load_explicit(&b->done, memory_order_acquire) < v) {
      uint64_t w0 = ticks();
      SM_BWAIT(b, atomic_load_explicit(&b->done, memory_order_acquire) >= v, s->spint);
      int e = b->d < MAXD - 1 ? b->d : MAXD; s->lw_n[e]++; s->lw_t[e] += ticks() - w0;
    }
    if (atomic_load_explicit(&b->done, memory_order_acquire) != v) sm_die("an input was overwritten before its reader");
    size_t len = b->len, e = hi && len > hi ? hi : len;
    held[i] = e > lo;
    if (held[i]) { sp[ns] = b->p + lo; sl[ns] = e - lo; si[ns] = i; if (sl[ns] > L) L = sl[ns]; ns++; } else sm_unread(&j->a[i]);
  }
  if (npre && accn) { for (int k = ns; k > 0; k--) { sp[k] = sp[k - 1]; sl[k] = sl[k - 1]; si[k] = si[k - 1]; } sp[0] = s->qa; sl[0] = accn; si[0] = -1; ns++; if (accn > L) L = accn; }
  uint64_t t1 = ticks(); s->c_in += t1 - t0;
  smbuf_t *ob = &SMB[j->ob];
  limb *T = ob->p; size_t tn = 0;
  const limb *q = 0; size_t qn = 0; int inpl = 0, chk = 0, fused = 0; uint64_t ra = 0;
  // -SMF 1: the range sum fused into the team product's residue pass (each team thread sums its own limb chunk)
  if (SMF && ns > 1 && TEAMS[d] && j->s && j->s->pre && L + 2 <= s->qcap && L + 1 + j->s->n + 1 <= ob->cap) {
    s->where = 2;
    SM_BWAIT(ob, atomic_load_explicit(&ob->rd[(j->over - 1) % SM_RDV], memory_order_acquire) == 0, s->spint);
    uint64_t t2 = ticks(); s->c_rd += t2 - t1;
    unsigned long co[LL_TEAM_MAX]; size_t lc[LL_TEAM_MAX + 1]; int nco = 0;
    s->where = 3;
    if (hp_mul_precomp_team_sum(T, sp, sl, ns, L, s->qb, j->s->pre, TEAMS[d], co, lc, &nco)) {
      fused = 1; size_t pn = j->s->n;
      for (int i = 0; i < j->na; i++) if (held[i]) sm_unread(&j->a[i]);
      for (int k = 0; k < ns; k++) s->l_sum += sl[k];
      s->n_add += ns - 1; s->n_fused++;
      tn = norm(T, L + 1 + pn); s->n_prod++;
      if (FAULT_D == d && w->nmul == 3) T[(L + 1) / 2] ^= 1ull << 33;   // test hook (env HYDRA_FAULT=depth)
      w->nmul++;
      chk = PRIME && L + 1 + pn >= CHKMIN;
      if (chk) {                                                      // q = Q + sum co[i] 2^(64 lc[i+1])
        ra = resid(&RC, s->qb, L + 1);
        for (int i = 0; i < nco; i++) if (co[i]) ra = r_addmod(ra, resid_shift(&RC, co[i] % PRIME, lc[i + 1]), PRIME);
      }
    }
    s->c_prod += ticks() - t2;
  }
  if (!fused) {
  if (ns == 1) { q = sp[0]; qn = norm(sp[0], sl[0]); inpl = 1; s->n_inpl++; }
  else {
    if (L + 1 > s->qcap) sm_die("range sum longer than its buffer");
    if (SMTS && TEAMS[d] && ns > 1 && L >= SMTS) { qn = hp_team_sum(TEAMS[d], s->qb, sp, sl, ns, L); s->n_tsum++; }
    else if (SMPS && !TEAMS[d] && L >= SMPS && KMAX[d] >= WTHK) { qn = sm_psum(s->qb, sp, sl, ns, L, (int)WTH); s->n_psum++; }
    else qn = sm_sum(s->qb, sp, sl, ns);
    q = s->qb;
    for (int k = 0; k < ns; k++) s->l_sum += sl[k];
    s->n_add += ns > 1 ? ns - 1 : 0;
    if (qn > L) s->n_ovf++;                                           // the sum overflowed into its top limb
    for (int i = 0; i < j->na; i++) if (held[i]) sm_unread(&j->a[i]);
  }
  chk = PRIME && j->s && qn + j->s->n >= CHKMIN;
  ra = chk ? resid(&RC, q, qn) : 0;
  uint64_t t2 = ticks(); s->c_sum += t2 - t1;
  // the product, once the readers of this buffer's previous version are done
  s->where = 2;
  SM_BWAIT(ob, atomic_load_explicit(&ob->rd[(j->over - 1) % SM_RDV], memory_order_acquire) == 0, s->spint);
  uint64_t t3 = ticks(); s->c_rd += t3 - t2;
  s->where = 3;
  if (qn) {
    if (!j->s) sm_die("nonzero q at a node without its power");
    size_t pn = j->s->n;
    if (qn + pn + 1 > ob->cap) sm_die("product longer than its buffer");
    wmul(w, T, q, qn, j->s, pn); tn = norm(T, qn + pn); s->n_prod++;
    if (FAULT_D == d && w->nmul == 3) T[qn / 2] ^= 1ull << 33;        // test hook (env HYDRA_FAULT=depth)
    w->nmul++;
    if (qn + pn >= RELEASE) { flint_cleanup(); hp_release_buffer(); }
  }
  if (inpl) for (int i = 0; i < j->na; i++) if (held[i]) sm_unread(&j->a[i]);
  s->c_prod += ticks() - t3;
  }
  ob->len = tn;
  atomic_store_explicit(&ob->done, j->over, memory_order_release);
  sm_bump(ob);
  uint64_t t4 = ticks();
  // residue check (only this worker rewrites T, in a later job)
  if (chk) {
    if (r_mulmod(ra, j->s->pres, PRIME) != resid(&RC, T, tn)) {
      fprintf(stderr, "INTEGRITY FAILURE: RAM product residue (depth %d, %zu limbs, sums)\n", d, tn); exit(3); }
    NCHK++;
    s->c_chk += ticks() - t4;
  }
  s->n_job++; s->where = 0;
}
static volatile int SMWHERE;                                         // main: 1 posting, 2 bottom waits, 3 bottom readers, 4 old path, 5 exit
static void *sm_watchdog(void *arg) {
  (void)arg;
  for (;;) { sleep(2); fprintf(stderr, "SMDEBUG main %d;", SMWHERE);
    for (int d = 0; d < MAXD; d++) if (SMDEP[d]) fprintf(stderr, " W%d p%lu d%lu at %d", d, (unsigned long)SMW[d].posted, (unsigned long)SMW[d].done, SMW[d].where);
    fprintf(stderr, "\n");
    for (int d = 0; d < MAXD; d++) if (SMDEP[d] && SMW[d].posted > SMW[d].done) {
      smjob_t *j = &SMW[d].j[(SMW[d].done + 1) % SM_RING];
      fprintf(stderr, "  W%d job %lu: ob %d over %lu lo %zu hi %zu inputs", d, (unsigned long)SMW[d].done + 1, j->ob, (unsigned long)j->over, j->lo, j->hi);
      for (int i = 0; i < j->na; i++) fprintf(stderr, " %d:v%lu", j->a[i].b, (unsigned long)j->a[i].ver);
      fprintf(stderr, "\n");
    }
    for (int b = 0; b < SB_IN + 1; b++) if (SMB[b].posted) { fprintf(stderr, "  buf %d done %lu posted %lu rd", b, (unsigned long)SMB[b].done, (unsigned long)SMB[b].posted);
      for (int k = 0; k < SM_RDV; k++) fprintf(stderr, " %ld", (long)SMB[b].rd[k]); fprintf(stderr, "\n"); }
  }
  return 0;
}
static void worker_sm(worker_t *w) {
  smw_t *s = &SMW[w->d];
  for (uint64_t seq = 1;; seq++) {
    uint64_t t0 = ticks();
    for (long i = 0;; i++) {
      if (atomic_load_explicit(&w->st, memory_order_acquire) == 1) { old_job(w); i = -1; continue; }   // the old path's products
      if (atomic_load_explicit(&s->posted, memory_order_acquire) >= seq) break;
      if (i < 4096 || (SPINONLY && MYSPIN)) cpu_relax();    // PIPE -WS 1: a spinning worker on its own cpu spins only
      else if (i < 4096 + 2000) sched_yield();
      else {                                    // nap; main wakes us if it sees sleep (100 us timeout: the backstop)
        int v = atomic_load(&s->bell);
        atomic_store(&s->sleep, 1);
        if (atomic_load(&w->st) != 1 && atomic_load(&s->posted) < seq) fnap(&s->bell, v);
        atomic_store(&s->sleep, 0);
      }
    }
    s->c_idle += ticks() - t0;
    sm_job(w, s, &s->j[seq % SM_RING]);
    atomic_store_explicit(&s->done, seq, memory_order_release);
  }
}

// ---- the main thread -------------------------------------------------------------------------------------------
static void smB(int d, const smval_t *V, uint64_t K, smval_t *out);
static inline void sm_push(smval_t *v, smref_t r) { if (v->n == SM_MAXA) sm_die("too many addends"); v->a[v->n++] = r; }
// A(x, K) on x = the sum of V's addends cut to [0, top) (top 0: whole). The product goes to the depth's next buffer.
static void smA(int d, const smval_t *V, size_t top, uint64_t K, smval_t *out) {
  smw_t *s = &SMW[d];
  uint64_t tp = ticks();
  uint64_t seq = atomic_load_explicit(&s->posted, memory_order_relaxed) + 1;
  if (seq > SM_RING && atomic_load_explicit(&s->done, memory_order_acquire) < seq - SM_RING) {
    uint64_t t0 = ticks(); SM_SPIN(atomic_load_explicit(&s->done, memory_order_acquire) >= seq - SM_RING); SMC_RING[d] += ticks() - t0; }
  smjob_t *j = &s->j[seq % SM_RING];
  int ob = SM_MAXB * d + (int)(s->nw++ % (uint64_t)s->nb);
  j->lo = K; j->hi = top; j->s = 0; j->na = 0;
  size_t vub = 0;
  if (V->n > SMMAX_LIST) SMMAX_LIST = V->n;
  for (int i = 0; i < V->n; i++) {
    const smref_t *a = &V->a[i]; size_t ub = a->ub;
    if (atomic_load_explicit(&SMB[a->b].done, memory_order_acquire) == a->ver) ub = SMB[a->b].len;   // exact once written
    if (top && ub > top) ub = top;
    if (ub > vub) vub = ub;
    if (ub > K) {
      if (a->b == ob) sm_die("a job would read the buffer it writes");
      j->a[j->na++] = *a;
      atomic_fetch_add_explicit(&SMB[a->b].rd[a->ver % SM_RDV], 1, memory_order_relaxed);
    }
  }
  // the power only if an addend can reach K (else q = 0); the size walk (mark, with 8 bits of slack for the sums)
  // decides which slots build one; a nonzero q at a slot without one stops the engine
  pw_t *sl = vub > K ? slot(d, K) : 0;
  uint64_t tw = ticks();
  const pw_t *pw = sl && (sl->needed || ALLPOW) ? getpow(d, K) : 0;
  SMC_POW += ticks() - tw;                                            // the power thread behind (start-up), not posting
  if (pw && !pw->p) pw = 0;
  j->s = pw;
  uint64_t over = ++SMB[ob].posted;
  j->ob = ob; j->over = over;
  atomic_store_explicit(&s->posted, seq, memory_order_release);
  sm_bell(d);
  SMC_POST[d] += ticks() - tp;
  // the product's bound: q < (addends reaching K) * 2^(64 (vub - K)), so at most vub - K + 1 limbs
  size_t qmax = vub > K ? vub - K + 1 : 0;
  smval_t b; smB(d, V, K, &b);
  out->n = 0;
  if (qmax) sm_push(out, (smref_t){ob, over, qmax + (pw ? pw->n : 0) + 1});
  for (int i = 0; i < b.n; i++) sm_push(out, b.a[i]);
  if (K > PIPEK) NNODE[d]++;                                          // bottom nodes are counted by the old A
}
static int sm_table(uint64_t K) { for (int t = 0; t < SMNTK; t++) if (SMTK[t] == K) return t; return -1; }
// a bottom node's B part: the main thread sums [0, K) of every addend and runs the old path (the pipeline) on that
// sum mod 2^(64K); its output is one addend, and the excess c one more (c 3^(64K), from the table)
static void sm_bottom(int d, const smval_t *V, uint64_t K, smval_t *out) {
  const limb *sp[SM_MAXA]; size_t sl[SM_MAXA]; int ns = 0;
  SMWHERE = 2;
  int ob = SB_POUT + SMPO, oz = SB_ONES + SMPO; SMPO ^= 1;
  int npre = 0; size_t accn = 0;
  for (int i = 0; i < V->n; i++) {
    smbuf_t *b = &SMB[V->a[i].b];
    if (V->a[i].b == ob || V->a[i].b == oz) sm_die("a bottom would read the buffer it writes");
    if (atomic_load_explicit(&b->done, memory_order_acquire) < V->a[i].ver && SMPRE && ns + (npre > 0) >= 2) {
      uint64_t p0 = ticks();                                          // pre-sum what is there while a product is late
      if (npre) { sp[ns] = SMRA; sl[ns] = accn; ns++; }
      accn = sm_sum(SMR, sp, sl, ns); { limb *t = SMRA; SMRA = SMR; SMR = t; }
      npre = 1; ns = 0; SMN_PRE[d]++; SMC_PRE[d] += ticks() - p0;
    }
    if (atomic_load_explicit(&b->done, memory_order_acquire) < V->a[i].ver) {
      uint64_t w0 = ticks(); SM_SPIN(atomic_load_explicit(&b->done, memory_order_acquire) >= V->a[i].ver);
      SMC_WAITD[b->d] += ticks() - w0; SMN_WAITD[b->d]++;
    }
    size_t e = b->len < K ? b->len : K;
    if (e) {
      sp[ns] = b->p; sl[ns] = e; ns++; SML_SUM[d] += e;
      for (size_t pf = 0; pf < e; pf += 8) __builtin_prefetch(b->p + pf, 0, 0);
    }
  }
  if (npre && accn) { sp[ns] = SMRA; sl[ns] = accn; ns++; }
  uint64_t t1 = ticks();
  limb c = 0; const limb *r; size_t rn;
  if (ns == 1) { r = sp[0]; rn = norm(sp[0], sl[0]); if (rn > K) { if (rn > K + 1) sm_die("bottom excess above one limb"); c = sp[0][K]; rn = norm(sp[0], K); } }   // one addend (or the pre-sum): in place
  else { rn = sm_sum(SMR, sp, sl, ns); r = SMR; if (rn > K) { if (rn > K + 1) sm_die("bottom excess above one limb"); c = SMR[K]; rn = norm(SMR, K); } SMN_ADD[d] += ns - 1; }
  SMC_SUM[d] += ticks() - t1; SMN_BOT[d]++;
  smbuf_t *b = &SMB[ob], *z = &SMB[oz]; uint64_t ver = ++b->posted, zver = ++z->posted;
  if (atomic_load_explicit(&b->rd[(ver - 1) % SM_RDV], memory_order_acquire) || atomic_load_explicit(&z->rd[(zver - 1) % SM_RDV], memory_order_acquire)) {
    uint64_t w0 = ticks(); SMWHERE = 3;
    SM_SPIN(!atomic_load_explicit(&b->rd[(ver - 1) % SM_RDV], memory_order_acquire) && !atomic_load_explicit(&z->rd[(zver - 1) % SM_RDV], memory_order_acquire));
    SMC_POUT += ticks() - w0; SMN_POUT++; }
  SMWHERE = 4;
  size_t on = A(d, r, rn, K, b->p, 0);
  SMWHERE = 1;
  size_t zn = 0;
  if (SMSTRESS && on >= 2) {                                          // Y = (Y - (2^(64(on-1)) - 1)) + (2^(64(on-1)) - 1)
    size_t m = on - 1;
    b->p[m]--; b->p[m] += mpn_add_1(b->p, b->p, m, 1); on = norm(b->p, on); zn = m;
  }
  b->len = on; z->len = zn;
  atomic_store_explicit(&b->done, ver, memory_order_release);
  atomic_store_explicit(&z->done, zver, memory_order_release);
  out->n = 0;
  if (on) sm_push(out, (smref_t){ob, ver, on});
  if (zn) sm_push(out, (smref_t){oz, zver, zn});
  if (c) {
    int t = sm_table(K);
    if (t < 0 || c >= SM_MAXA) sm_die("bottom excess without a table entry");
    int tb = SB_TAB + t * SM_MAXA + (int)c;
    sm_push(out, (smref_t){tb, 1, SMB[tb].len});
    SMN_EXC++; if (c > SMMAX_EXC) SMMAX_EXC = c;
  }
}
static void smB(int d, const smval_t *V, uint64_t K, smval_t *out) {
  if (K <= PIPEK) { sm_bottom(d, V, K, out); return; }
  uint64_t k1 = split(K);
  smval_t mid;
  smA(d + 1, V, K, k1, &mid);                                      // first child: every addend cut to [0, K)
  smA(d + 1, &mid, 0, K - k1, out);                                // second child: all of the first child's addends
}
// a root: whole number in, whole number out (out must not alias in); the value is summed once at the exit
static size_t sm_root(int d, const limb *in, size_t n, uint64_t K, limb *out) {
  smbuf_t *ib = &SMB[SB_IN]; uint64_t ver = ++ib->posted;
  SM_SPIN(atomic_load_explicit(&ib->rd[(ver - 1) % SM_RDV], memory_order_acquire) == 0);
  ib->p = (limb *)in; ib->len = n = norm(in, n);
  atomic_store_explicit(&ib->done, ver, memory_order_release);
  smval_t V = {0}, R;
  if (n) sm_push(&V, (smref_t){SB_IN, ver, n});
  smA(d, &V, 0, K, &R);
  uint64_t t0 = ticks(); SMWHERE = 5;
  for (int e = 0; e < MAXD; e++) if (SMDEP[e]) SM_SPIN(atomic_load_explicit(&SMW[e].done, memory_order_acquire) == atomic_load_explicit(&SMW[e].posted, memory_order_relaxed));
  // one pass over every addend, split over FLINT's pool (add_into per addend passed over the whole output each time)
  const limb *sp[SM_MAXA]; size_t sl[SM_MAXA], L = 0; int ns = 0;
  for (int i = 0; i < R.n; i++) {
    smbuf_t *b = &SMB[R.a[i].b];
    if (atomic_load_explicit(&b->done, memory_order_acquire) != R.a[i].ver) sm_die("an addend of the result is missing");
    if (b->len) { sp[ns] = b->p; sl[ns] = b->len; if (b->len > L) L = b->len; ns++; }
  }
  size_t on;
  if (L >= PADD && TH > 1) {
    int keep = flint_get_num_threads() - 1;
    _flint_set_num_workers(TH - 1);
    on = sm_psum(out, sp, sl, ns, L, TH < 32 ? TH : 32);
    _flint_set_num_workers(keep);
  } else on = ns ? sm_sum(out, sp, sl, ns) : 0;
  SMC_EXIT += ticks() - t0; SMN_ROOT++;
  return on;
}

// ---- setup, report ---------------------------------------------------------------------------------------------
// depths that hold SM nodes (K > PIPEK) or bottom nodes (children of SM nodes); each needs a worker. Returns 0 if one
// has none (then -SM is off).
static int sm_setup(const size_t *inmax, const int *hw) {
  { double t0 = now(); uint64_t k0 = ticks(); while (now() - t0 < 0.02) ; SM_HZ = (uint64_t)((ticks() - k0) / (now() - t0)); }
  int need[MAXD] = {0};
  for (int d = DD; d <= DEPTH; d++) need[d] = KMAX[d] > PIPEK || (d > DD && KMAX[d - 1] > PIPEK);
  for (int d = DD; d <= DEPTH; d++) if (need[d] && !hw[d]) { fprintf(stderr, "-SM 1 off: depth %d (K up to %lu) has no worker\n", d, (unsigned long)KMAX[d]); return 0; }
  for (int d = DD; d <= DEPTH; d++) if (need[d]) {
    size_t cap = inmax[d] + (size_t)(KMAX[d] * LOG2_3) + 16;
    int nb = SMNB ? SMNB : KMAX[d] <= 65536 ? 4 : 2; if (nb < 2) nb = 2; if (nb > SM_MAXB) nb = SM_MAXB;
    SMW[d].nb = nb;
    for (int b = 0; b < nb; b++) { smbuf_t *x = &SMB[SM_MAXB * d + b]; x->p = xalloc(cap); x->cap = cap; x->d = d; }
    SMW[d].spint = KMAX[d] < SPINK ? SM_HZ / 1000 : SM_HZ / 50000;   // 1 ms / 20 us
    SMW[d].qcap = inmax[d] + 8; SMW[d].qb = xalloc(SMW[d].qcap); SMW[d].qa = KMIN[d] <= SMPK ? xalloc(SMW[d].qcap) : 0; SMDEP[d] = 1;
  }
  size_t pc = (size_t)PIPEK + (size_t)(PIPEK * LOG2_15) + 8 + PSLACK, po = PIPE ? pipe_outcap(PIPE, PIPEK, PIPEK) : 0;
  if (po > pc) pc = po;
  for (int b = 0; b < 2; b++) {
    SMB[SB_POUT + b].p = xalloc(pc + 8); SMB[SB_POUT + b].cap = pc + 8; SMB[SB_POUT + b].d = MAXD - 1;
    SMB[SB_ONES + b].p = xalloc(pc + 8); SMB[SB_ONES + b].cap = pc + 8; SMB[SB_ONES + b].d = MAXD - 1;
    memset(SMB[SB_ONES + b].p, 0xff, (pc + 8) * sizeof(limb));
  }
  SMB[SB_IN].d = MAXD - 1;
  SMR = xalloc(PIPEK + 8); SMRA = xalloc(PIPEK + 8);
  // the table: c 3^(64K) for every bottom size K and 1 <= c < SM_MAXA (static, written once)
  for (int d = DD + 1; d <= DEPTH; d++) if (KMAX[d - 1] > PIPEK) for (int i = 0; i < NPW[d]; i++) {
    uint64_t K = PW[d][i].K;
    if (K > PIPEK || sm_table(K) >= 0) continue;
    if (SMNTK == SM_NTK) { fprintf(stderr, "-SM 1 off: more than %d bottom sizes\n", SM_NTK); return 0; }
    int t = SMNTK; SMTK[SMNTK++] = K;
    mpz_t P; mpz_init(P); mpz_ui_pow_ui(P, 3, 64 * K); size_t pn = mpz_size(P);
    for (int c = 1; c < SM_MAXA; c++) {
      smbuf_t *b = &SMB[SB_TAB + t * SM_MAXA + c];
      b->p = xalloc(pn + 2); b->p[pn] = mpn_mul_1(b->p, mpz_limbs_read(P), pn, c); b->len = norm(b->p, pn + 1); b->cap = pn + 2;
      b->d = MAXD - 1; b->posted = 1; atomic_store(&b->done, 1);
    }
    mpz_clear(P);
  }
  return 1;
}
static void sm_report(double ghz) {
  double g = ghz * 1e9, sum = 0, wt = 0, ring = 0, post = -(double)SMC_POW / g, pre = 0; uint64_t nb = 0, lm = 0, na = 0, npr = 0;
  for (int d = 0; d < MAXD; d++) { pre += SMC_PRE[d] / g; npr += SMN_PRE[d]; sum += SMC_SUM[d] / g; wt += SMC_WAITD[d] / g; ring += SMC_RING[d] / g; post += SMC_POST[d] / g; nb += SMN_BOT[d]; lm += SML_SUM[d]; na += SMN_ADD[d]; }
  fprintf(stderr, "sums (-SM 1%s): %lu roots; main thread: bottom sums %.3f s (%lu bottoms, %.0f limbs and %.2f adds each), waits for products %.3f s, "
          "for bottom-output readers %.3f s (%lu times), ring full %.3f s, posting %.3f s (+ %.3f s waiting for powers), exit sums %.3f s; pre-sums %.3f s (%lu); excess at %lu bottoms (largest %lu), longest list %lu\n",
          SMSTRESS ? ", stress" : "", (unsigned long)SMN_ROOT, sum, (unsigned long)nb, nb ? (double)lm / nb : 0, nb ? (double)na / nb : 0, wt, SMC_POUT / g, (unsigned long)SMN_POUT,
          ring, post, SMC_POW / g, SMC_EXIT / g, pre, (unsigned long)npr, (unsigned long)SMN_EXC, (unsigned long)SMMAX_EXC, (unsigned long)SMMAX_LIST);
  fprintf(stderr, "depth  Kmax      jobs   idle_s  in_wait_s  sum_s  rd_wait_s  prod_s   chk_s  limbs/job adds/job overflows in_place team_sums fused  main_sum_s  main_wait_s(n)  pre_sums  pre_s  flint_sums\n");
  for (int d = 0; d < MAXD; d++) if (SMDEP[d]) {
    smw_t *s = &SMW[d];
    fprintf(stderr, "%3d %10lu %8lu %8.3f %8.3f %8.3f %8.3f %8.3f %8.3f %8.0f %8.2f %8lu %8lu %8lu %8lu %8.3f %8.3f(%lu) %8lu %8.3f %8lu\n", d, (unsigned long)KMAX[d], (unsigned long)s->n_job,
            s->c_idle / g, s->c_in / g, s->c_sum / g, s->c_rd / g, s->c_prod / g, s->c_chk / g,
            s->n_job ? (double)s->l_sum / s->n_job : 0, s->n_job ? (double)s->n_add / s->n_job : 0, (unsigned long)s->n_ovf,
            (unsigned long)s->n_inpl, (unsigned long)s->n_tsum, (unsigned long)s->n_fused, SMC_SUM[d] / g, SMC_WAITD[d] / g, (unsigned long)SMN_WAITD[d],
            (unsigned long)s->n_pre, s->c_pre / g, (unsigned long)s->n_psum);
  }
  fprintf(stderr, "sums: workers' waits for inputs by the depth that produced the input (depth K: from depth(K) waits, s; 'b' = bottom outputs)\n");
  for (int d = 0; d < MAXD; d++) if (SMDEP[d]) {
    smw_t *s = &SMW[d]; int any = 0;
    for (int e = 0; e <= MAXD; e++) if (s->lw_n[e]) {
      if (!any) { fprintf(stderr, "%3d %10lu:", d, (unsigned long)KMAX[d]); any = 1; }
      if (e == MAXD) fprintf(stderr, " b %lu %.3f", (unsigned long)s->lw_n[e], s->lw_t[e] / g);
      else fprintf(stderr, " d%d(%lu) %lu %.3f", e, (unsigned long)KMAX[e], (unsigned long)s->lw_n[e], s->lw_t[e] / g);
    }
    if (any) fprintf(stderr, "\n");
  }
}
