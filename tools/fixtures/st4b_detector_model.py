"""Reference model of the ST4b detector/gain, reconstructed from the disassembly (float64)."""
import numpy as np, math

# per band: (env1 release s, env2 release s); order low, low-mid, mid, high
BAND_T = [(0.024, 0.034), (0.019, 0.029), (0.019, 0.029), (0.024, 0.035)]

def coef(T, fs): return 1.0 - math.exp(-1.0 / (T * fs))

class Detector:
    def __init__(self, fs, band):
        self.fs = fs
        g = math.tan(math.pi * 1000.0 / fs); k = 18.1
        a1 = 1.0 / (1.0 + k * g * g)          # sic: no k*g term (as in binary)
        self.a1, self.a2, self.a3, self.k = a1, g * a1, g * g * a1, k
        T1, T2 = BAND_T[band]
        self.P = coef(0.01037, fs); self.R1 = coef(T1, fs)
        self.D = math.exp(-1.0 / (0.027 * fs)); self.H = int(np.float32(28.0) * np.float32(0.001 * fs))
        self.A2 = coef(0.037, fs); self.R2 = coef(T2, fs)

    def run(self, x, trace=False):
        a1, a2, a3, k = self.a1, self.a2, self.a3, self.k
        P, R1, D, H, A2, R2 = self.P, self.R1, self.D, self.H, self.A2, self.R2
        s1 = s2 = env1 = PK = X = env2 = Y = 0.0; cnt = 0
        out = np.zeros(len(x)); tr = np.zeros((len(x), 4)) if trace else None
        c03 = math.sqrt(0.03)
        for n, xn in enumerate(x):
            v3 = xn - s2; v1 = a1 * s1 + a2 * v3; v2 = s2 + a2 * s1 + a3 * v3
            s1 = 2 * v1 - s1; s2 = 2 * v2 - s2
            hp = xn - v2 - k * v1
            r = (math.sqrt(hp * hp + 0.03) - c03) * 1.188094
            # env1 (adaptive attack)
            q = (r - 3.2 * env1) * (1.0 / PK if PK != 0 else 0.0) - 0.92
            q = min(max(q, 0.0), 1.0)
            a = P + (1 - P) * 0.18 * q * q
            w = (r - env1) * (1.0 / env1 if env1 != 0 else 0.0)
            w = (min(max(w, -1.0), 1.0) + 1) * 0.5
            c = a * w + (1 - w) * R1
            env1 = (1 - c) * env1 + c * r
            # env2 (slow, program-dependent release)
            rel = R2 * (1 - 0.35 * math.sqrt(X))
            w2 = (r - env2) * (1.0 / env2 if env2 != 0 else 0.0)
            w2 = (min(max(w2, -1.0), 1.0) + 1) * 0.5
            c2 = w2 * A2 + (1 - w2) * rel
            env2 = (1 - c2) * env2 + c2 * r
            Y = (1 - c2) * Y + c2 * env2
            mix = 0.12 * Y + 0.88 * env2
            # peak hold
            pk = (1.0 if cnt > 0 else D) * PK
            if pk <= r:
                PK = r; newpk = True; cnt = H
            else:
                PK = pk; newpk = False; cnt = cnt - (1 if cnt > 0 else 0)
            X = 1.0 if (newpk and r > 1e-6) else X * (1 - P)
            ratio = env1 / mix if mix != 0 else 0.0
            t = 1.6 * (ratio - 1.6)
            u = t + t ** 3 * (0.16489087 + 0.00985468 * t * t)
            s = max(0.0, 0.5 * u / math.sqrt(1 + u * u) + 0.495)
            out[n] = s
            if trace: tr[n] = (r, env1, mix, PK)
        return (out, tr) if trace else out

def gain_db(s, A, G=0.0):
    if A > 0: return G + A * (np.power(s, 0.24) - 0.85)
    return G + A * (np.power(s, 12) - 0.07)

def onepole_lp(x, f, fs):
    g = math.tan(math.pi * f / fs); G = g / (1 + g); s = 0.0; y = np.zeros(len(x))
    for n, xn in enumerate(x):
        v = (xn - s) * G; yn = v + s; s = yn + v; y[n] = yn
    return y

def split6(x, fs, fl=125.0, fm=450.0, fh=3500.0):
    lpm = onepole_lp(x, fm, fs); hpm = x - lpm
    low = onepole_lp(lpm, fl, fs); mid = onepole_lp(hpm, fh, fs)
    return [low, lpm - low, mid, hpm - mid]

def shaper6(x, fs, attacks, gains=(0, 0, 0, 0)):
    bands = split6(np.asarray(x, float), fs)
    y = np.zeros(len(x)); S = []
    for b in range(4):
        s = Detector(fs, b).run(bands[b]); S.append(s)
        g = 10 ** (gain_db(s, attacks[b], gains[b]) / 20)
        xd = np.concatenate([[0, 0], bands[b][:-2]])
        y += g * xd
    return y, S, bands
