F = deps/flint
FS = deps/src/flint-3.4.0/src
USE_FFTW ?= 1
CFLAGS = -O3 -march=native -Wall -Wno-unused-function -I$(F)/include -Ifftp
LDFLAGS = -L$(F)/lib -Wl,-rpath,$(abspath $(F)/lib) -lflint -lgmp -lpthread
ifeq ($(USE_FFTW),1)
CFLAGS += -DUSE_FFTW=1
LDFLAGS += -lfftw3
endif
# GPU offload (hydra.c -GPU, ooc/ooc_pbp.c OOC_GPU=1) against the C ABI in cuda/gpu_ntt.h:
#   USE_CUDA=1       the CUDA library cuda/libgpuntt.a (CUDA_HOME, default /usr/local/cuda)
#   USE_CUDA_STUB=1  the bit-exact CPU stand-in cuda/gpu_ntt_stub.c (GMP + 3-prime reference NTT), to test the bridge
# Neither: no GPU code and no CUDA dependency. bin/.gpuflags records the choice so switching rebuilds what it affects.
USE_CUDA ?= 0
USE_CUDA_STUB ?= 0
CUDA_HOME ?= /usr/local/cuda
GPUDEF =
GPULIB =
GPUDEP =
ifeq ($(USE_CUDA),1)
GPUDEF = -DUSE_CUDA -Icuda
GPULIB = cuda/libgpuntt.a -L$(CUDA_HOME)/lib64 -Wl,-rpath,$(CUDA_HOME)/lib64 -lcudart -lstdc++
GPUDEP = cuda/libgpuntt.a
else ifeq ($(USE_CUDA_STUB),1)
GPUDEF = -DUSE_CUDA -Icuda
GPULIB = bin/gpu_ntt_stub.o
GPUDEP = bin/gpu_ntt_stub.o
endif
$(shell mkdir -p bin; echo '$(GPUDEF) $(GPULIB)' | cmp -s - bin/.gpuflags || echo '$(GPUDEF) $(GPULIB)' > bin/.gpuflags)
bin/gpu_ntt_stub.o: cuda/gpu_ntt_stub.c cuda/gpu_ntt.h
	@mkdir -p bin; $(CC) -O2 -march=native -fopenmp -Wall -Icuda -c -o $@ $<
all: bin/hydra bin/fusetest bin/hydra_v1 bin/hydra_ref bin/mulbench bin/mulbench2 bin/precompbench bin/oocbench
bin/hp_mul.o: fftp/hp_mul.c fftp/hp_mul.h
	@mkdir -p bin; $(CC) -O3 -march=native -I$(FS) -I$(F)/include -Ifftp -c -o $@ $<
bin/hp_team.o: fftp/hp_team.c fftp/hp_team.h fftp/hp_mul.c fftp/hp_mul.h
	@mkdir -p bin; $(CC) -O3 -march=native -I$(FS) -I$(F)/include -Ifftp -c -o $@ $<
bin/pbp_fft.o: fftp/pbp_fft.c
	@mkdir -p bin; $(CC) -O3 -march=native -fopenmp -I$(FS) -I$(F)/include -Ifftp -c -o $@ $<
bin/pbp_ifft.o: fftp/pbp_ifft.c
	@mkdir -p bin; $(CC) -O3 -march=native -fopenmp -I$(FS) -I$(F)/include -Ifftp -c -o $@ $<
bin/hp_rfft.o: fftp/hp_rfft.c fftp/hp_rfft.h
	@mkdir -p bin; $(CC) $(CFLAGS) -c -o $@ fftp/hp_rfft.c
bin/kernels.o: fftp/kernels.c fftp/hp_team.c fftp/hp_team.h fftp/hp_pbp.c fftp/hp_pbp.h fftp/hp_mul.c fftp/hp_mul.h ooc/ooc.c ooc/ooc_pbp.c ooc/ooc.h fftp/resid.h cuda/gpu_ntt.h cuda/gpu_ntt_stub.c bin/.gpuflags
	@mkdir -p bin; $(CC) -O3 -march=native -fopenmp $(GPUDEF) -I$(FS) -I$(F)/include -Ifftp -Iooc -c -o $@ $<
CERT = ../research/breakthrough/cert
# the pipeline in its own object: the c = 16 leaf with the index recurrence and 13-bit tables (PIPEFLAGS= for the old leaf)
PIPEFLAGS ?= -DLL2_TB=13 -DPIPE_LEAFREC=1
# PIPEASM=1|2 (arm64): the generated assembly leaf (fftp/leaf16_asm*.S from the lane's gen_leafasm.py), 2 = interleaved
PIPEASM ?=
ifneq ($(PIPEASM),)
PIPEXF = -DPIPE_LEAFASM=$(PIPEASM)
PIPEASMOBJ = bin/leaf16_asm.o bin/leaf16_asm_i.o
endif
bin/leaf16_asm.o: fftp/leaf16_asm.S
	@mkdir -p bin; $(CC) -c -o $@ $<
bin/leaf16_asm_i.o: fftp/leaf16_asm_i.S
	@mkdir -p bin; $(CC) -c -o $@ $<
bin/pipe.o: fftp/pipe.c fftp/pipe.h fftp/pipe_ifma.h fftp/ll_kern2.h
	@mkdir -p bin; $(CC) $(CFLAGS) $(PIPEFLAGS) $(PIPEXF) -c -o $@ fftp/pipe.c
bin/hydra: hydra.c dlevel.c sums.c fftp/ll_kern2.h fftp/resid.h bin/pipe.o $(PIPEASMOBJ) fftp/pipe.h fftp/m3add.h bin/kernels.o bin/pbp_fft.o bin/pbp_ifft.o bin/hp_rfft.o $(CERT)/cert.c $(CERT)/cert.h cuda/gpu_ntt.h bin/.gpuflags $(GPUDEP)
	@mkdir -p bin; $(CC) $(CFLAGS) $(GPUDEF) -fopenmp -Iooc -I$(CERT) -o $@ hydra.c bin/pipe.o $(PIPEASMOBJ) $(CERT)/cert.c bin/kernels.o bin/pbp_fft.o bin/pbp_ifft.o bin/hp_rfft.o $(GPULIB) $(LDFLAGS) -lmpfr -lm
bin/hydra_v1: hydra_v1.c
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)
bin/hydra_ref: ref/hydra_ref.c
	@mkdir -p bin; $(CC) -O2 -march=native -o $@ $< -lgmp
bin/mulbench: bench/mulbench.c
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)
bin/mulbench2: bench/mulbench2.c
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)
bin/precompbench: bench/precompbench.c bin/hp_mul.o
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ bench/precompbench.c bin/hp_mul.o $(LDFLAGS)
bin/oocbench: ooc/oocbench.c ooc/ooc.c ooc/ooc_pbp.c ooc/ooc.h fftp/hp_mul.c fftp/hp_pbp.c bin/pbp_fft.o bin/pbp_ifft.o
	@mkdir -p bin; $(CC) -O3 -march=native -fopenmp -I$(FS) -I$(F)/include -Ifftp -Iooc -o $@ ooc/oocbench.c ooc/ooc.c bin/pbp_fft.o bin/pbp_ifft.o $(LDFLAGS) -lm
bin/fusetest: bench/fusetest.c bin/kernels.o bin/pbp_fft.o bin/pbp_ifft.o $(GPUDEP)
	@mkdir -p bin; $(CC) $(CFLAGS) -fopenmp -Iooc -o $@ bench/fusetest.c bin/kernels.o bin/pbp_fft.o bin/pbp_ifft.o $(GPULIB) $(LDFLAGS) -lmpfr -lm
