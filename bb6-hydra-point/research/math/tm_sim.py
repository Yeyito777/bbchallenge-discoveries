# Independent check of the A(m,n) rules of 1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF by raw simulation.
# A(m, n+9) = 0^inf 1^m (01)^n 0 A> 0^inf   (head in state A on the first cell of 0^inf)
import sys
TM = "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"
T = {}
for s, grp in enumerate(TM.split('_')):
    for r in (0, 1):
        t = grp[3*r:3*r+3]
        T[(s, r)] = None if t == '---' else (int(t[0]), 1 if t[1] == 'R' else -1, ord(t[2]) - 65)

def make(m, N):
    left = [1]*m + [0, 1]*(N-9) + [0]
    return left

def run(tape_left, max_steps, want_first=True):
    """tape_left: cells left of head; head in state A on a blank. Simulate until next A-config or halt."""
    W = len(tape_left) + 4*max_steps//1 if False else None
    tape = dict(enumerate(tape_left)); pos = len(tape_left); st = 0; steps = 0
    lo = 0; hi = pos
    while steps < max_steps:
        r = tape.get(pos, 0)
        tr = T[(st, r)]
        if tr is None: return ('halt', steps)
        w, d, ns = tr
        tape[pos] = w; pos += d; st = ns; steps += 1
        lo = min(lo, pos); hi = max(hi, pos)
        if st == 0 and steps > 0:   # any A-config, also if cells to the right were visited and cleared
            # all cells >= pos are 0 (pos is the rightmost visited, and hi tracks max)
            if all(tape.get(i, 0) == 0 for i in range(pos, hi+1)):
                cells = [tape.get(i, 0) for i in range(lo, pos)]
                # strip leading zeros
                k = 0
                while k < len(cells) and cells[k] == 0: k += 1
                s = cells[k:]
                m = 0
                while m < len(s) and s[m] == 1: m += 1
                rest = s[m:]
                if len(rest) >= 1 and rest[-1] == 0 and len(rest) % 2 == 1 and all(rest[2*i] == 0 and rest[2*i+1] == 1 for i in range(len(rest)//2)):
                    return ('A', m, len(rest)//2 + 9, steps)
    return ('timeout', steps)

def H(n): return 3*n//2
def rule(m, N):
    if m >= 4: return ('A', m-4, H(N))
    if m == 0: return ('halt',) if N % 2 == 0 else ('A', 3*(N-1)//2*1 - 23 if False else 6*((N-1)//2)-23, 10)
    if m == 1: return ('A', 6*(N//2)-23, 10) if N % 2 == 0 else ('halt',)
    if m == 2: return ('halt',)
    return ('A', 6*(N//2)-20, 10) if N % 2 == 0 else ('A', 6*(N//2)-18, 10)

bad = 0; checked = 0
for m in range(0, 22):
    for N in range(10, 70):
        exp = rule(m, N)
        if exp[0] == 'A' and exp[1] < 0: continue
        got = run(make(m, N), 10**6)
        g = got[:3] if got[0] == 'A' else got[:1]
        checked += 1
        if exp[0]=='A' and exp[1]==0: exp=('A',1,exp[2]-1)   # A(0,n) and A(1,n-1) are the same tape
        if g != exp:
            bad += 1; print("MISMATCH", m, N, "expected", exp, "got", got)
print("rules checked:", checked, "mismatches:", bad)

# blank tape start: state A on blank tape. Find the first A-config.
got = run([], 10**6)
print("from blank tape, first A-config:", got)
# follow the whole run of B-rounds through B(24) (round with counter 24) by raw simulation
cfg = got; tot = got[-1]; seq = [cfg[1:3]]
for i in range(400):
    r = run(make(cfg[1], cfg[2]), 10**8)
    if r[0] != 'A': print("ended:", r); break
    tot += r[-1]; cfg = r; seq.append(r[1:3])
    if r[1] > 301 or r[2] > 10**4: break
print("A-config sequence (m,n):", seq[:60], "... len", len(seq), "steps so far", tot)
