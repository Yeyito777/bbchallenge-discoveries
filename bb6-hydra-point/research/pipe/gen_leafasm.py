#!/usr/bin/env python3
# Generates the c = 16 leaf (H^1024 of 16 limbs) as aarch64 assembly with explicit registers (lane PIPE):
# 26 passes of 39 steps and one of 10, the number in a stack buffer, every offset, mask and length a constant (worst
# case, no normalization), the leaf rounds by the lead's index recurrence (s' = u' + LOW[s] on the chain; HIT, MADD,
# hi, u off it), the next pass's rounds computed before this pass's limb multiply.
#   void leaf16_asm(uint64_t *O, const uint64_t *X, const uint16_t *LOW, const uint32_t *HIT, const uint32_t *T10)
#   O[0..26) = H^1024(X[0..16)); LOW[s] = H^13(s mod 2^13) mod 2^13 for s < 2^14, HIT[i] = H^13(i), T10[i] = H^10(i).
# usage: gen_leafasm.py [interleave] > leaf16_asm.S   (interleave: spread the next pass's rounds through the multiply)
import sys

INTER = len(sys.argv) > 1 and sys.argv[1] == "interleave"
TB, KP, M = 13, 39, 8191
RC = 3 ** TB
FN = "leaf16_asm_i" if INTER else "leaf16_asm"
out = []
def e(s): out.append("\t" + s)
def movc(reg, v):                                   # load a 64-bit constant
    e(f"movz {reg}, #{v & 0xffff}")
    for sh in (16, 32, 48):
        if (v >> sh) & 0xffff: e(f"movk {reg}, #{(v >> sh) & 0xffff}, lsl #{sh}")

passes = [KP] * 26 + [10]
FRAME = 96 + 48 * 8                                 # saved x19-x30, then the buffer
BUF = 96                                            # buffer offset from sp
def slot(i): return BUF + 8 * i

out.append(f"\t.text\n\t.p2align 6\n\t.global {FN}\n\t.type {FN}, %function\n{FN}:")
e(f"sub sp, sp, #{FRAME}")
for i, (a, b) in enumerate([(19, 20), (21, 22), (23, 24), (25, 26), (27, 28), (29, 30)]):
    e(f"stp x{a}, x{b}, [sp, #{16 * i}]")
# x0 O, x1 X, x2 LOW, x3 HIT, x4 T10, x5 RC, x6 C (3^39, then 3^10)
movc("x5", RC)
movc("x6", 3 ** KP)
for i in range(0, 16, 2):
    e(f"ldp x15, x16, [x1, #{8 * i}]")
    e(f"stp x15, x16, [sp, #{slot(i)}]")
# the chain state for pass 0: w = X0 mod 2^39, s = w mod 2^13, hi = w >> 13, u = (hi RC) mod 2^13
e("ldr x15, [x1]")
e(f"ubfx x9, x15, #0, #{TB}")
e(f"ubfx x10, x15, #{TB}, #{KP - TB}")
e("mul x17, x10, x5")
e(f"and x11, x17, #{M}")

