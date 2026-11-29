/* Time extracting ONE base-3 digit (the middle one) of a random B-bit number, vs full conversion (radix_bench). */
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <string.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}
int main(int argc,char**argv){
  unsigned long B=strtoul(argv[1],0,10), k=(unsigned long)(B*log(2)/log(3)/2);
  gmp_randstate_t st; gmp_randinit_default(st); gmp_randseed_ui(st,1);
  mpz_t x,p,q; mpz_inits(x,p,q,NULL); mpz_urandomb(x,st,B); mpz_setbit(x,B-1);
  double t0=now(); mpz_ui_pow_ui(p,3,k); mpz_tdiv_q(q,x,p); unsigned long d=mpz_fdiv_ui(q,3); double t1=now();
  printf("bits=%lu digit_index=%lu digit=%lu one_digit_time=%.3f\n",B,k,d,t1-t0);
  if(argc>2){ char*s=mpz_get_str(NULL,3,x); size_t L=strlen(s); printf("check digit from get_str: %c\n", s[L-1-k]); }
  return 0;}
