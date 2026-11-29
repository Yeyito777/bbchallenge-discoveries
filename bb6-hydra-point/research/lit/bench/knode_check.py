# Check the k-ary node identity used for FFT trading:
# 2^(jL) z_j = 3^(jL) y - sum_{i<j} 2^(iL) 3^((j-1-i)L) P_i, with P_i = 3^L r_i - 2^L H^L(r_i), r_i = z_i mod 2^L.
import random
def H(n, s):
    for _ in range(s): n = 3 * n // 2
    return n
random.seed(1)
for trial in range(300):
    L = random.randint(1, 40); k = random.randint(1, 8); y = random.getrandbits(random.randint(1, 400))
    z, P = y, []
    for j in range(k + 1):
        V = 3**(j*L) * y - sum(2**(i*L) * 3**((j-1-i)*L) * P[i] for i in range(j))
        assert V == 2**(j*L) * z, (trial, j)
        r = z % 2**L; P.append(3**L * r - 2**L * H(r, L)); z = H(z, L)
print("ok 300 random (y, L, k)")
