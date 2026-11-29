# Pipeline bottom (lane PIPE). The leaf is LOWLEVEL's bottom kernel from the engine (../engine/fftp/ll_kern2.h).
# make            bin/pipetest bin/pipetest_stress bin/pipebench bin/pipebench_stats
# make tsan       bin/pipetest_tsan (ThreadSanitizer; release/acquire on every sequence word)
CC ?= gcc
CFLAGS = -O3 -march=native -std=gnu11 -Wall -Wextra -Wno-unused-function -I../engine/fftp
LIBS = -lgmp -lpthread -lm
all: bin/pipetest bin/pipetest_stress bin/pipebench bin/pipebench_stats bin/pipebench_relst bin/pipetest_relst leafvar
# the leaf's multiply loop: 1 GMP mpn_mul_1, 2 an 8-limb arm64 loop (0, the default, is LOWLEVEL's ll2_mul1c)
leafvar: bin/pipebench_lm1 bin/pipebench_lm2 bin/pipetest_lm1 bin/pipetest_lm2
bin/pipebench_lm%: pipebench.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DPIPE_LEAFMUL=$* -o $@ pipebench.c pipe.c $(LIBS)
bin/pipetest_lm%: pipetest.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DPIPE_LEAFMUL=$* -o $@ pipetest.c pipe.c $(LIBS)
bin/pipetest: pipetest.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ pipetest.c pipe.c $(LIBS)
bin/pipetest_stress: pipetest.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DPIPE_STRESS -o $@ pipetest.c pipe.c $(LIBS)
bin/pipetest_tsan: pipetest.c pipe.c pipe.h
	@mkdir -p bin; $(CC) -O1 -g -fsanitize=thread -std=gnu11 -Wall -I../engine/fftp -DPIPE_TSAN -o $@ pipetest.c pipe.c $(LIBS)
leaf16_gen.h: gen_leaf16.py
	python3 gen_leaf16.py 13 39 4 8 > $@
leaf16_genr.h: gen_leaf16r.py
	python3 gen_leaf16r.py 13 39 1 2 4 8 > $@
bin/leafbench: leafbench.c ../engine/fftp/ll_kern2.h
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ leafbench.c $(LIBS)
bin/leafbench_t12: leafbench.c ../engine/fftp/ll_kern2.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DLL2_TB=12 -DKP=36 -o $@ leafbench.c $(LIBS)
bin/leafbench_t13: leafbench.c leaf16_gen.h leaf16_genr.h ../engine/fftp/ll_kern2.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DLL2_TB=13 -DKP=39 -o $@ leafbench.c $(LIBS)
# the generated aarch64 leaf (arm64 only): pipebench_asm / pipetest_asm (sequential), _asmi (interleaved)
leaf16_asm.S: gen_leafasm.py
	python3 gen_leafasm.py > $@
leaf16_asm_i.S: gen_leafasm.py
	python3 gen_leafasm.py interleave > $@
ASMF = -DLL2_TB=13 -DPIPE_LEAFREC=1
bin/pipebench_asm: pipebench.c pipe.c pipe.h leaf16_asm.S leaf16_asm_i.S
	@mkdir -p bin; $(CC) $(CFLAGS) $(ASMF) -DPIPE_LEAFASM=1 -DPIPE_STATS -o $@ pipebench.c pipe.c leaf16_asm.S leaf16_asm_i.S $(LIBS)
bin/pipebench_asmi: pipebench.c pipe.c pipe.h leaf16_asm.S leaf16_asm_i.S
	@mkdir -p bin; $(CC) $(CFLAGS) $(ASMF) -DPIPE_LEAFASM=2 -DPIPE_STATS -o $@ pipebench.c pipe.c leaf16_asm.S leaf16_asm_i.S $(LIBS)
bin/pipetest_asm: pipetest.c pipe.c pipe.h leaf16_asm.S leaf16_asm_i.S
	@mkdir -p bin; $(CC) $(CFLAGS) $(ASMF) -DPIPE_LEAFASM=1 -o $@ pipetest.c pipe.c leaf16_asm.S leaf16_asm_i.S $(LIBS)
bin/pipetest_asmi: pipetest.c pipe.c pipe.h leaf16_asm.S leaf16_asm_i.S
	@mkdir -p bin; $(CC) $(CFLAGS) $(ASMF) -DPIPE_LEAFASM=2 -o $@ pipetest.c pipe.c leaf16_asm.S leaf16_asm_i.S $(LIBS)
bin/leafasm_test: leafasm_test.c leaf16_asm.S leaf16_asm_i.S
	@mkdir -p bin; $(CC) -O2 -march=native -DLL2_TB=13 -I../engine/fftp -o $@ leafasm_test.c leaf16_asm.S leaf16_asm_i.S
# the c = 16 leaf with the index recurrence (13-bit tables): pipebench_rec, pipetest_rec
bin/pipebench_rec: pipebench.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DLL2_TB=13 -DPIPE_LEAFREC=1 -DPIPE_STATS -o $@ pipebench.c pipe.c $(LIBS)
bin/pipetest_rec: pipetest.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DLL2_TB=13 -DPIPE_LEAFREC=1 -o $@ pipetest.c pipe.c $(LIBS)
bin/pipebench: pipebench.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -o $@ pipebench.c pipe.c $(LIBS)
bin/pipebench_stats: pipebench.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DPIPE_STATS -o $@ pipebench.c pipe.c $(LIBS)
bin/pipebench_relst: pipebench.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DPIPE_RELST -o $@ pipebench.c pipe.c $(LIBS)
bin/pipetest_relst: pipetest.c pipe.c pipe.h
	@mkdir -p bin; $(CC) $(CFLAGS) -DPIPE_RELST -o $@ pipetest.c pipe.c $(LIBS)
# product latency vs team size and CRT profile, against the engine branch's private FLINT copy (needs its deps/)
E = ../engine-pipe
bin/prodbench: prodbench.c $(E)/fftp/hp_team.c $(E)/fftp/hp_mul.c $(E)/fftp/hp_mul.h
	@mkdir -p bin; $(CC) -O3 -march=native -I$(E)/deps/src/flint-3.4.0/src -I$(E)/deps/flint/include -I$(E)/fftp -o $@ prodbench.c $(E)/fftp/hp_team.c -L$(E)/deps/flint/lib -Wl,-rpath,$(abspath $(E)/deps/flint/lib) -lflint -lgmp -lpthread -lm
bin/teambench: teambench.c $(E)/fftp/hp_team.c $(E)/fftp/hp_mul.c $(E)/fftp/hp_mul.h
	@mkdir -p bin; $(CC) -O3 -march=native -I$(E)/deps/src/flint-3.4.0/src -I$(E)/deps/flint/include -I$(E)/fftp -o $@ teambench.c $(E)/fftp/hp_team.c -L$(E)/deps/flint/lib -Wl,-rpath,$(abspath $(E)/deps/flint/lib) -lflint -lgmp -lpthread -lm
bin/crttest: crttest.c $(E)/fftp/hp_team.c $(E)/fftp/hp_mul.c $(E)/fftp/hp_mul.h
	@mkdir -p bin; $(CC) -O3 -march=native -I$(E)/deps/src/flint-3.4.0/src -I$(E)/deps/flint/include -I$(E)/fftp -o $@ crttest.c $(E)/fftp/hp_team.c -L$(E)/deps/flint/lib -Wl,-rpath,$(abspath $(E)/deps/flint/lib) -lflint -lgmp -lpthread -lm
tsan: bin/pipetest_tsan
clean:
	rm -rf bin
