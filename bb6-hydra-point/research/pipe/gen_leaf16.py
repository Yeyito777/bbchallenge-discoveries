#!/usr/bin/env python3
# Generates the straight-line c = 16 leaf (H^1024 of 16 limbs) in rounds of J passes (lead's design, lane PIPE):
#   x = R >> off. A round of passes k_1..k_J (L steps) splits x = 2^L s + r with r = bits [off, off + L) of R:
#   - the J passes run on r alone, a few limbs held in scalars (the chain), with every offset, shift and mask constant;
#   - the bulk s 3^L is one product of R's limbs from bit off + L up (low bits masked) by the constant 3^L, which does
#     not depend on the chain; its columns are emitted between the passes so both sit in the out-of-order window;
#   - R' = R_hi 3^L + (H^L(r) << o2): the new number at bit offset o2 = (off + L) mod 64.
#   exact by H^L(2^L s + r) = 3^L s + H^L(r). Lengths come from the worst case (no normalization, no branches).
# usage: gen_leaf16.py TB KP J [J ...] > leaf16_gen.h     (table bits, steps per pass = a multiple of TB, passes/round)
import math, sys

TB, KP = int(sys.argv[1]), int(sys.argv[2])
JS = [int(a) for a in sys.argv[3:]]
STEPS, LOG3 = 64 * 16, math.log2(3)
assert KP % TB == 0 and KP <= 40

def limbs(v, n): return [(v >> (64 * i)) & (2**64 - 1) for i in range(n)]
def bits_after(vb, k): return vb - k + math.ceil(k * LOG3) + 1        # value bound after k steps (+1 margin)

def leaf_expr(src, k):
    # H^k(t), t < 2^k, as rounds of TB bits (the last round may be shorter); returns a list of C statements
    out, i, v = [], 0, src
    while i < k:
        b = min(TB, k - i)
        out.append(f"{v} = ({v} >> {b}) * {3**b}ull + (uint64_t)LL2_T[{b}][{v} & {2**b - 1}u];")
        i += b
    return out

