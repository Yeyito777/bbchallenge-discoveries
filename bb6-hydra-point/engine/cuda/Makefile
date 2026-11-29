# cuda/Makefile: libgpuntt.a (linked by the engine with USE_CUDA=1) and bench_ntt (bit-exact tests vs GMP + benchmarks)
#   make                 all archs (sm_80 sm_86 sm_89 sm_90 + compute_90 PTX)
#   make ARCH=sm_86      one arch (faster builds while developing)
#   make check           ./bench_ntt test
#   make FLINT=/prefix   bench_ntt with FLINT baseline timings
NVCC     ?= $(shell command -v nvcc 2>/dev/null || echo /usr/local/cuda/bin/nvcc)
ARCH     ?=
ifeq ($(ARCH),)
GENCODE  := -gencode arch=compute_80,code=sm_80 -gencode arch=compute_86,code=sm_86 \
            -gencode arch=compute_89,code=sm_89 -gencode arch=compute_90,code=sm_90 \
            -gencode arch=compute_90,code=compute_90
else
GENCODE  := -arch=$(ARCH)
endif
NVFLAGS  ?= -O3 -std=c++17 $(GENCODE) -Xcompiler -fPIC,-Wall,-Wextra -Werror all-warnings
GMP_INC  ?=
GMP_LIB  ?= -lgmp
# FLINT=prefix (optional): bench_ntt also times flint_mpn_mul (CPU baseline columns)
ifneq ($(FLINT),)
GMP_INC  += -DHAVE_FLINT -I$(FLINT)/include
GMP_LIB  := -L$(FLINT)/lib -Xlinker -rpath=$(FLINT)/lib -lflint $(GMP_LIB)
endif

all: libgpuntt.a bench_ntt

gpu_ntt.o: gpu_ntt.cu gpu_ntt.h gpu_arith.cuh
	$(NVCC) $(NVFLAGS) -c $< -o $@

libgpuntt.a: gpu_ntt.o
	rm -f $@
	ar rcs $@ $^

bench_ntt: bench_ntt.cu libgpuntt.a gpu_ntt.h
	$(NVCC) $(NVFLAGS) -Xcompiler -fopenmp $(GMP_INC) $< -o $@ libgpuntt.a $(GMP_LIB) -lgomp

check: bench_ntt
	./bench_ntt test

clean:
	rm -f gpu_ntt.o libgpuntt.a bench_ntt

.PHONY: all check clean
