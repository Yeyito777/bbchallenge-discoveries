#!/usr/bin/env python3
"""Checks on the evidence the Hydra Point run left, and the error bound of its certificate.

  python3 -I check_run.py          (from this folder; standard library only, < 1 s)

What it checks, all from files in this folder:
  1. result.bin is the 64-bit low limb 0x09fe79b53711fae7, odd, and matches run.err and SHA256SUMS.
  2. The start: H^33(10) = 6153400, and 33 + 64 * 1794028354934 = m.
  3. The 16 certificate segments (segments.tsv, from run.err and the earlier box's log) tile the
     114,817,814,715,776 certified steps.
  4. The four certificate primes (manifest.txt) are distinct primes in [2^60, 2^61).
  5. Segment r0's recorded sums satisfy its identity  in = A + (2/3)^S out  modulo each prime: the
     run's own final check, redone here from the manifest record.
  6. The probability that the run accepted a false certificate: the bound of PROOF.md, computed.
"""
import hashlib, math, os, sys

here = os.path.dirname(os.path.abspath(__file__))
def path(f): return os.path.join(here, f)
ok = True
def check(cond, what):
    global ok
    print(("OK   " if cond else "FAIL ") + what)
    ok &= bool(cond)

M = 114817814715809
M_LONG = 114817814715776
LOW = 0x09fe79b53711fae7

# 1. the result
b = open(path("result.bin"), "rb").read()
low = int.from_bytes(b, "little")
check(len(b) == 8 and low == LOW, "result.bin = 0x%016x (8 bytes)" % low)
check(low & 1 == 1, "H^m(10) mod 2 = %d (odd: the machine halts, Run.v)" % (low & 1))
err = open(path("run.err"), errors="replace").read()
check("certificate: OK (114817814715809 steps" in err, "run.err ends the run with 'certificate: OK (114817814715809 steps ...'")
sums = dict(l.split()[::-1] for l in open(path("SHA256SUMS")) if l.strip())
for f, h in sorted(sums.items()):
    check(hashlib.sha256(open(path(f), "rb").read()).hexdigest() == h, "sha256 of %s" % f)

# 2. the start
def H(x): return 3 * x // 2
x = 10
for _ in range(33): x = H(x)
check(x == 6153400, "H^33(10) = %d" % x)
check(33 + 64 * 1794028354934 == M and M_LONG == 64 * 1794028354934, "m = 33 + 64 * 1794028354934")

# 3. the segments
segs = []
for l in open(path("segments.tsv")):
    if l.startswith("#") or not l.strip(): continue
    key, steps, tb, src = l.rstrip("\n").split("\t")
    segs.append((key, int(steps), float(tb), src))
check(len(segs) == 16, "16 segments")
check(sum(s[1] for s in segs) == M_LONG, "segments cover %d steps = m - 33" % sum(s[1] for s in segs))
for key, steps, tb, src in segs:
    if src == "run.err":
        check(("certificate segment %s: OK (%d steps" % (key, steps)) in err, "run.err: segment %s OK, %d steps" % (key, steps))
check(" 16 segments," in err, "the final check counted all 16 segments")

# 4. the primes
man = {l.split()[0]: l.split()[1:] for l in open(path("manifest.txt")) if l.strip() and not l.startswith("#")}
P = [int(v) for v in man["CERTP"]]
def is_prime(n):                      # deterministic Miller-Rabin for n < 3.3e24
    if n < 2: return False
    for p in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41):
        if n % p == 0: return n == p
    d, s = n - 1, 0
    while d % 2 == 0: d //= 2; s += 1
    for a in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41):
        y = pow(a, d, n)
        if y in (1, n - 1): continue
        for _ in range(s - 1):
            y = y * y % n
            if y == n - 1: break
        else: return False
    return True
check(len(set(P)) == 4 and all(is_prime(p) and 2**60 <= p < 2**61 for p in P), "4 distinct primes in [2^60, 2^61): %s" % P)

# 5. segment r0 from its manifest record:  G key last steps s.steps a0..a3 (rin rout rpre) x 4 prelen nlow
g = man["G"]
assert g[0] == "r0"
steps, ssteps = int(g[2]), int(g[3])
a = [int(v) for v in g[4:8]]
rr = [int(v) for v in g[8:20]]
check(steps == ssteps == segs[0][1], "r0 record: %d steps, as many in its leaf sums" % steps)
for k, p in enumerate(P):
    rin, rout = rr[3 * k], rr[3 * k + 1]
    c23 = 2 * pow(3, -1, p) % p
    check(rin == 6153400 % p and rin == (a[k] + rout * pow(c23, steps, p)) % p,
          "r0: in = A + (2/3)^S out mod p%d, with in = H^33(10)" % k)

# 6. the error bound (PROOF.md, section 3)
# Number of primes in [2^60, 2^61), from below, by Dusart's bounds:
#   x/ln x (1 + 1/ln x) <= pi(x) for x >= 599;  pi(x) <= x/ln x (1 + 1/ln x + 2.51/ln^2 x) for x > 1.
def lo(x): L = math.log(x); return x / L * (1 + 1 / L)
def hi(x): L = math.log(x); return x / L * (1 + 1 / L + 2.51 / L ** 2)
NPRIME = lo(2.0 ** 61) - hi(2.0 ** 60)
print("     primes in [2^60, 2^61) >= %.4g" % NPRIME)
LOG23 = math.log2(3)
total = 0.0
n_rest = M_LONG                        # steps from this segment's start to the end of the run
rows = []
for i, (key, S, tb, src) in enumerate(segs):
    in_bits = 23 if i == 0 else n_rest + 64     # r_d < 2^(n_d) (+64 for the last, which keeps q)
    out_bits = (tb + 0.01) * 8e12 + 64           # the stored output, rounded up
    # a false identity 3^S in - B - 2^S out = D != 0 has |D| < 2^(log2(3) S + in_bits) + 3^S + 2^(S + out_bits)
    logD = max(LOG23 * S + in_bits, S + out_bits) + 2
    bad = logD / 60                              # bad_primes_bound with b = 60
    pr = (bad / NPRIME) ** 4                     # 4 distinct primes, uniform among the primes of the range
    # the link to the next segment: two integers below 2^(n_next + 64) compared modulo the same primes
    nxt = n_rest - S
    plink = ((nxt + 66) / 60 / NPRIME) ** 4 if i + 1 < len(segs) else 0.0
    total += pr + plink
    rows.append((key, S, logD, pr + plink))
    n_rest -= S
for key, S, logD, pr in rows:
    print("     %-17s %16d steps  log2|D| < %.3g  P(false accept) < %.2g" % (key, S, logD, pr))
print("     total, all 16 segments and 15 links: P(false accept) < %.2g" % total)
check(total < 1e-15, "the certificate accepts a false run with probability below 1e-15")

print("ALL CHECKS PASSED" if ok else "SOME CHECKS FAILED")
sys.exit(0 if ok else 1)