def gen(J):
    passes = [KP] * (STEPS // KP) + ([STEPS % KP] if STEPS % KP else [])
    rounds = [passes[i:i + J] for i in range(0, len(passes), J)]
    L_lines = []
    emit = L_lines.append
    emit(f"// rounds of {J} passes of {KP} steps (table {TB} bits): {len(rounds)} rounds, passes {passes.count(KP)} x {KP}" +
         (f" + {STEPS % KP}" if STEPS % KP else ""))
    emit(f"static void leaf16_gen_j{J}(limb *O, const limb *X) {{")
    off, B, n = 0, 1024, 16                       # R's bit offset, value bound (bits), limbs in use
    emit(f"  limb R0[{n + 2}];")
    for i in range(n): emit(f"  limb R0_{i} = X[{i}];")
    # R limbs are scalars named Rr_i (round r); missing ones are 0
    cur = {i: f"R0_{i}" for i in range(n)}
    tmp = [0]
    def fresh(p):
        tmp[0] += 1; return f"{p}{tmp[0]}"
    def get(d, i): return d.get(i, "0")
    # first h: H^k(bits [0, k) of x)
    k0 = rounds[0][0]
    emit(f"  uint64_t h = {get(cur, 0)} & {2**k0 - 1}ull;")
    for s in leaf_expr("h", k0): emit("  " + s)
    for ri, ks in enumerate(rounds):
        L = sum(ks)
        a, o2 = (off + L) >> 6, (off + L) & 63
        p3 = 3 ** L; pl = math.ceil(L * LOG3 / 64)
        PL = limbs(p3, pl)
        emit(f"  // round {ri}: {len(ks)} passes, L = {L}, off {off} -> {o2}, R_hi from limb {a}, 3^{L} has {pl} limbs")
        # the window W = R[0 .. a] (bits [off, off+L)); limb a masked to bits below o2
        W = {}
        wn = a + 1 if o2 else a
        for i in range(wn):
            v = fresh("w")
            if i == a and o2: emit(f"  limb {v} = {get(cur, i)} & {2**o2 - 1}ull;")
            else: emit(f"  limb {v} = {get(cur, i)};")
            W[i] = v
        # R_hi, masked below o2
        nh = n - a
        RH = []
        for i in range(nh):
            v = fresh("s")
            if i == 0 and o2: emit(f"  limb {v} = {get(cur, a)} & {(~(2**o2 - 1)) & (2**64 - 1)}ull;")
            else: emit(f"  limb {v} = {get(cur, a + i)};")
            RH.append(v)
        # the product columns, to be interleaved with the passes
        ncol = nh + pl
        cols = []                                  # list of statement lists, one per column
        c0, c1, c2 = fresh("a"), fresh("b"), fresh("c")
        emit(f"  limb {c0} = 0, {c1} = 0, {c2} = 0;")
        P = [fresh("p") for _ in range(ncol)]
        for col in range(ncol):
            st = []
            for i in range(nh):
                j = col - i
                if 0 <= j < pl and PL[j]:
                    st.append(f"MAC3({c0}, {c1}, {c2}, {RH[i]}, {PL[j]}ull);")
            st.append(f"limb {P[col]} = {c0}; {c0} = {c1}; {c1} = {c2}; {c2} = 0;")
            cols.append(st)
        # the passes on W, each followed by a share of the columns
        per = math.ceil(ncol / len(ks))
        ci = 0
        offw, b, vb = off, 0, L                   # window: bit offset, base limb, value bound
        top = wn                                  # W limbs in use (exclusive)
        for pi, k in enumerate(ks):
            C = 3 ** k
            ow = offw + k
            if ow >= 64: b += 1; ow -= 64
            vb2 = bits_after(vb, k)
            need = b + math.ceil((ow + vb2) / 64) + 1
            lo, hi1 = get(W, b), get(W, b + 1)
            r0 = fresh("r")
            if ow: emit(f"  limb {r0} = {lo} & {(~(2**ow - 1)) & (2**64 - 1)}ull;")
            else: emit(f"  limb {r0} = {lo};")
            t0, t1 = fresh("t"), fresh("t")
            if ow:
                emit(f"  u128 {t0} = (u128){r0} * {C}ull + (limb)(h << {ow});")
                emit(f"  u128 {t1} = (u128){hi1} * {C}ull + (limb)({t0} >> 64) + (limb)(h >> {64 - ow});")
            else:
                emit(f"  u128 {t0} = (u128){r0} * {C}ull + h;")
                emit(f"  u128 {t1} = (u128){hi1} * {C}ull + (limb)({t0} >> 64);")
            y0, y1 = fresh("y"), fresh("y")
            emit(f"  limb {y0} = (limb){t0}, {y1} = (limb){t1};")
            last = pi == len(ks) - 1
            if not last:
                kn = ks[pi + 1]
                emit(f"  h = (uint64_t)(((u128){y1} << 64 | {y0}) >> {ow}) & {2**kn - 1}ull;" if ow else f"  h = {y0} & {2**kn - 1}ull;")
                for s in leaf_expr("h", kn): emit("  " + s)
            W[b], W[b + 1] = y0, y1
            cy = fresh("k")
            emit(f"  limb {cy} = (limb)({t1} >> 64);")
            topm = max(top, b + 2)                 # as ll2_A's m = max(n, 2): the carry lands above y1
            for i in range(b + 2, topm):
                v = fresh("m")
                emit(f"  u128 {v} = (u128){get(W, i)} * {C}ull + {cy}; {cy} = (limb)({v} >> 64);")
                W[i] = f"(limb){v}"
            W[topm] = cy
            top = min(topm + 1, need)
            for i in list(W):
                if i >= top: del W[i]
            offw, vb = ow, vb2
            # a share of the product columns
            for _ in range(per):
                if ci < ncol:
                    for s in cols[ci]: emit("  " + s)
                    ci += 1
        while ci < ncol:
            for s in cols[ci]: emit("  " + s)
            ci += 1
        assert b == a and offw == o2, (b, a, offw, o2)
        # merge: R' = P + (W[a ..] masked below o2)
        B2 = bits_after(B, L)
        n2 = min(ncol, math.ceil((o2 + B2) / 64) + 1)
        nxt = {}
        cy = fresh("q")
        emit(f"  limb {cy} = 0;")
        for i in range(n2):
            hw = get(W, a + i)
            if i == 0 and o2 and hw != "0": hw = f"({hw} & {(~(2**o2 - 1)) & (2**64 - 1)}ull)"
            v = fresh("R")
            emit(f"  u128 {v}_ = (u128){P[i]} + {hw} + {cy}; limb {v} = (limb){v}_; {cy} = (limb)({v}_ >> 64);")
            nxt[i] = v
        cur, off, B, n = nxt, o2, B2, n2
        emit("#ifdef GENDBG")
        emit(f'  printf("round {ri} off {off}:"); ' + " ".join(f'printf(" %016llx", (unsigned long long){get(cur, i)});' for i in range(n)) + ' printf("\\n");')
        emit("#endif")
        if ri + 1 < len(rounds):
            kn = rounds[ri + 1][0]
            emit(f"  h = (uint64_t)(((u128){get(cur, 1)} << 64 | {get(cur, 0)}) >> {off}) & {2**kn - 1}ull;" if off else f"  h = {get(cur, 0)} & {2**kn - 1}ull;")
            for s in leaf_expr("h", kn): emit("  " + s)
    assert off == 0
    emit("  (void)R0;")
    for i in range(26): emit(f"  O[{i}] = {get(cur, i)};")
    emit("}")
    return "\n".join(L_lines)

print("// generated by gen_leaf16.py %d %d %s; do not edit" % (TB, KP, " ".join(map(str, JS))))
print("#define MAC3(c0, c1, c2, x, y) do { u128 t_ = (u128)(x) * (y); u128 s_ = ((u128)(c1) << 64 | (c0)) + t_; (c2) += s_ < t_; (c0) = (limb)s_; (c1) = (limb)(s_ >> 64); } while (0)")
print("typedef unsigned __int128 u128;")
for J in JS: print(gen(J))
