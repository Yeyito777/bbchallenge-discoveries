#!/usr/bin/env python3
"""End-to-end certificate for a Hydra run, checked in linear time.

Claim.  Let x0 >= 0, N >= 0, bits e_0..e_(N-1) in {0,1} and an integer X satisfy

    2^N * X + sum_{i<N} e_i * 2^i * 3^(N-1-i) = 3^N * x0.            (*)

Then e_i = H^i(x0) mod 2 for every i and X = H^N(x0), where H(n) = floor(3n/2).
(Reduce (*) mod 2 to get e_0 = x0 mod 2, subtract, divide by 2, repeat.)

So a run that logs its leaf inputs (which are the parities, K at a time) and its full
final number can be checked by testing (*) modulo a few random primes: one pass over the
log and one pass over the final number.  This script does that at small sizes and injects
faults.  It shares no code with the engine: the "engine" here is direct iteration.
"""
import random, sys

def H(x): return x + (x >> 1)          # floor(3x/2) for x >= 0

def is_prime(n):
    if n < 2: return False
    for q in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37):
        if n % q == 0: return n == q
    d, s = n - 1, 0
    while d % 2 == 0: d //= 2; s += 1
    for a in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37):
        y = pow(a, d, n)
        if y in (1, n - 1): continue
        for _ in range(s - 1):
            y = y * y % n
            if y == n - 1: break
        else: return False
    return True

def rand_prime(rng, bits=61):
    while True:
        p = rng.getrandbits(bits) | (1 << (bits - 1)) | 1
        if is_prime(p): return p

# ---------------------------------------------------------------- the run being checked
def engine(x0, N, K, corrupt_at=None):
    """Direct iteration.  Returns (leaf inputs R_j = x_(jK) mod 2^K, final X).
    corrupt_at=t flips one bit of the state at step t and carries on consistently,
    which is what a silent hardware or software fault inside a real run looks like."""
    assert N % K == 0
    x, log, mask = x0, [], (1 << K) - 1
    for t in range(N):
        if corrupt_at is not None and t == corrupt_at: x ^= 1 << 7
        if t % K == 0: log.append(x & mask)
        x = H(x)
    return log, x

# ---------------------------------------------------------------- the checker
def leaf_block_sum(R, K):
    """P_K(R) = 3^K R - 2^K H^K(R) = sum of e_i 2^i 3^(K-1-i) over the K parities of R,
    recomputed from the logged input alone."""
    y = R
    for _ in range(K): y = H(y)
    return 3**K * R - (y << K)

def check(x0, N, K, log, X, primes):
    """Test (*) modulo each prime.  Linear in the size of the log and of X."""
    ok = True
    for p in primes:
        s, pow2, t3, t2 = 0, 1, pow(3, K, p), pow(2, K, p)
        for R in log:                                   # Horner over the leaves
            s = (s * t3 + pow2 * (leaf_block_sum(R, K) % p)) % p
            pow2 = pow2 * t2 % p
        ok &= (pow(2, N, p) * (X % p) + s - pow(3, N, p) * x0) % p == 0
    return ok

def check_subtree(R, O, K, leaf, log, primes):
    """Local form for one node: input R (K bits), full output O.  2^K O + P = 3^K R."""
    ok = True
    for p in primes:
        s, pow2, t3, t2 = 0, 1, pow(3, leaf, p), pow(2, leaf, p)
        for r in log:
            s = (s * t3 + pow2 * (leaf_block_sum(r, leaf) % p)) % p
            pow2 = pow2 * t2 % p
        ok &= (pow(2, K, p) * (O % p) + s - pow(3, K, p) * (R % p)) % p == 0
    return ok

def main():
    rng = random.Random(int(sys.argv[1]) if len(sys.argv) > 1 else 20261110)
    primes = [rand_prime(rng) for _ in range(4)]
    x0, results = 10, []
    for N, K in ((4096, 64), (65536, 1024), (200704, 1024)):
        log, X = engine(x0, N, K)
        # reference value by plain iteration, independent of the log
        ref = x0
        for _ in range(N): ref = H(ref)
        assert X == ref
        good = check(x0, N, K, log, X, primes)
        # fault 1: one flipped bit in one logged leaf input, X untouched
        bad1 = list(log); j = rng.randrange(len(log)); bad1[j] ^= 1 << rng.randrange(K)
        f1 = check(x0, N, K, bad1, X, primes)
        # fault 2: X off by one, or one flipped high bit
        f2 = check(x0, N, K, log, X + 1, primes) or check(x0, N, K, log, X ^ (1 << (X.bit_length() // 2)), primes)
        # fault 3: state corrupted mid-run, run continues consistently (log and X agree with each other)
        log3, X3 = engine(x0, N, K, corrupt_at=rng.randrange(1, N))
        f3 = check(x0, N, K, log3, X3, primes)
        # fault 4: the last leaf's parities wrong but X right
        bad4 = list(log); bad4[-1] ^= 1
        f4 = check(x0, N, K, bad4, X, primes)
        results.append((N, K, good, f1, f2, f3, f4))
        print(f"N={N:7d} leaf={K:5d}  true run accepted: {good}   faults accepted: "
              f"log bit {f1}, final number {f2}, mid-run state {f3}, last leaf {f4}")
        assert good and not (f1 or f2 or f3 or f4)

    # local (per-subtree) form, for runs that keep only the last bits of the final number
    N, K, leaf = 65536, 16384, 1024
    xs = [x0]
    for _ in range(N): xs.append(H(xs[-1]))
    allok, anybad = True, False
    for t in range(0, N, K):
        R = xs[t] & ((1 << K) - 1)
        O = R
        sub = []
        for i in range(K):
            if i % leaf == 0: sub.append(O & ((1 << leaf) - 1))
            O = H(O)
        allok &= check_subtree(R, O, K, leaf, sub, primes)
        anybad |= check_subtree(R, O + 2, K, leaf, sub, primes)
    print(f"per-subtree form, {N // K} subtrees of {K} steps: all accepted: {allok}; wrong output accepted: {anybad}")
    assert allok and not anybad

    # why the final number must be a real integer the run actually produced:
    # an X derived from the log by ring operations satisfies (*) for ANY log.
    N, K = 4096, 64
    log, X = engine(x0, N, K)
    fake = [rng.getrandbits(K) for _ in log]
    p = primes[0]
    s, pow2 = 0, 1
    for R in fake:
        s = (s * pow(3, K, p) + pow2 * (leaf_block_sum(R, K) % p)) % p
        pow2 = pow2 * pow(2, K, p) % p
    X_virtual = (pow(3, N, p) * x0 - s) * pow(pow(2, N, p), -1, p) % p
    vac = (pow(2, N, p) * X_virtual + s - pow(3, N, p) * x0) % p == 0
    print(f"random log with an X derived from that same log: accepted: {vac}  (expected True: such an X proves nothing)")
    print("all checks behaved as expected")

if __name__ == "__main__":
    main()
