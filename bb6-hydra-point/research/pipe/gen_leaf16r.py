#!/usr/bin/env python3
# Generator v2 of the straight-line c = 16 leaf (H^1024 of 16 limbs), lane PIPE:
#  - rounds of J passes as in gen_leaf16.py: the window r = bits [off, off + L) of R in scalars, the bulk R_hi 3^L once
#    per round, R' = R_hi 3^L + (H^L(r) << o2); every offset and length a compile-time constant (worst case);
#  - the bulk as independent rows R_hi x (one limb of 3^L), each a mul_1 chain, added in sequence (no single column
#    accumulator chain);
#  - the leaf rounds by the lead's index recurrence: s' = u' + Tlo[s] on the chain (one load, one add per TB steps);
#    Thi, the MADD, hi and the next u off it. The next pass's input is (A + h) mod 2^k with A = (r 3^k) >> off from the
#    pass's own r (and, at a round's end, plus the bulk's bits [o2, o2 + k)), known before h.
# usage: gen_leaf16r.py TB KP J [J ...] > leaf16_genr.h
import math, sys

TB, KP = int(sys.argv[1]), int(sys.argv[2])
JS = [int(a) for a in sys.argv[3:]]
STEPS, LOG3, MASK64 = 64 * 16, math.log2(3), 2**64 - 1
assert KP % TB == 0 and KP <= 40
M = 2**TB - 1
CB = 3**TB

def limbs(v, n): return [(v >> (64 * i)) & MASK64 for i in range(n)]
def bits_after(vb, k): return vb - k + math.ceil(k * LOG3) + 1

