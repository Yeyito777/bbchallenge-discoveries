# Cost model for a k-ary node with child fractions f (sum 1), "FFT model": product cost ~ output bits.
# Node of K steps, input r < 2^K. Child i (size f_i K) gets input of K + 0.585*sum_{j<i} f_j K bits,
# q_i = input - f_i K bits, product q_i * 3^(f_i K) has K + 0.585*F_i*K output bits (F_i = prefix sum incl. i).
# With T(K) = c K log2 K + ..., total cost per step-level = node_cost/K / H(f)  (H = entropy in bits).
import math, itertools, random
L = math.log2(1.5)
def score(f):
    F = 0; c = 0
    for x in f: F += x; c += 1 + L * F
    H = -sum(x * math.log2(x) for x in f)
    return c / H
print("binary 0.5:", score([.5,.5]))
for k in range(2, 7):
    best = (9, None)
    random.seed(k)
    f = [1/k]*k
    s = score(f)
    # local search
    for it in range(20000):
        g = [max(1e-3, x + random.gauss(0, 0.02)) for x in f]; t = sum(g); g = [x/t for x in g]
        sg = score(g)
        if sg < s: f, s = g, sg
    print(k, "equal %.4f" % score([1/k]*k), "best %.4f" % s, [round(x,3) for x in f])
