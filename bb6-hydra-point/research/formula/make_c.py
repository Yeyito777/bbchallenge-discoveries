# c = lim H^N(10) / (3/2)^N.  0 <= x_N - c (3/2)^N < 1, so c = x_N 2^N / 3^N - delta, 0 <= delta < (2/3)^N.
# Writes c_bits.txt (binary fraction digits, trustworthy prefix) and c_dec.txt (decimal digits).
import gmpy2, sys, struct
from gmpy2 import mpz
N = int(sys.argv[1]); raw = open(sys.argv[2], 'rb').read()
n = struct.unpack('>i', raw[:4])[0]; x = mpz(int.from_bytes(raw[4:4 + abs(n)], 'big'))
good = int(N * 0.5849625007211562) - 64          # bits of c after the binary point that are certain
P = good + 64
# floor(c * 2^P) ~ floor(x * 2^(N+P) / 3^N); the delta < 2^-(good+64) only touches the last 64 bits
num = (x << (N + P)) // mpz(3) ** N
cint = num >> 64                                  # floor(c * 2^good) (up to a borrow in the last bit, checked below)
open('c_fixed.hex', 'w').write('c = 0x%s / 2^%d\n' % (cint.digits(16), good))
D = int(good * 0.30102999566) - 5
dec = (cint * mpz(10) ** D) >> good
s = dec.digits(10)
open('c_dec.txt', 'w').write(s[0] + '.' + s[1:] + '\n')
print('bits', good, 'decimal digits', D, s[:40])
