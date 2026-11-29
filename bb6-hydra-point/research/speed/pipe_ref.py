#!/usr/bin/env python3
"""Reference model of the pipeline bottom of DESIGN.md: redundant chunks, no carry between stages.
Checks the block map against plain iteration, including loads with overflow in the top chunk and
nodes continued without normalizing.  python3 pipe_ref.py"""
import random
H = lambda x: x + (x >> 1)
def Hn(x, n):
    for _ in range(n): x = H(x)
    return x

def block(Y, c, P):
    """One block of 64c steps on the chunk list Y (values below 2^(64(c+1))).  Returns the new list."""
    B = 1 << (64 * c)
    X0, v = Y[0] % B, Y[0] // B
    Z = Hn(X0, 64 * c) + v * P
    Pi = [0] + [y * P for y in Y[1:]] + [0, 0]          # Pi[j] = Y_j P, Pi[0] unused
    piece = lambda j, t: (Pi[j] >> (64 * c * t)) % B if t < 2 else Pi[j] >> (128 * c)
    n = len(Y)
    out = []
    for i in range(n + 2):
        if i == 0: y = Z % B + piece(1, 0)
        elif i == 1: y = Z // B + piece(1, 1) + piece(2, 0)
        else: y = (piece(i - 1, 2) if i - 1 <= n else 0) + (piece(i, 1) if i <= n else 0) + (piece(i + 1, 0) if i + 1 <= n else 0)
        assert y < 3 * B, "chunk overflow"
        out.append(y)
    while len(out) > 1 and out[-1] == 0: out.pop()
    return out

def value(Y, c): return sum(y << (64 * c * j) for j, y in enumerate(Y))

def main():
    rng = random.Random(7)
    cases = 0
    for c in (1, 2, 4, 16):
        B, P = 1 << (64 * c), 3 ** (64 * c)
        for _ in range(60 if c < 16 else 12):
            nch = rng.randrange(1, 9)
            # redundant start: every chunk may exceed B (top limb up to 2), as after an earlier block or a load
            Y = [rng.randrange(0, 3 * B) for _ in range(nch)]
            x = value(Y, c)
            blocks = rng.randrange(1, 7)
            for b in range(blocks):
                Y = block(Y, c, P)
                x = (x >> (64 * c)) * P + Hn(x % B, 64 * c)      # the block map on the true integer
                assert value(Y, c) == x
            cases += 1
        # a whole node: load r of K limbs, run K/c blocks, compare with plain iteration; then inject q*3^K and go on
        for _ in range(6 if c < 16 else 2):
            K = c * rng.randrange(1, 5)
            r, q = rng.getrandbits(64 * K), rng.getrandbits(64 * rng.randrange(0, 2 * K + 1))
            Y = [(r >> (64 * c * j)) % B for j in range(K // c)]
            for _ in range(K // c): Y = block(Y, c, P)
            assert value(Y, c) == Hn(r, 64 * K)
            a = q * 3 ** (64 * K) + Hn(r, 64 * K)                # A([r|q], K)
            assert a == Hn(r + (q << (64 * K)), 64 * K)
            # second child without normalizing: add the product chunk-wise, no carries, continue K more limbs
            Pr = q * 3 ** (64 * K)
            nY = max(len(Y), (Pr.bit_length() + 64 * c - 1) // (64 * c))
            Y = [(Y[j] if j < len(Y) else 0) + ((Pr >> (64 * c * j)) % B) for j in range(nY)]
            assert value(Y, c) == a
            for _ in range(K // c): Y = block(Y, c, P)
            assert value(Y, c) == Hn(a, 64 * K)
            cases += 1
    print(f"{cases} cases: redundant-chunk block map equals plain iteration; chunks stay below 3B")

if __name__ == "__main__":
    main()