def gen(J):
    passes = [KP] * (STEPS // KP) + ([STEPS % KP] if STEPS % KP else [])
    last_k = passes[-1]
    assert last_k == KP or last_k <= TB, "the last pass must be one table round"
    rounds = [passes[i:i + J] for i in range(0, len(passes), J)]
    out = []
    emit = out.append
    emit(f"// v2: rounds of {J} passes of {KP} steps, {TB}-bit index recurrence; {len(rounds)} rounds")
    emit(f"static void leaf16_genr_j{J}(limb *O, const limb *X) {{")
    cnt = [0]
    def fresh(p):
        cnt[0] += 1; return f"{p}{cnt[0]}"
    def get(d, i): return d.get(i, "0")
    off, B, n = 0, 1024, 16
    cur = {}
    for i in range(n):
        v = fresh("x"); emit(f"  limb {v} = X[{i}];"); cur[i] = v
    # chain state for the first pass: w = bits [0, k) of x
    k0 = passes[0]
    emit(f"  uint64_t w0 = {cur[0]} & {2**k0 - 1}ull;")
    emit(f"  uint64_t s = w0 & {M}u, hi = w0 >> {TB}, u = (hi * {CB}ull) & {M}u, ls = 0;")
    for ri, ks in enumerate(rounds):
        L = sum(ks)
        a, o2 = (off + L) >> 6, (off + L) & 63
        pl = math.ceil(L * LOG3 / 64)
        PL = limbs(3 ** L, pl)
        emit(f"  // round {ri}: passes {ks}, L {L}, off {off} -> {o2}, R_hi from limb {a}, 3^{L}: {pl} limbs")
        W = {}
        wn = a + 1 if o2 else a
        for i in range(wn):
            v = fresh("w")
            emit(f"  limb {v} = {get(cur, i)} & {2**o2 - 1}ull;" if (i == a and o2) else f"  limb {v} = {get(cur, i)};")
            W[i] = v
        nh = n - a
        RH = []
        for i in range(nh):
            v = fresh("z")
            emit(f"  limb {v} = {get(cur, a)} & {(~(2**o2 - 1)) & MASK64}ull;" if (i == 0 and o2) else f"  limb {v} = {get(cur, a + i)};")
            RH.append(v)
        # bulk rows: row j = R_hi x PL[j] (nh + 1 limbs), then acc += row j << 64 j
        ncol = nh + pl
        rows_code = []
        rowv = []
        for j in range(pl):
            st, rv = [], []
            cy = fresh("e")
            st.append(f"limb {cy} = 0;")
            for i in range(nh):
                t = fresh("f")
                st.append(f"u128 {t} = (u128){RH[i]} * {PL[j]}ull + {cy}; {cy} = (limb)({t} >> 64);")
                rv.append(f"(limb){t}")
            rv.append(cy)
            rows_code.append(st); rowv.append(rv)
        acc = {}
        add_code = []
        for j in range(pl):
            st = []
            if j == 0:
                for i, v in enumerate(rowv[0]):
                    nv = fresh("g"); st.append(f"limb {nv} = {v};"); acc[i] = nv
            else:
                c = fresh("c"); st.append(f"limb {c} = 0;")
                for i in range(j, ncol):
                    rvj = rowv[j][i - j] if i - j < len(rowv[j]) else "0"
                    t, nv = fresh("d"), fresh("g")
                    st.append(f"u128 {t} = (u128){get(acc, i)} + {rvj} + {c}; limb {nv} = (limb){t}; {c} = (limb)({t} >> 64);")
                    acc[i] = nv
            add_code.append(st)
        bulk = []                                  # statement groups, emitted between the passes
        for j in range(pl): bulk.append(rows_code[j])
        for j in range(pl): bulk.append(add_code[j])
        per = math.ceil(len(bulk) / len(ks))
        bi = 0
        offw, b, vb, top = off, 0, L, wn
        for pi, k in enumerate(ks):
            C = 3 ** k
            ow = offw + k
            if ow >= 64: b += 1; ow -= 64
            vb2 = bits_after(vb, k)
            need = b + math.ceil((ow + vb2) / 64) + 1
            r0, l1 = fresh("r"), get(W, b + 1)
            emit(f"  limb {r0} = {get(W, b)} & {(~(2**ow - 1)) & MASK64}ull;" if ow else f"  limb {r0} = {get(W, b)};")
            P0, P1 = fresh("P"), fresh("P")
            emit(f"  u128 {P0} = (u128){r0} * {C}ull, {P1} = (u128){l1} * {C}ull;")
            # the chain: this pass's rounds give h (off-chain, full) and the last s, u
            if k == KP:
                nr = KP // TB
                for rr in range(nr):
                    if rr < nr - 1:
                        emit(f"  {{ uint64_t s_ = u + LOW[s]; uint64_t t_ = hi * {CB}ull + (uint64_t)HIT[s & {M}u]; hi = t_ >> {TB}; u = (hi * {CB}ull) & {M}u; s = s_; }}")
                    else:
                        hv = fresh("h")
                        emit(f"  uint64_t {hv} = hi * {CB}ull + (uint64_t)HIT[s & {M}u];       // H^{k}(w), off the chain")
                        emit(f"  ls = LOW[s];                                                      // its low {TB} bits minus u")
            else:                                  # the last short pass: one round of k bits, hi = 0
                hv = fresh("h")
                emit(f"  uint64_t {hv} = (uint64_t)LL2_T[{k}][s & {2**k - 1}u];")
                emit(f"  ls = 0;")
            # window update: y = P + (h << ow), the window's mul_1, and A for the next pass
            t0, t1 = fresh("t"), fresh("t")
            if ow:
                emit(f"  u128 {t0} = {P0} + (limb)({hv} << {ow}); u128 {t1} = {P1} + (limb)({t0} >> 64) + (limb)({hv} >> {64 - ow});")
                Aexp = f"(uint64_t)((((u128)((limb)({P0} >> 64) + (limb){P1})) << 64 | (limb){P0}) >> {ow})"
            else:
                emit(f"  u128 {t0} = {P0} + {hv}; u128 {t1} = {P1} + (limb)({t0} >> 64);")
                Aexp = f"(uint64_t)(limb){P0}"
            y0, y1 = fresh("y"), fresh("y")
            emit(f"  limb {y0} = (limb){t0}, {y1} = (limb){t1};")
            lastpass = pi == len(ks) - 1
            if not lastpass:
                kn = ks[pi + 1]
                A = fresh("A")
                emit(f"  uint64_t {A} = {Aexp};")
                emit_next(emit, A, hv, kn, k)
            W[b], W[b + 1] = y0, y1
            cy = fresh("k")
            emit(f"  limb {cy} = (limb)({t1} >> 64);")
            topm = max(top, b + 2)
            for i in range(b + 2, topm):
                v = fresh("m")
                emit(f"  u128 {v} = (u128){get(W, i)} * {C}ull + {cy}; {cy} = (limb)({v} >> 64);")
                W[i] = f"(limb){v}"
            W[topm] = cy
            top = min(topm + 1, need)
            for i in list(W):
                if i >= top: del W[i]
            offw, vb = ow, vb2
            if lastpass:
                Alast, hlast, Aexp_last = fresh("A"), hv, Aexp
                emit(f"  uint64_t {Alast} = {Aexp};")
            for _ in range(per):
                if bi < len(bulk):
                    for st in bulk[bi]: emit("  " + st)
                    bi += 1
        while bi < len(bulk):
            for st in bulk[bi]: emit("  " + st)
            bi += 1
        assert b == a and offw == o2
        B2 = bits_after(B, L)
        n2 = min(ncol, math.ceil((o2 + B2) / 64) + 1)
        nxt = {}
        if ri + 1 < len(rounds):
            # the next pass's A: the bulk's bits [o2, o2 + k) plus the last pass's own A
            kn = rounds[ri + 1][0]
            Ab = fresh("A")
            if o2: emit(f"  uint64_t {Ab} = (uint64_t)((((u128){get(acc, 1)}) << 64 | {get(acc, 0)}) >> {o2}) + {Alast};")
            else: emit(f"  uint64_t {Ab} = {get(acc, 0)} + {Alast};")
            emit_next(emit, Ab, hlast, kn, ks[-1])
        q = fresh("q")
        emit(f"  limb {q} = 0;")
        for i in range(n2):
            hw = get(W, a + i)
            if i == 0 and o2 and hw != "0": hw = f"({hw} & {(~(2**o2 - 1)) & MASK64}ull)"
            v = fresh("R")
            emit(f"  u128 {v}_ = (u128){get(acc, i)} + {hw} + {q}; limb {v} = (limb){v}_; {q} = (limb)({v}_ >> 64);")
            nxt[i] = v
        cur, off, B, n = nxt, o2, B2, n2
    assert off == 0
    emit("  (void)ls; (void)hi; (void)u; (void)s;")
    for i in range(26): emit(f"  O[{i}] = {get(cur, i)};")
    emit("}")
    return "\n".join(out)

def emit_next(emit, A, hv, kn, k):
    # next pass input w' = (A + h) mod 2^kn; chain: s' = ((A + u3) & M) + Tlo[s2]  (= w' mod 2^TB, unmasked)
    if k == KP:
        emit(f"  s = ((({A}) + u) & {M}u) + ls;")
    else:
        emit(f"  s = ({A} + {hv}) & {M}u;")
    emit(f"  {{ uint64_t w_ = ({A} + {hv}) & {2**kn - 1}ull; hi = w_ >> {TB}; u = (hi * {CB}ull) & {M}u; }}")

print("// generated by gen_leaf16r.py %d %d %s; do not edit" % (TB, KP, " ".join(map(str, JS))))
print("typedef unsigned __int128 u128;")
print(f"static uint16_t LOW[{2 << TB}];   // H^{TB}(s mod 2^{TB}) mod 2^{TB}, s < 2^{TB + 1}")
print(f"static uint32_t HIT[{1 << TB}];   // H^{TB}(i)")
print(f"static void leaf16_genr_init(void) {{ for (uint32_t i = 0; i < {1 << TB}u; i++) {{ uint64_t t = i; for (int j = 0; j < {TB}; j++) t += t >> 1; HIT[i] = (uint32_t)t; }}"
      f" for (uint32_t s = 0; s < {2 << TB}u; s++) LOW[s] = (uint16_t)(HIT[s & {M}u] & {M}u); }}")
for J in JS: print(gen(J))
