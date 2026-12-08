"""TD.1: fixtures for the `transient` atom (tests/dsp/test_transient.cpp) from the ST4b reference model.

    python tools/fixtures/gen_transient_fixtures.py [--float32-check] [--sweep]     (numpy)

Each signal (48 kHz, mono) is quantised to 16-bit PCM (x = q / 32768, exact in float32 and float64) and run through
st4b_detector_model.Detector(48000, band=1) (ST4b's mid-band times, the ones the atom uses). Written to
tests/dsp/fixtures/transient/<name>.bin:
    "PQTD", uint32 rate, uint32 n, int16 q[n], uint16 s[n]
s[i] = round(model s · 65534); 65535 marks a sample where the model's slow envelope `mix` is exactly 0 (its ratio
guard: the model gives its floor 0.00102 there, the atom 0). manifest.json lists the files and the hits (onset
samples) of the signals that have them.

--sweep prints the bangs per Threshold 0.30 … 0.95 (the atom's rule on the model's amount): what chose the default.
--float32-check reruns the model with every value rounded to float32 (numpy.float32 scalars: slow, a few minutes) and
prints the largest |s32 − s64| per signal: what a float32 kernel would cost against the model (pq/dsp/transient.h).
"""
import json, math, os, struct, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from st4b_detector_model import Detector  # noqa: E402

FS = 48000
OUT = os.path.join(HERE, "..", "..", "tests", "dsp", "fixtures", "transient")
rng = np.random.default_rng(20261208)


def t_axis(sec):
    return np.arange(int(round(sec * FS))) / FS


def hit(n, attack_s, tau_s, carrier):
    t = np.arange(n) / FS
    env = np.where(t < attack_s, t / max(attack_s, 1.0 / FS), np.exp(-(t - attack_s) / tau_s))
    return env * carrier[:n]


def noise(n, hp=False):
    w = rng.standard_normal(n)
    if hp:
        w = np.diff(np.concatenate([[0.0], w]))  # a first difference: a hat's brightness
    return w / max(np.max(np.abs(w)), 1e-9)


def place(dst, at, src):
    end = min(len(dst), at + len(src))
    dst[at:end] += src[: end - at]


def clicks():
    # Into digital silence the model's amount stays high for ~150 ms after a click (its envelopes' ratio): 220 ms apart.
    x = np.zeros(int(0.8 * FS))
    at = [int(t * FS) for t in (0.03, 0.25, 0.47, 0.69)]
    x[at[0]] = 0.9
    x[at[1]] = 0.25
    x[at[2]] = -0.6
    x[at[3]: at[3] + 3] = 0.5
    return x, at


def bursts():
    x = np.zeros(int(1.25 * FS))
    t = t_axis(0.25)
    car = 0.5 * (np.sin(2 * np.pi * 330 * t) + 0.5 * np.sin(2 * np.pi * 990 * t)) + 0.1 * noise(len(t))
    onsets = []
    for i, att in enumerate([0.0001, 0.001, 0.005, 0.02, 0.05]):
        at = int((i * 0.25 + 0.01) * FS)
        place(x, at, hit(len(t) - int(0.01 * FS), att, 0.04, car))
        onsets.append(at)
    return x, onsets


def pairs():
    x = np.zeros(int(1.0 * FS))
    onsets = []
    for i, gap in enumerate([0.005, 0.02, 0.05, 0.1]):
        at = int((i * 0.25 + 0.01) * FS)
        for j in range(2):
            o = at + j * int(gap * FS)
            place(x, o, 0.5 * hit(int(0.12 * FS), 0.0005, 0.015, noise(int(0.12 * FS))))
            onsets.append(o)
    return x, onsets


def steps():
    t = t_axis(0.8)
    amp = np.select([t < 0.2, t < 0.4, t < 0.6], [0.03, 0.3, 0.7], 0.1)
    return amp * np.sin(2 * np.pi * 440 * t), []


def tone():
    t = t_axis(0.6)
    saw = sum(np.sin(2 * np.pi * 220 * h * t) / h for h in range(1, 9))
    fade = np.where(t < 0.15, 0.5 - 0.5 * np.cos(np.pi * t / 0.15), 1.0)
    return 0.3 * fade * saw / np.max(np.abs(saw)), []


def drums():
    # One bar of 8ths at 120 BPM: kick (0, 4), snare (2, 6), a hat on every 8th; a 55 Hz bass from the first hit.
    n = int(2.0 * FS)
    onsets = [int((0.05 + 0.25 * k) * FS) for k in range(8)]
    t = np.arange(n) / FS
    x = np.where(np.arange(n) >= onsets[0], 0.05 * np.sin(2 * np.pi * 55 * (t - onsets[0] / FS)), 0.0)
    kt = np.arange(int(0.4 * FS)) / FS
    kick = 0.8 * np.sin(2 * np.pi * (50 * kt + 100 * 0.04 * (1 - np.exp(-kt / 0.04))))
    kick *= np.minimum(kt / 0.001, 1.0) * np.exp(-kt / 0.12)
    st = np.arange(int(0.3 * FS)) / FS
    snare = 0.5 * (0.6 * noise(len(st)) + 0.4 * np.sin(2 * np.pi * 180 * st)) * np.minimum(st / 0.0005, 1.0) * np.exp(-st / 0.08)
    ht = np.arange(int(0.1 * FS)) / FS
    for k, at in enumerate(onsets):
        place(x, at, 0.8 * noise(len(ht), hp=True) * np.minimum(ht / 0.0002, 1.0) * np.exp(-ht / 0.02))
        if k in (0, 4):
            place(x, at, kick)
        if k in (2, 6):
            place(x, at, snare)
    return x, onsets


