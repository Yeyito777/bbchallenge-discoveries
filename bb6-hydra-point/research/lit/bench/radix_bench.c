/* Time GMP radix conversion (binary <-> base 3) on random B-bit numbers, to compare with naive hydra timings. */
#include <gmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}
int main(int argc,char**argv){
  unsigned long B=strtoul(argv[1],0,10);
  gmp_randstate_t st; gmp_randinit_default(st); gmp_randseed_ui(st,1);
  mpz_t x,y; mpz_init(x); mpz_init(y); mpz_urandomb(x,st,B); mpz_setbit(x,B-1);
  double t0=now(); char*s=mpz_get_str(NULL,3,x); double t1=now();
  mpz_set_str(y,s,3); double t2=now();
  printf("bits=%lu get_str(b3)=%.3f set_str(b3)=%.3f ok=%d\n",B,t1-t0,t2-t1,mpz_cmp(x,y)==0);
  return 0;}
