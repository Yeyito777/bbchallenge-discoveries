// FLINT fft_small one-prime forward+inverse timing, any arch: flintntt lo hi
#include <stdio.h>
#include <stdlib.h>
double flint_ntt_time(int L, unsigned long trunc);
int main(int argc, char **argv) {
  for (int L = atoi(argv[1]); L <= atoi(argv[2]); L++) { double t = flint_ntt_time(L, 1UL << L);
    printf("N=2^%2d flint fwd+inv %9.2f us (%.2f ns/pt)\n", L, t * 1e6, t * 1e9 / (1UL << L)); }
}
