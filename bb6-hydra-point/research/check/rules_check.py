# Check the round structure and the coin-flip condition of 1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF
# from Racheline's A-rules (wiki page of the machine; rules formalized in Lean by rwst).
def H(n): return 3*n//2
def run_A(m, n):
    while True:
        if m>=4: m-=4; n=H(n); continue
        if m==0: return ('halt',None) if n%2==0 else ('B',3*n-26)
        if m==1: return ('B',3*n-23) if n%2==0 else ('halt',None)
        if m==2: return ('halt',None)
        return ('B',3*n-20) if n%2==0 else ('B',3*n-21)
b=1
for rnd in range(1,5):
    r=run_A(b,10); print("round",rnd,"counter",b,"->",r); b=r[1]
print("round 5 counter:", b, " (b+1)%4 =", (b+1)%4, " m =", (b+1)//4)
ok=True
for m in range(1,300):
    x=10
    for _ in range(m): x=H(x)
    r=run_A(4*m-1,10); nxt=2*x-20
    ok &= (r==('B',nxt)) and ((x%2==1)==(nxt%4==2))
print("B(4m-1) -> B(2*H^m(10)-20), and H^m(10) odd <=> next counter = 2 mod 4 (halt class):", ok)
x=10
for _ in range(75): x=H(x)
print("H^75(10) =", x)
