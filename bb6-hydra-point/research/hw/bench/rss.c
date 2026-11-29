#include <gmp.h>
#include <flint/flint.h>
#include <flint/mpn_extras.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
int main(int argc,char**argv){ long n=1L<<atoi(argv[1]); int sq=argc>2;
 mp_limb_t *a=malloc(8*n),*b=malloc(8*n),*z=malloc(16*n);
 memset(a,0x5a,8*n); memset(b,0xa5,8*n); memset(z,0,16*n);
 struct rusage r; getrusage(RUSAGE_SELF,&r); long before=r.ru_maxrss;
 if(sq) flint_mpn_mul(z,a,n,a,n); else flint_mpn_mul(z,a,n,b,n);
 getrusage(RUSAGE_SELF,&r);
 printf("n=2^%s limbs in=%ld MB each, base rss=%ld MB, peak rss=%ld MB, scratch=%.2fx output bytes\n",argv[1],8*n>>20,before>>10,r.ru_maxrss>>10,((r.ru_maxrss-before)*1024.0)/(16.0*n));}
