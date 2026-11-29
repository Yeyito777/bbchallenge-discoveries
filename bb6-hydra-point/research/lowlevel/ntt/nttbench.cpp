// One NTT vs one NTT, same length, one ~50-bit prime, one thread:
//   HEXL (AVX-512 IFMA when available) ComputeForward+ComputeInverse   vs   FLINT fft_small sd_fft_trunc+sd_ifft_trunc (AVX2 doubles)
// usage: nttbench lo hi     (lengths 2^lo .. 2^hi)
#include <hexl/hexl.hpp>
extern "C" double flint_ntt_time(int L, unsigned long trunc);
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>
static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
int main(int argc, char **argv) {
  int lo = atoi(argv[1]), hi = atoi(argv[2]); int qb = argc > 3 ? atoi(argv[3]) : 50;
  for (int L = lo; L <= hi; L++) {
    uint64_t N = 1ull << L;
    // HEXL: 50-bit prime = 1 mod 2N (negacyclic)
    uint64_t q = intel::hexl::GeneratePrimes(1, qb, true, N)[0];
    intel::hexl::NTT ntt(N, q);
    std::vector<uint64_t> a(N), b(N);
    for (uint64_t i = 0; i < N; i++) a[i] = (i * 0x9e3779b97f4a7c15ull) % q;
    double t0 = now(); long reps = 0;
    do { ntt.ComputeForward(b.data(), a.data(), 1, 1); ntt.ComputeInverse(a.data(), b.data(), 1, 1); reps++; } while (now() - t0 < 0.3);
    double th = (now() - t0) / reps;
    double tf = flint_ntt_time(L, N);
    printf("N=2^%2d  hexl fwd+inv %9.2f us (%.2f ns/pt)   flint fwd+inv %9.2f us (%.2f ns/pt)   flint/hexl %.2f\n",
           L, th * 1e6, th * 1e9 / N, tf * 1e6, tf * 1e9 / N, tf / th);
  }
}
