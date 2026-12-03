# Generates the detmath atan constants exactly: hi = RN(v), lo = RN(v - hi).
from decimal import Decimal, getcontext
from fractions import Fraction

getcontext().prec = 120


def atan_dec(x):
    x = Decimal(x)
    halvings = 0
    while abs(x) > Decimal("0.05"):
        x = x / (1 + (1 + x * x).sqrt())
        halvings += 1
    s = Decimal(0)
    term = x
    x2 = x * x
    n = 0
    while True:
        add = term / (2 * n + 1)
        if abs(add) < Decimal(10) ** -115:
            break
        s += add if n % 2 == 0 else -add
        term *= x2
        n += 1
    return s * (2 ** halvings)


def hilo(v):
    f = Fraction(v)
    hi = float(f)
    lo = float(f - Fraction(hi))
    return hi, lo


pi = 4 * atan_dec(1)
pi_machin = 16 * atan_dec(Fraction(1, 5).numerator / Decimal(5)) - 4 * atan_dec(Decimal(1) / Decimal(239))
assert abs(pi - pi_machin) < Decimal(10) ** -110, (pi, pi_machin)
for name, v in (("pi", pi), ("pi/2", pi / 2), ("pi/4", pi / 4), ("3pi/4", 3 * pi / 4)):
    hi, lo = hilo(v)
    print(f"{name}: hi {hi.hex()} lo {lo.hex()}")
print("atan(k/16), k = 0..16")
his, los = [], []
for k in range(17):
    hi, lo = hilo(atan_dec(Decimal(k) / 16))
    his.append(hi.hex())
    los.append(lo.hex())
print("hi:", ", ".join(his))
print("lo:", ", ".join(los))
# Taylor coefficients 1/(2j+1) we need: through j = 15 (also used by kInvOdd up to 13)
for j in range(18):
    print(j, float(Fraction(1, 2 * j + 1)).hex())