def rounds(k):
    """this pass's rounds from (s, hi, u): h in x13, ls in x12 (instruction list)"""
    r = []
    if k == KP:
        for _ in range(KP // TB - 1):
            r += ["ldrh w15, [x2, x9, lsl #1]", f"and x16, x9, #{M}", "ldr w16, [x3, x16, lsl #2]", "add x9, x11, x15",
                  "madd x16, x10, x5, x16", f"lsr x10, x16, #{TB}", "mul x17, x10, x5", f"and x11, x17, #{M}"]
        r += [f"and x16, x9, #{M}", "ldr w16, [x3, x16, lsl #2]", "ldrh w12, [x2, x9, lsl #1]", "madd x13, x10, x5, x16"]
    else:                                           # the short last pass: one table round, hi = 0
        r += [f"and x16, x9, #{(1 << k) - 1}", "ldr w13, [x4, x16, lsl #2]"]
    return r

for ins in rounds(KP): e(ins)

off, b, n = 0, 0, 16
for p, k in enumerate(passes):
    C = 3 ** k
    if k != KP: movc("x6", C)
    o2 = off + k
    if o2 >= 64: b += 1; n -= 1; o2 -= 64
    last = p == len(passes) - 1
    k2 = 0 if last else passes[p + 1]
    out.append(f"\t// pass {p}: k {k}, offset {off} -> {o2}, q = buf + {b}, n {n}")
    # P0 = r0 C, P1 = l1 C
    e(f"ldr x19, [sp, #{slot(b)}]")
    e(f"ldr x21, [sp, #{slot(b + 1)}]")
    if o2: e(f"and x19, x19, #{(~((1 << o2) - 1)) & (2**64 - 1)}")
    e("umulh x20, x19, x6"); e("mul x19, x19, x6")
    e("umulh x22, x21, x6"); e("mul x21, x21, x6")
    # y0, y1 and the multiply's carry-in from h (x13)
    if o2:
        e(f"adds x23, x19, x13, lsl #{o2}"); e("adcs x24, x21, x20"); e("adc x25, x22, xzr")
        e(f"adds x24, x24, x13, lsr #{64 - o2}"); e("adc x25, x25, xzr")
    else:
        e("adds x23, x19, x13"); e("adcs x24, x21, x20"); e("adc x25, x22, xzr")
    # the next pass's chain state and rounds
    nxt = []
    if k2:
        if o2: nxt += ["add x15, x20, x21", f"extr x14, x15, x19, #{o2}"]
        else: nxt += ["mov x14, x19"]
        nxt += ["add x15, x14, x11", f"and x15, x15, #{M}", "add x9, x15, x12"]      # s' = ((A + u) mod 2^13) + ls
        if k2 > TB:
            nxt += ["add x16, x14, x13", f"ubfx x10, x16, #{TB}, #{k2 - TB}", "mul x17, x10, x5", f"and x11, x17, #{M}"]
        nxt += rounds(k2)
    # store y0, y1; the multiply over q[2 .. m) with the carry in x25, its carry-out to q[m]
    mul = [f"stp x23, x24, [sp, #{slot(b)}]"]
    m = max(n, 2)
    i = 2
    while i + 4 <= m:
        mul += [f"ldp x26, x27, [sp, #{slot(b + i)}]", f"ldp x28, x29, [sp, #{slot(b + i + 2)}]",
                "umulh x30, x26, x6", "mul x26, x26, x6", "umulh x7, x27, x6", "mul x27, x27, x6",
                "umulh x8, x28, x6", "mul x28, x28, x6", "umulh x1, x29, x6", "mul x29, x29, x6",
                "adds x26, x26, x25", "adcs x27, x27, x30", "adcs x28, x28, x7", "adcs x29, x29, x8", "adc x25, x1, xzr",
                f"stp x26, x27, [sp, #{slot(b + i)}]", f"stp x28, x29, [sp, #{slot(b + i + 2)}]"]
        i += 4
    while i < m:
        mul += [f"ldr x26, [sp, #{slot(b + i)}]", "umulh x30, x26, x6", "mul x26, x26, x6",
                "adds x26, x26, x25", "adc x25, x30, xzr", f"str x26, [sp, #{slot(b + i)}]"]
        i += 1
    mul += [f"str x25, [sp, #{slot(b + m)}]"]
    if INTER and nxt:
        # the chain first (its first 6 instructions), then the rest of it spread through the multiply
        head, rest = nxt[:6], nxt[6:]
        for ins in head: e(ins)
        step = max(1, len(mul) // (len(rest) + 1))
        j = 0
        for idx, ins in enumerate(mul):
            e(ins)
            if (idx + 1) % step == 0 and j < len(rest): e(rest[j]); j += 1
        while j < len(rest): e(rest[j]); j += 1
    else:
        for ins in nxt: e(ins)
        for ins in mul: e(ins)
    n = m + 1
    off = o2
assert off == 0
# result: q[0 .. 26) to O (q[26], if any, is 0: the result is below 3^1024)
for i in range(0, 26, 2):
    e(f"ldp x15, x16, [sp, #{slot(b + i)}]")
    e(f"stp x15, x16, [x0, #{8 * i}]")
for i, (a, c) in enumerate([(19, 20), (21, 22), (23, 24), (25, 26), (27, 28), (29, 30)]):
    e(f"ldp x{a}, x{c}, [sp, #{16 * i}]")
e(f"add sp, sp, #{FRAME}")
e("ret")
out.append(f"\t.size {FN}, .-{FN}")
out.append('\t.section .note.GNU-stack,"",%progbits')
print("// generated by gen_leafasm.py" + (" interleave" if INTER else "") + "; do not edit")
print("\n".join(out))