def bangs(s, threshold, retrigger=int(0.03 * FS)):
    """The atom's bang rule (pq/dsp/atoms.h "transient") on the model's amount."""
    armed, since, out = True, 1 << 31, []
    rearm = max(threshold - 0.1, threshold / 2)
    for i, v in enumerate(np.asarray(s, np.float32)):
        if armed:
            if v >= threshold and v > 0:
                out.append(i); armed = False; since = 0
        elif since >= retrigger and v < rearm:
            armed = True
        since += 1
    return out


SIGNALS = {"clicks": clicks, "bursts": bursts, "pairs": pairs, "steps": steps, "tone": tone, "drums": drums}


def quantise(x):
    q = np.clip(np.round(x * 32768.0), -32767, 32767).astype(np.int16)
    return q, q.astype(np.float64) / 32768.0


def model_run(x):
    s, tr = Detector(FS, 1).run(x, trace=True)
    return s, tr[:, 2]


def float32_run(x):
    """The model with every value a float32 (the rectifier as the model writes it)."""
    f = np.float32
    d = Detector(FS, 1)
    a1, a2, a3, k = f(d.a1), f(d.a2), f(d.a3), f(d.k)
    P, R1, D, A2, R2 = f(d.P), f(d.R1), f(d.D), f(d.A2), f(d.R2)
    H = d.H
    s1 = s2 = env1 = PK = X = env2 = Y = f(0)
    cnt = 0
    c03 = f(math.sqrt(0.03))
    one = f(1)
    out = np.zeros(len(x))
    for n, xn in enumerate(x.astype(np.float32)):
        v3 = xn - s2; v1 = a1 * s1 + a2 * v3; v2 = s2 + a2 * s1 + a3 * v3
        s1 = f(2) * v1 - s1; s2 = f(2) * v2 - s2
        hp = xn - v2 - k * v1
        r = (np.sqrt(hp * hp + f(0.03)) - c03) * f(1.188094)
        q = (r - f(3.2) * env1) * (one / PK if PK != 0 else f(0)) - f(0.92)
        q = min(max(q, f(0)), one)
        a = P + (one - P) * f(0.18) * q * q
        w = (r - env1) * (one / env1 if env1 != 0 else f(0))
        w = (min(max(w, f(-1)), one) + one) * f(0.5)
        c = a * w + (one - w) * R1
        env1 = (one - c) * env1 + c * r
        rel = R2 * (one - f(0.35) * np.sqrt(X))
        w2 = (r - env2) * (one / env2 if env2 != 0 else f(0))
        w2 = (min(max(w2, f(-1)), one) + one) * f(0.5)
        c2 = w2 * A2 + (one - w2) * rel
        env2 = (one - c2) * env2 + c2 * r
        Y = (one - c2) * Y + c2 * env2
        mix = f(0.12) * Y + f(0.88) * env2
        pk = (one if cnt > 0 else D) * PK
        if pk <= r:
            PK = r; newpk = True; cnt = H
        else:
            PK = pk; newpk = False; cnt = cnt - (1 if cnt > 0 else 0)
        X = one if (newpk and r > f(1e-6)) else X * (one - P)
        ratio = env1 / mix if mix != 0 else f(0)
        t = f(1.6) * (ratio - f(1.6))
        u = t + t * t * t * (f(0.16489087) + f(0.00985468) * t * t)
        out[n] = max(f(0), f(0.5) * u / np.sqrt(one + u * u) + f(0.495))
    return out


def main():
    os.makedirs(OUT, exist_ok=True)
    manifest = {"rate": FS, "generator": "tools/fixtures/gen_transient_fixtures.py", "signals": []}
    check32 = "--float32-check" in sys.argv
    with np.errstate(all="ignore"):
        for name, make in SIGNALS.items():
            x, onsets = make()
            q, xq = quantise(x)
            s, mix = model_run(xq)
            code = np.where(mix == 0.0, 65535, np.clip(np.round(s * 65534.0), 0, 65534)).astype(np.uint16)
            with open(os.path.join(OUT, name + ".bin"), "wb") as fh:
                fh.write(b"PQTD" + struct.pack("<II", FS, len(q)))
                fh.write(q.astype("<i2").tobytes())
                fh.write(code.astype("<u2").tobytes())
            manifest["signals"].append({"name": name, "frames": int(len(q)), "onsets": [int(o) for o in onsets]})
            print(f"{name}: {len(q)} frames, s max {s.max():.4f}, onsets {len(onsets)}")
            if "--sweep" in sys.argv:
                for th in np.arange(0.3, 0.951, 0.05):
                    b = bangs(np.where(mix == 0.0, 0.0, s), th)
                    late = [int(min((bi - o for o in onsets if bi >= o), default=-1)) for bi in b]
                    print(f"  threshold {th:.2f}: {len(b)} bangs, samples after the nearest onset before: {late}")
            if check32:
                s32 = float32_run(xq)
                live = mix != 0.0
                print(f"  float32 vs float64: max |ds| = {np.max(np.abs(s32[live] - s[live])):.3g}")
    with open(os.path.join(OUT, "manifest.json"), "w", newline="\n") as fh:
        json.dump(manifest, fh, indent=1)
        fh.write("\n")


if __name__ == "__main__":
    main()
