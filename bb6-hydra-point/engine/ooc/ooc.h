// Out-of-core multiply (see ooc.c).
#ifndef OOC_H
#define OOC_H
#include <stddef.h>
typedef struct ooc_obj ooc_obj_t;
ooc_obj_t *ooc_obj_ram(size_t bytes);
ooc_obj_t *ooc_obj_wrap(void *mem, size_t bytes);
ooc_obj_t *ooc_obj_view(const ooc_obj_t *src, size_t off);
ooc_obj_t *ooc_obj_named(const char *const *dirs, int ndirs, const char *name, size_t bytes, size_t stripe, int direct, int mode);
void ooc_obj_unlink(const char *const *dirs, int ndirs, const char *name);
void ooc_obj_sync(ooc_obj_t *o);
ooc_obj_t *ooc_obj_files(const char *const *dirs, int ndirs, const char *name, size_t bytes, size_t stripe, int direct);
void ooc_obj_free(ooc_obj_t *o);
void ooc_obj_rw(ooc_obj_t *o, size_t off, void *buf, size_t len, int wr);
size_t ooc_obj_read_bytes(const ooc_obj_t *o);
size_t ooc_obj_write_bytes(const ooc_obj_t *o);
// where temporaries go
typedef struct ooc_tmp { ooc_obj_t *(*make)(struct ooc_tmp *, const char *name, size_t bytes); void *ctx; } ooc_tmp_t;
typedef struct { unsigned long l2, M, G, M3, np, bits; int threads; unsigned long prime; size_t mem;
                 size_t ram;      // bytes of RAM the product may use for its transform stores (the rest on disk); 0 = all on disk
                 int nopack;      // 1: transform stores as raw doubles (64 bits per residue) instead of 50-bit packed
                 int bhat;        // limits only: the plan of a cached transform (its products' pass 2 holds one row buffer)
                 int nofault;     // test hook scope: OOC_FAULT=2 skips this product (the engine sets it for its power squarings)
                 int nadd;        // [DISK] sums: A has nadd more addends (adds[i], addn[i] limbs, all aligned at limb 0); the product is (A + sum adds) x B
                 struct ooc_obj **adds; const unsigned long *addn;
                 int kmax;        // [DISK] sums: plan CRT headroom for up to kmax addends of A (a cached transform must be built with it)
                 unsigned long a0n; // [DISK] sums: limbs A itself holds when the product's an is longer (0 = an); A is read as zero past them
               } ooc_cfg_t;  // mem: per-thread bytes (memory-aware shape)  // prime: residue check (0 off)      // 0 = default
typedef struct { unsigned long np, bits, l1, l2, Rout; double t_pass1, t_pass2, t_pass3, t_fixup; size_t store_bytes, io_bytes;
                 unsigned long ra, rb, rz; int checked, check_ok; size_t ram_bytes, disk_bytes; } ooc_stats_t;   // ram/disk: transform store bytes held in RAM / on disk
int ooc_plan_info(unsigned long an, unsigned long bn, const ooc_cfg_t *cfg, ooc_stats_t *st);   // plan only
// every limit the multiply depends on, for one shape (startup check): 1 inside, 0 no plan, -1 outside; why says which
typedef struct { unsigned long np, bits, l1, l2, Lt, adic, R, C, M, G, M3, Rout, alen, blen; double prod_bits, headroom_bits, idx_bits;
                 size_t store_bytes, oh_bytes, thread_bytes, tiles, tile_bytes; } ooc_limits_t;
int ooc_plan_limits(unsigned long an, unsigned long bn, const ooc_cfg_t *cfg, ooc_limits_t *L, char *why, size_t whylen);
// Z (an+bn limbs, zero-filled) = A * B; returns 0 if no plan fits, -1 if the residue check fails
int ooc_mul(ooc_obj_t *Z, ooc_obj_t *A, unsigned long an, ooc_obj_t *B, unsigned long bn, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, ooc_stats_t *st);
// cached transform of a fixed B, reused for products with A of at most an_max limbs
typedef struct ooc_bhat ooc_bhat_t;
ooc_bhat_t *ooc_bhat_new(ooc_obj_t *B, unsigned long bn, unsigned long an_max, ooc_tmp_t *tmp, const ooc_cfg_t *cfg);
int ooc_mul_bhat(ooc_obj_t *Z, ooc_obj_t *A, unsigned long an, ooc_bhat_t *H, ooc_tmp_t *tmp, const ooc_cfg_t *cfg, ooc_stats_t *st);
size_t ooc_bhat_bytes(const ooc_bhat_t *H);
void ooc_bhat_free(ooc_bhat_t *H);
void ooc_throttle(int on);              // the chain is streaming: background objects pause
unsigned long ooc_throttle_pauses(void);
void ooc_obj_bg(ooc_obj_t *o, int bg);
// asynchronous I/O pool (env OOC_IOTH threads, default 64; 0 = synchronous): requests issued, bytes, seconds spent waiting
void ooc_io_stats(unsigned long *reqs, double *wait_s);
void ooc_pool_stats(unsigned long *hits, unsigned long *miss, double *held);   /* OOC_POOL_GB: store files reused */
void ooc_pool_cap(double bytes);
void ooc_pbp_stats(unsigned long *nbhat, unsigned long *nonline, unsigned long *nstream, double *t_pbp, size_t *io_pbp);
#ifdef _GNU_SOURCE
#include <sched.h>
void ooc_io_cpus(const cpu_set_t *s);   /* [DISK] the I/O pool's cpus (engine -DC) */
#endif   /* the pool's default cap (0 = off); env OOC_POOL_GB overrides */
#endif
