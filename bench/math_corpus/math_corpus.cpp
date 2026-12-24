// MO.1: the Math corpus (math_corpus.h).
#include "math_corpus.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>

#include "pq/document/math_expr.h"
#include "pq/dsp/atoms.h"
#include "pq/graph/infer.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"

namespace pq::mo {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kSr = static_cast<float>(kRate);

[[noreturn]] void die(const std::string& what) {
  std::fprintf(stderr, "math corpus: %s\n", what.c_str());
  std::exit(9);
}

std::string num(double v) {
  char b[48];
  std::snprintf(b, sizeof b, "%.17g", v);
  std::string s = b;
  if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
  return v < 0 ? "(" + s + ")" : s;
}

// Lane v of the voice input: x · (1 − 0.05 v) (so a lane mix-up shows).
float laneGain(uint32_t v) noexcept { return 1.0f - 0.05f * static_cast<float>(v); }

// ---- twins -------------------------------------------------------------------------------------------------------------
// T: N coefficients (from the knobs, by letter: k[L - 'A']), State per voice, tick(c, state, x) → y.

template <class T>
class TwinImpl final : public Twin {
public:
  TwinImpl(uint32_t voices, Regime r, char moving)
      : st_(voices ? voices : 1), r_(r), moving_(moving - 'A'), coefs_(static_cast<size_t>(kBlock) * T::N), voice_(voices != 0) {}
  void block(const float* x, const float* moving, const float* knobs, uint32_t frames, float* const* out) noexcept override {
    const uint32_t nv = static_cast<uint32_t>(st_.size());
    if (r_ == Regime::Audio) {  // coefficients every frame (shared by the voices)
      float k[26];
      for (int i = 0; i < 26; ++i) k[i] = knobs[i];
      for (uint32_t f = 0; f < frames; ++f) {
        k[moving_] = moving[f];
        T::coef(k, &coefs_[static_cast<size_t>(f) * T::N]);
      }
      runRows(x, frames, out);
      return;
    }
    bool changed = !have_;
    for (int i = 0; i < 26 && !changed; ++i) changed = knobs[i] != last_[i];
    if (changed) {  // coefficients only when an input changed
      for (int i = 0; i < 26; ++i) last_[i] = knobs[i];
      T::coef(knobs, tgt_);
      if (!have_ || r_ == Regime::Const) {
        for (int i = 0; i < T::N; ++i) cur_[i] = tgt_[i];
      } else {
        for (int i = 0; i < T::N; ++i) retarget(i, static_cast<float>(frames));
      }
      have_ = true;
    }
    going_ = changed && ramps();
    if (!ramps()) {
      for (uint32_t v = 0; v < nv; ++v) {  // state and coefficients in locals (registers) for the block
        float c[T::N];
        for (int i = 0; i < T::N; ++i) c[i] = cur_[i];
        const float g = voice_ ? laneGain(v) : 1.0f;
        float* __restrict o = out[v];
        withState(v, [&](typename T::State& s) {
          for (uint32_t f = 0; f < frames; ++f) o[f] = T::tick(c, s, x[f] * g);
        });
      }
      return;
    }
    for (uint32_t f = 0; f < frames; ++f) {  // a ramp: the coefficients per frame, once for every voice
      for (int i = 0; i < T::N; ++i) {
        left_[i] = std::max(left_[i] - 1.0f, 0.0f);
        cur_[i] = left_[i] == 0.0f ? tgt_[i] : cur_[i] + inc_[i];
      }
      for (int i = 0; i < T::N; ++i) coefs_[static_cast<size_t>(f) * T::N + i] = cur_[i];
    }
    runRows(x, frames, out);
  }
  // Coefficient i goes on to tgt_[i] as the engine's param ramps do (kernels_ramp.cpp, VS.47): over 20 ms after a rest; in a
  // block right after one with a change it is there when the block ends, but no sooner than the ramp under way and at most
  // twice as steep as it was lately.
  void retarget(int i, float frames) noexcept {
    const float way = tgt_[i] - cur_[i], lately = going_ ? steep_[i] : 0.0f;
    float len = static_cast<float>(kRampFrames);
    if (lately > 0.0f) len = std::min(len, std::max({left_[i], frames, std::ceil(std::fabs(way) / (2.0f * lately))}));
    inc_[i] = way / len;
    left_[i] = way == 0.0f ? 0.0f : len;
    steep_[i] = std::max(std::fabs(inc_[i]), 0.6f * lately);
  }
  bool ramps() const noexcept { return std::any_of(left_, left_ + T::N, [](float f) { return f > 0.0f; }); }
  // Per-frame coefficient rows (coefs_) for every voice.
  void runRows(const float* x, uint32_t frames, float* const* out) noexcept {
    const float* __restrict c = coefs_.data();
    for (uint32_t v = 0; v < static_cast<uint32_t>(st_.size()); ++v) {
      const float g = voice_ ? laneGain(v) : 1.0f;
      float* __restrict o = out[v];
      withState(v, [&](typename T::State& s) {
        for (uint32_t f = 0; f < frames; ++f) o[f] = T::tick(c + static_cast<size_t>(f) * T::N, s, x[f] * g);
      });
    }
  }
  // A small state is copied into a local for the block (registers); a delay line's rings stay where they are.
  template <class F>
  void withState(uint32_t v, F&& f) noexcept {
    if constexpr (sizeof(typename T::State) <= 128) {
      typename T::State s = st_[v];
      f(s);
      st_[v] = s;
    } else {
      f(st_[v]);
    }
  }

private:
  std::vector<typename T::State> st_;
  Regime r_;
  int moving_;
  std::vector<float> coefs_;
  bool voice_;
  bool have_ = false;
  float last_[26] = {};
  float cur_[T::N] = {}, tgt_[T::N] = {}, inc_[T::N] = {}, left_[T::N] = {}, steep_[T::N] = {};
  bool going_ = false;  // the block before had a change
};

template <class T>
std::unique_ptr<Twin> make(uint32_t voices, Regime r, char moving) {
  return std::make_unique<TwinImpl<T>>(voices, r, moving);
}

inline float K(const float* k, char l) noexcept { return k[l - 'A']; }

// One-pole low-pass: y += g (x − y), g = 1 − e^(−2π fc / sr).
struct OnePoleLp {
  static constexpr int N = 1;
  struct State { float y = 0; };
  static void coef(const float* k, float* c) noexcept { c[0] = 1.0f - std::exp(-2.0f * kPi * K(k, 'C') / kSr); }
  static float tick(const float* c, State& s, float x) noexcept { return s.y = s.y + c[0] * (x - s.y); }
};
struct OnePoleHp {
  static constexpr int N = 1;
  struct State { float lp = 0; };
  static void coef(const float* k, float* c) noexcept { OnePoleLp::coef(k, c); }
  static float tick(const float* c, State& s, float x) noexcept {
    s.lp = s.lp + c[0] * (x - s.lp);
    return x - s.lp;
  }
};
// DC blocker: y = x − x[−1] + R y[−1], R = 1 − 2π fc / sr.
struct DcBlock {
  static constexpr int N = 1;
  struct State { float x1 = 0, y1 = 0; };
  static void coef(const float* k, float* c) noexcept { c[0] = 1.0f - 2.0f * kPi * K(k, 'C') / kSr; }
  static float tick(const float* c, State& s, float x) noexcept {
    const float y = x - s.x1 + c[0] * s.y1;
    s.x1 = x, s.y1 = y;
    return y;
  }
};

// RBJ biquads (Audio EQ Cookbook), direct form I, normalised: b0 b1 b2 a1 a2.
struct Df1 { float x1 = 0, x2 = 0, y1 = 0, y2 = 0; };
inline float df1(const float* c, Df1& s, float x) noexcept {
  const float y = c[0] * x + c[1] * s.x1 + c[2] * s.x2 - c[3] * s.y1 - c[4] * s.y2;
  s.x2 = s.x1, s.x1 = x, s.y2 = s.y1, s.y1 = y;
  return y;
}
struct Rbj { float cw, al; };
inline Rbj rbj(float fc, float q) noexcept {
  const float w = 2.0f * kPi * fc / kSr;
  return {std::cos(w), std::sin(w) / (2.0f * q)};
}
template <int Kind>  // 0 LP, 1 HP, 2 BP (0 dB peak), 3 notch, 4 peak, 5 low shelf, 6 high shelf
struct Biquad {
  static constexpr int N = 5;
  using State = Df1;
  static void coef(const float* k, float* c) noexcept {
    const Rbj r = rbj(K(k, 'C'), K(k, 'Q'));
    const float cw = r.cw, al = r.al;
    float b0, b1, b2, a0, a1, a2;
    if constexpr (Kind <= 3) {
      a0 = 1 + al, a1 = -2 * cw, a2 = 1 - al;
      if constexpr (Kind == 0) b1 = 1 - cw, b0 = b1 / 2, b2 = b0;
      if constexpr (Kind == 1) b0 = (1 + cw) / 2, b1 = -(1 + cw), b2 = b0;
      if constexpr (Kind == 2) b0 = al, b1 = 0, b2 = -al;
      if constexpr (Kind == 3) b0 = 1, b1 = -2 * cw, b2 = 1;
    } else {
      const float A = std::pow(10.0f, K(k, 'G') / 40.0f);
      if constexpr (Kind == 4) {
        b0 = 1 + al * A, b1 = -2 * cw, b2 = 1 - al * A, a0 = 1 + al / A, a1 = -2 * cw, a2 = 1 - al / A;
      } else {
        const float sq = 2 * std::sqrt(A) * al;
        if constexpr (Kind == 5) {
          b0 = A * ((A + 1) - (A - 1) * cw + sq), b1 = 2 * A * ((A - 1) - (A + 1) * cw), b2 = A * ((A + 1) - (A - 1) * cw - sq);
          a0 = (A + 1) + (A - 1) * cw + sq, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - sq;
        } else {
          b0 = A * ((A + 1) + (A - 1) * cw + sq), b1 = -2 * A * ((A - 1) + (A + 1) * cw), b2 = A * ((A + 1) + (A - 1) * cw - sq);
          a0 = (A + 1) - (A - 1) * cw + sq, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - sq;
        }
      }
    }
    c[0] = b0 / a0, c[1] = b1 / a0, c[2] = b2 / a0, c[3] = a1 / a0, c[4] = a2 / a0;
  }
  static float tick(const float* c, State& s, float x) noexcept { return df1(c, s, x); }
};

// TPT / ZDF SVF (Simper), low-pass output.
struct SvfSimper {
  static constexpr int N = 3;
  struct State { float ic1 = 0, ic2 = 0; };
  static void coef(const float* k, float* c) noexcept {
    const float g = std::tan(kPi * K(k, 'C') / kSr), kk = 1.0f / K(k, 'Q');
    c[0] = 1.0f / (1.0f + g * (g + kk));
    c[1] = g * c[0];
    c[2] = g * c[1];
  }
  static float tick(const float* c, State& s, float x) noexcept {
    const float v3 = x - s.ic2;
    const float v1 = c[0] * s.ic1 + c[1] * v3;
    const float v2 = s.ic2 + c[1] * s.ic1 + c[2] * v3;
    s.ic1 = 2 * v1 - s.ic1;
    s.ic2 = 2 * v2 - s.ic2;
    return v2;
  }
};
// Chamberlin SVF, low-pass output.
struct SvfChamberlin {
  static constexpr int N = 2;
  struct State { float lp = 0, bp = 0; };
  static void coef(const float* k, float* c) noexcept {
    c[0] = 2.0f * std::sin(kPi * K(k, 'C') / kSr);
    c[1] = 1.0f / K(k, 'Q');
  }
  static float tick(const float* c, State& s, float x) noexcept {
    const float lp = s.lp + c[0] * s.bp;
    const float hp = x - lp - c[1] * s.bp;
    s.bp = c[0] * hp + s.bp;
    s.lp = lp;
    return lp;
  }
};
// 4-pole ladder: four one-poles with global feedback 4 R · s4; linear, and with tanh (Huovilainen-style: the stage
// inputs and states through tanh, each stage's tanh computed once and kept).
struct LadderLinear {
  static constexpr int N = 2;
  struct State { float s[4] = {}; };
  static void coef(const float* k, float* c) noexcept {
    c[0] = 1.0f - std::exp(-2.0f * kPi * K(k, 'C') / kSr);
    c[1] = 4.0f * K(k, 'R');
  }
  static float tick(const float* c, State& st, float x) noexcept {
    const float u = x - c[1] * st.s[3];
    st.s[0] = st.s[0] + c[0] * (u - st.s[0]);
    st.s[1] = st.s[1] + c[0] * (st.s[0] - st.s[1]);
    st.s[2] = st.s[2] + c[0] * (st.s[1] - st.s[2]);
    st.s[3] = st.s[3] + c[0] * (st.s[2] - st.s[3]);
    return st.s[3];
  }
};
struct LadderTanh {
  static constexpr int N = 2;
  struct State { float s[4] = {}, t[4] = {}; };
  static void coef(const float* k, float* c) noexcept { LadderLinear::coef(k, c); }
  static float tick(const float* c, State& st, float x) noexcept {
    const float u = std::tanh(x - c[1] * st.s[3]);
    st.s[0] = st.s[0] + c[0] * (u - st.t[0]);
    st.t[0] = std::tanh(st.s[0]);
    st.s[1] = st.s[1] + c[0] * (st.t[0] - st.t[1]);
    st.t[1] = std::tanh(st.s[1]);
    st.s[2] = st.s[2] + c[0] * (st.t[1] - st.t[2]);
    st.t[2] = std::tanh(st.s[2]);
    st.s[3] = st.s[3] + c[0] * (st.t[2] - st.t[3]);
    st.t[3] = std::tanh(st.s[3]);
    return st.s[3];
  }
};
// 8th-order Butterworth low-pass: four RBJ low-pass biquads in series (Q = 1 / (2 cos θk), θk = (2k − 1)π / 16).
constexpr float kButterQ[4] = {0.50979558f, 0.60134489f, 0.89997622f, 2.5629154f};
struct Butter8 {
  static constexpr int N = 20;
  struct State { Df1 s[4]; };
  static void coef(const float* k, float* c) noexcept {
    const float w = 2.0f * kPi * K(k, 'C') / kSr, cw = std::cos(w), sw = std::sin(w);
    for (int i = 0; i < 4; ++i) {
      const float al = sw / (2.0f * kButterQ[i]), a0 = 1 + al;
      float* q = c + 5 * i;
      q[1] = (1 - cw) / a0, q[0] = q[1] / 2, q[2] = q[0], q[3] = -2 * cw / a0, q[4] = (1 - al) / a0;
    }
  }
  static float tick(const float* c, State& s, float x) noexcept {
    for (int i = 0; i < 4; ++i) x = df1(c + 5 * i, s.s[i], x);
    return x;
  }
};
// Linkwitz-Riley LR4 split: two Butterworth (Q = √½) low-passes in series, two high-passes; out = lo + 0.5 hi.
struct Lr4 {
  static constexpr int N = 10;
  struct State { Df1 s[4]; };
  static void coef(const float* k, float* c) noexcept {
    const float w = 2.0f * kPi * K(k, 'C') / kSr, cw = std::cos(w), al = std::sin(w) / (2.0f * 0.70710678f), a0 = 1 + al;
    const float a1 = -2 * cw / a0, a2 = (1 - al) / a0;
    c[1] = (1 - cw) / a0, c[0] = c[1] / 2, c[2] = c[0], c[3] = a1, c[4] = a2;
    c[5] = (1 + cw) / 2 / a0, c[6] = -(1 + cw) / a0, c[7] = c[5], c[8] = a1, c[9] = a2;
  }
  static float tick(const float* c, State& s, float x) noexcept {
    const float lo = df1(c, s.s[1], df1(c, s.s[0], x));
    const float hi = df1(c + 5, s.s[3], df1(c + 5, s.s[2], x));
    return lo + 0.5f * hi;
  }
};
// 6-stage first-order allpass phaser with feedback 0.5 (a = (t − 1) / (t + 1), t = tan(π fc / sr)); out = x + s6.
struct Phaser {
  static constexpr int N = 1;
  struct State { float in1[6] = {}, out1[6] = {}; };
  static void coef(const float* k, float* c) noexcept {
    const float t = std::tan(kPi * K(k, 'C') / kSr);
    c[0] = (t - 1) / (t + 1);
  }
  static float tick(const float* c, State& s, float x) noexcept {
    float u = x + 0.5f * s.out1[5];
    for (int i = 0; i < 6; ++i) {
      const float o = c[0] * u + s.in1[i] - c[0] * s.out1[i];
      s.in1[i] = u, s.out1[i] = o;
      u = o;
    }
    return x + u;
  }
};
// Schroeder comb (1557 samples, feedback K) into an allpass (225 samples, g = 0.5).
struct Schroeder {
  static constexpr int N = 1;
  static constexpr uint32_t kComb = 1557, kAp = 225;
  struct State {
    std::array<float, 2048> comb{};
    std::array<float, 256> cbHist{}, apHist{};
    uint32_t at = 0;
  };
  static void coef(const float* k, float* c) noexcept { c[0] = K(k, 'K'); }
  static float tick(const float* c, State& s, float x) noexcept {
    const float cb = x + c[0] * s.comb[(s.at - kComb) & 2047];
    const float ap = s.cbHist[(s.at - kAp) & 255] - 0.5f * cb + 0.5f * s.apHist[(s.at - kAp) & 255];
    s.comb[s.at & 2047] = cb, s.cbHist[s.at & 255] = cb, s.apHist[s.at & 255] = ap;
    ++s.at;
    return ap;
  }
};
// Envelope follower: one-pole on |x| with attack (T ms) / release (R ms) coefficients e^(−1 / (ms · sr / 1000)).
struct EnvFollow {
  static constexpr int N = 2;
  struct State { float env = 0; };
  static void coef(const float* k, float* c) noexcept {
    c[0] = std::exp(-1.0f / (0.001f * K(k, 'T') * kSr));
    c[1] = std::exp(-1.0f / (0.001f * K(k, 'R') * kSr));
  }
  static float tick(const float* c, State& s, float x) noexcept {
    const float ax = std::fabs(x);
    const float co = ax > s.env ? c[0] : c[1];
    return s.env = ax + co * (s.env - ax);
  }
};
// Waveshaper chain: tanh(D x), a cubic soft knee d − d³ / 3, then a hard clip at ±0.8 of 1.5×.
struct Shaper {
  static constexpr int N = 1;
  struct State {};
  static void coef(const float* k, float* c) noexcept { c[0] = K(k, 'D'); }
  static float tick(const float* c, State&, float x) noexcept {
    const float d1 = std::tanh(c[0] * x);
    const float d2 = d1 - d1 * d1 * d1 / 3.0f;
    return std::fmin(std::fmax(1.5f * d2, -0.8f), 0.8f);
  }
};

// The calibration row: y = A (what an image costs around its program).
struct Passthrough {
  static constexpr int N = 1;
  struct State {};
  static void coef(const float*, float* c) noexcept { c[0] = 0.0f; }
  static float tick(const float*, State&, float x) noexcept { return x; }
};

// ---- the programs (as a user types them) -------------------------------------------------------------------------------

const char* const kRbjHead =
    "w0 = 2 * 3.14159265358979323846 * C / sr\n"
    "cw = cos(w0)\n"
    "al = sin(w0) / (2 * Q)\n";

std::string biquadText(const char* coefs) {
  return std::string(kRbjHead) + coefs + "y = b0 * A + b1 * A[-1] + b2 * A[-2] - a1 * y[-1] - a2 * y[-2]\n";
}

std::string butter8Text() {
  std::string t = "w0 = 2 * 3.14159265358979323846 * C / sr\ncw = cos(w0)\nsw = sin(w0)\n";
  std::string in = "A";
  for (int i = 1; i <= 4; ++i) {
    const std::string I = std::to_string(i);
    char q[32];
    std::snprintf(q, sizeof q, "%.8f", static_cast<double>(kButterQ[i - 1]));
    t += "al" + I + " = sw / (2 * " + q + ")\n";
    t += "ia" + I + " = 1 / (1 + al" + I + ")\n";
    t += "b1" + I + " = (1 - cw) * ia" + I + "\n";
    t += "b0" + I + " = b1" + I + " / 2\n";
    t += "a1" + I + " = -2 * cw * ia" + I + "\n";
    t += "a2" + I + " = (1 - al" + I + ") * ia" + I + "\n";
    const std::string out = i == 4 ? "y" : "f" + I;
    t += out + " = b0" + I + " * " + in + " + b1" + I + " * " + in + "[-1] + b0" + I + " * " + in + "[-2] - a1" + I + " * " + out +
         "[-1] - a2" + I + " * " + out + "[-2]\n";
    in = out;
  }
  return t;
}

std::vector<Program> build() {
  const Knob C1k{'C', 1000.0, 20.0, 20000.0}, Q{'Q', 0.7071, 0.1, 20.0}, Q2{'Q', 2.0, 0.1, 20.0}, G{'G', 6.0, -24.0, 24.0};
  std::vector<Program> v;
  auto add = [&](std::string name, std::string text, std::vector<Knob> knobs, char moving, double depth, TwinFactory twin,
                 double tol = 1e-4, double moveTol = 1e-2) {
    Program p;
    p.name = std::move(name), p.text = std::move(text), p.knobs = std::move(knobs), p.moving = moving, p.depth = depth;
    p.twin = twin, p.tolerance = tol, p.moveTolerance = moveTol;
    v.push_back(std::move(p));
  };
  add("passthrough", "y = A\n", {C1k}, 'C', 0.5, make<Passthrough>);
  add("onepole_lp", "gg = 1 - exp(-2 * 3.14159265358979323846 * C / sr)\ny = y[-1] + gg * (A - y[-1])\n", {C1k}, 'C', 0.5, make<OnePoleLp>);
  add("onepole_hp", "gg = 1 - exp(-2 * 3.14159265358979323846 * C / sr)\nlp = lp[-1] + gg * (A - lp[-1])\ny = A - lp\n", {C1k}, 'C', 0.5,
      make<OnePoleHp>);
  add("dc_blocker", "pole = 1 - 2 * 3.14159265358979323846 * C / sr\ny = A - A[-1] + pole * y[-1]\n", {{'C', 20.0, 1.0, 200.0}}, 'C', 0.5, make<DcBlock>);
  add("rbj_lp", biquadText("a0 = 1 + al\nb1 = (1 - cw) / a0\nb0 = b1 / 2\nb2 = b0\na1 = -2 * cw / a0\na2 = (1 - al) / a0\n"),
      {C1k, Q}, 'C', 0.5, make<Biquad<0>>);
  add("rbj_hp", biquadText("a0 = 1 + al\nb0 = (1 + cw) / 2 / a0\nb1 = -(1 + cw) / a0\nb2 = b0\na1 = -2 * cw / a0\na2 = (1 - al) / a0\n"),
      {C1k, Q}, 'C', 0.5, make<Biquad<1>>);
  add("rbj_bp", biquadText("a0 = 1 + al\nb0 = al / a0\nb1 = 0\nb2 = -b0\na1 = -2 * cw / a0\na2 = (1 - al) / a0\n"), {C1k, Q2}, 'C', 0.5,
      make<Biquad<2>>);
  add("rbj_notch", biquadText("a0 = 1 + al\nb0 = 1 / a0\nb1 = -2 * cw / a0\nb2 = b0\na1 = b1\na2 = (1 - al) / a0\n"), {C1k, Q2}, 'C',
      0.5, make<Biquad<3>>);
  add("rbj_peak",
      biquadText("ag = 10 ^ (G / 40)\na0 = 1 + al / ag\nb0 = (1 + al * ag) / a0\nb1 = -2 * cw / a0\nb2 = (1 - al * ag) / a0\n"
                 "a1 = b1\na2 = (1 - al / ag) / a0\n"),
      {C1k, Q2, G}, 'C', 0.5, make<Biquad<4>>);
  add("rbj_lowshelf",
      biquadText("ag = 10 ^ (G / 40)\nsq = 2 * sqrt(ag) * al\nap = ag + 1\nam = ag - 1\na0 = ap + am * cw + sq\n"
                 "b0 = ag * (ap - am * cw + sq) / a0\nb1 = 2 * ag * (am - ap * cw) / a0\nb2 = ag * (ap - am * cw - sq) / a0\n"
                 "a1 = -2 * (am + ap * cw) / a0\na2 = (ap + am * cw - sq) / a0\n"),
      {C1k, Q, G}, 'C', 0.5, make<Biquad<5>>);
  add("rbj_highshelf",
      biquadText("ag = 10 ^ (G / 40)\nsq = 2 * sqrt(ag) * al\nap = ag + 1\nam = ag - 1\na0 = ap - am * cw + sq\n"
                 "b0 = ag * (ap + am * cw + sq) / a0\nb1 = -2 * ag * (am + ap * cw) / a0\nb2 = ag * (ap + am * cw - sq) / a0\n"
                 "a1 = 2 * (am - ap * cw) / a0\na2 = (ap - am * cw - sq) / a0\n"),
      {C1k, Q, G}, 'C', 0.5, make<Biquad<6>>);
  add("svf_simper",
      "gg = tan(3.14159265358979323846 * C / sr)\nkk = 1 / Q\nc1 = 1 / (1 + gg * (gg + kk))\nc2 = gg * c1\nc3 = gg * c2\n"
      "v3 = A - ic2[-1]\nv1 = c1 * ic1[-1] + c2 * v3\nv2 = ic2[-1] + c2 * ic1[-1] + c3 * v3\n"
      "ic1 = 2 * v1 - ic1[-1]\nic2 = 2 * v2 - ic2[-1]\ny = v2\n",
      {C1k, Q2}, 'C', 0.5, make<SvfSimper>);
  add("svf_chamberlin",
      "ff = 2 * sin(3.14159265358979323846 * C / sr)\nqq = 1 / Q\nlp = lp[-1] + ff * bp[-1]\nhp = A - lp - qq * bp[-1]\nbp = ff * hp + bp[-1]\ny = lp\n",
      {C1k, Q2}, 'C', 0.5, make<SvfChamberlin>);
  add("ladder_linear",
      "gg = 1 - exp(-2 * 3.14159265358979323846 * C / sr)\nu = A - 4 * R * s4[-1]\ns1 = s1[-1] + gg * (u - s1[-1])\ns2 = s2[-1] + gg * (s1 - s2[-1])\n"
      "s3 = s3[-1] + gg * (s2 - s3[-1])\ns4 = s4[-1] + gg * (s3 - s4[-1])\ny = s4\n",
      {C1k, {'R', 0.5, 0.0, 1.0}}, 'C', 0.5, make<LadderLinear>);
  add("ladder_tanh",
      "gg = 1 - exp(-2 * 3.14159265358979323846 * C / sr)\nu = tanh(A - 4 * R * s4[-1])\ns1 = s1[-1] + gg * (u - t1[-1])\nt1 = tanh(s1)\n"
      "s2 = s2[-1] + gg * (t1 - t2[-1])\nt2 = tanh(s2)\ns3 = s3[-1] + gg * (t2 - t3[-1])\nt3 = tanh(s3)\n"
      "s4 = s4[-1] + gg * (t3 - t4[-1])\nt4 = tanh(s4)\ny = s4\n",
      {C1k, {'R', 0.5, 0.0, 1.0}}, 'C', 0.5, make<LadderTanh>);
  add("butter8_lp", butter8Text(), {C1k}, 'C', 0.5, make<Butter8>, 1e-3);
  add("lr4_split",
      "w0 = 2 * 3.14159265358979323846 * C / sr\ncw = cos(w0)\nal = sin(w0) / (2 * 0.70710678)\na0 = 1 + al\na1 = -2 * cw / a0\na2 = (1 - al) / a0\n"
      "lb1 = (1 - cw) / a0\nlb0 = lb1 / 2\nhb0 = (1 + cw) / 2 / a0\nhb1 = -(1 + cw) / a0\n"
      "l1 = lb0 * A + lb1 * A[-1] + lb0 * A[-2] - a1 * l1[-1] - a2 * l1[-2]\n"
      "lo = lb0 * l1 + lb1 * l1[-1] + lb0 * l1[-2] - a1 * lo[-1] - a2 * lo[-2]\n"
      "h1 = hb0 * A + hb1 * A[-1] + hb0 * A[-2] - a1 * h1[-1] - a2 * h1[-2]\n"
      "hi = hb0 * h1 + hb1 * h1[-1] + hb0 * h1[-2] - a1 * hi[-1] - a2 * hi[-2]\n"
      "y = lo + 0.5 * hi\n",
      {C1k}, 'C', 0.5, make<Lr4>);
  add("phaser6",
      "tt = tan(3.14159265358979323846 * C / sr)\nca = (tt - 1) / (tt + 1)\nu = A + 0.5 * s6[-1]\ns1 = ca * u + u[-1] - ca * s1[-1]\n"
      "s2 = ca * s1 + s1[-1] - ca * s2[-1]\ns3 = ca * s2 + s2[-1] - ca * s3[-1]\ns4 = ca * s3 + s3[-1] - ca * s4[-1]\n"
      "s5 = ca * s4 + s4[-1] - ca * s5[-1]\ns6 = ca * s5 + s5[-1] - ca * s6[-1]\ny = A + s6\n",
      {{'C', 600.0, 20.0, 20000.0}}, 'C', 0.5, make<Phaser>);
  add("schroeder", "cb = A + K * cb[-1557]\ny = cb[-225] - 0.5 * cb + 0.5 * y[-225]\n", {{'K', 0.7, 0.0, 0.95}}, 'K', 0.2,
      make<Schroeder>);
  add("env_follower",
      "ax = abs(A)\nga = exp(-1 / (0.001 * T * sr))\ngr = exp(-1 / (0.001 * R * sr))\nco = if(ax > env[-1], ga, gr)\n"
      "env = ax + co * (env[-1] - ax)\ny = env\n",
      {{'T', 5.0, 0.1, 100.0}, {'R', 100.0, 1.0, 1000.0}}, 'R', 0.5, make<EnvFollow>);
  add("shaper", "d1 = tanh(D * A)\nd2 = d1 - d1^3 / 3\ny = clip(1.5 * d2, -0.8, 0.8)\n", {{'D', 4.0, 0.1, 20.0}}, 'D', 0.5,
      make<Shaper>);
  // MO.2 review rule (docs/plans/MO.md "No idiom matching"): the same filters renamed, their terms reordered and
  // re-associated by hand. Their speed must equal the originals' (no pass may depend on how a program is written).
  add("rbj_lp_v",
      "omega = 2 * 3.14159265358979323846 * C / sr\nalpha = sin(omega) / (Q * 2)\ncosw = cos(omega)\nnorm = 1 / (alpha + 1)\n"
      "fb2 = (1 - alpha) * norm\nfb1 = -2 * cosw * norm\nff1 = (1 - cosw) * norm\nff0 = ff1 * 0.5\n"
      "y = (ff0 * A[-2] + ff1 * A[-1] + ff0 * A) - (fb2 * y[-2] + fb1 * y[-1])\n",
      {C1k, Q}, 'C', 0.5, make<Biquad<0>>);
  add("onepole_lp_v", "coef = 1 - exp(-2 * 3.14159265358979323846 * C / sr)\ny = y[-1] - coef * (y[-1] - A)\n", {C1k}, 'C', 0.5, make<OnePoleLp>);
  add("svf_simper_v",
      "tg = tan(3.14159265358979323846 * C / sr)\nden = 1 / (1 + tg * (tg + 1 / Q))\n"
      "st1 = 2 * (den * st1[-1] + tg * den * (A - st2[-1])) - st1[-1]\n"
      "out = st2[-1] + tg * den * st1[-1] + tg * tg * den * (A - st2[-1])\nst2 = 2 * out - st2[-1]\ny = out\n",
      {C1k, Q2}, 'C', 0.5, make<SvfSimper>);
  add("ladder_linear_v",
      "g1 = 1 - exp(-2 * 3.14159265358979323846 * C / sr)\nfb = R * 4 * sd[-1]\nsa = g1 * (A - fb) + sa[-1] - g1 * sa[-1]\n"
      "sb = sb[-1] + (sa - sb[-1]) * g1\nsc = g1 * sb - g1 * sc[-1] + sc[-1]\nsd = sd[-1] * (1 - g1) + g1 * sc\ny = sd\n",
      {C1k, {'R', 0.5, 0.0, 1.0}}, 'C', 0.5, make<LadderLinear>);
  return v;
}

}  // namespace

const char* regimeName(Regime r) noexcept {
  switch (r) {
    case Regime::Const: return "const";
    case Regime::Moving: return "moving";
    case Regime::Audio: return "audio";
  }
  return "?";
}

const std::vector<Program>& corpus() {
  static const std::vector<Program> c = build();  // lint-static-ok: bench / test data, built once off any audio thread
  return c;
}

std::string patchText(const Program& p, Regime r, bool voice) {
  doc::MathExprError err;
  const std::optional<doc::MathScript> s = doc::parseMathScript(p.text, &err);
  if (!s) die(p.name + ": " + err.message + " at " + std::to_string(err.offset));
  std::string t = "patch M {\n";
  t += voice ? "  in x : audio voice\n" : "  in x : audio\n";
  const bool audioLetter = r == Regime::Audio;
  if (audioLetter) t += voice ? "  in xm : audio\n" : "  in xm : audio\n";
  for (const Knob& k : p.knobs) {
    if (audioLetter && k.letter == p.moving) continue;
    t += "  param p" + std::string(1, k.letter) + " = " + num(k.value) + " [" + num(k.lo) + ".." + num(k.hi) + "]\n";
  }
  t += voice ? "  out y : audio voice\n" : "  out y : audio\n";
  auto letterSrc = [&](uint32_t l) -> std::string {
    const char c = static_cast<char>('A' + l);
    if (c == 'A') return "x";
    if (audioLetter && c == p.moving) return "xm";
    for (const Knob& k : p.knobs)
      if (k.letter == c) return "p" + std::string(1, c);
    die(p.name + ": letter " + std::string(1, c) + " has no knob");
  };
  for (size_t li = 0; li < s->lines.size(); ++li) {
    const doc::MathScriptLine& line = s->lines[li];
    const doc::MathProgram prog = doc::mathExprCompile(line.expr);
    const std::string L = "L" + std::to_string(li);
    std::vector<std::string> sig(prog.nodes.size());
    for (size_t i = 0; i < prog.nodes.size(); ++i) {
      const doc::MathAtom& a = prog.nodes[i];
      const std::string me = L + "_" + std::to_string(i);
      auto in = [&](int32_t k) { return sig[static_cast<size_t>(prog.nodes[static_cast<size_t>(k)].kind == doc::MathAtom::Kind::Output ? -1 : k)]; };
      switch (a.kind) {
        case doc::MathAtom::Kind::Constant: sig[i] = num(a.value); break;
        case doc::MathAtom::Kind::Variable:
          sig[i] = line.reads[a.letter] >= 0 ? "L" + std::to_string(line.reads[a.letter]) : letterSrc(a.letter);
          break;
        case doc::MathAtom::Kind::Tolerance: sig[i] = num(doc::kMathDefaultTolerance); break;
        case doc::MathAtom::Kind::Output: sig[i] = L; break;
        case doc::MathAtom::Kind::SoftClip: {  // modules.cpp softClip
          const std::string x = sig[static_cast<size_t>(a.in[0])];
          t += "  " + me + "c = clip(" + x + ", -1.0, 1.0)\n  " + me + "d = " + x + " - " + me + "c\n";
          t += "  " + me + " = " + me + "c + " + me + "d / (1.0 + abs(" + me + "d))\n";
          sig[i] = me;
          break;
        }
        case doc::MathAtom::Kind::Atom: {
          // (named ports; mux's repeated ports are positional; a Math delay's `max` is unwired: 0, the ring from the
          // constant time)
          const bool positional = a.atom == "mux";
          std::string call = std::string(a.atom) + "(";
          bool first = true;
          for (size_t k = 0; k < a.in.size(); ++k) {
            if (a.in[k] < 0) continue;
            const doc::MathAtom& src = prog.nodes[static_cast<size_t>(a.in[k])];
            const std::string v = src.kind == doc::MathAtom::Kind::Output ? L : sig[static_cast<size_t>(a.in[k])];
            call += (first ? "" : ", ") + (positional ? std::string() : std::string(a.ports[k]) + ": ") + v;
            first = false;
          }
          if (a.atom == "delay_whole") call += ", max: 0.0";
          if (a.atom == "sr") call = "sr";
          else call += ")";
          t += "  " + me + " = " + call + "\n";
          sig[i] = me;
          break;
        }
      }
      (void)in;
    }
    t += "  " + L + " = " + (sig.empty() ? std::string("0.0") : sig.back()) + "\n";
  }
  t += "  y = L" + std::to_string(s->out) + "\n}\n";
  return t;
}

graph::Schedule scheduleOf(const std::string& text, graph::OptimiseOptions oo) {
  auto parsed = graph::parse(text, "math_corpus.pqp");
  if (!parsed) die(parsed.error().message + "\n" + text);
  graph::PatchLibrary lib;
  lib.add(*parsed);
  graph::InferOptions io;
  io.library = &lib;
  auto typed = graph::infer(parsed->patches[0], io);
  if (!typed) die(typed.error().message + "\n" + text);
  oo.sampleRate = kRate;
  auto opt = graph::optimise(std::move(typed.value()), oo);
  if (!opt) die(opt.error().message);
  auto s = graph::schedule(opt.value(), {});
  if (!s) die(s.error().message + "\n" + text);
  if (std::getenv("PQ_MO_DUMP") != nullptr) std::printf("%s\n%s\n", text.c_str(), graph::dump(*s, opt.value()).c_str());
  return std::move(s.value());
}

Feed::Feed(const Program& p, Regime r, uint32_t voices, uint32_t cycle)
    : p_(p), r_(r), voices_(voices), cycle_(cycle), groups_(voices ? (voices + 7) / 8 : 0) {
  x_.resize(static_cast<size_t>(cycle) * kBlock), m_.resize(static_cast<size_t>(cycle) * kBlock);
  knobs_.assign(static_cast<size_t>(cycle) * 26, 0.0f);
  vin_.resize(static_cast<size_t>(cycle) * groups_ * kBlock * 8);
  double base = 0.0;
  for (const Knob& k : p_.knobs)
    if (k.letter == p_.moving) base = k.value;
  for (uint32_t b = 0; b < cycle; ++b) {
    float* x = &x_[static_cast<size_t>(b) * kBlock];
    float* m = &m_[static_cast<size_t>(b) * kBlock];
    float* kn = &knobs_[static_cast<size_t>(b) * 26];
    const double t0 = static_cast<double>(b) * kBlock;
    for (uint32_t f = 0; f < kBlock; ++f) {
      const double t = t0 + f;
      uint32_t h = static_cast<uint32_t>(t) * 2654435761u;
      h ^= h >> 15, h *= 2246822519u, h ^= h >> 13;
      const double noise = static_cast<double>(h) / 4294967296.0 * 2.0 - 1.0;
      x[f] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 220.0 * t / kRate) +
                                0.2 * std::sin(2.0 * std::numbers::pi * 3150.0 * t / kRate) + 0.15 * noise);
      m[f] = static_cast<float>(base * (1.0 + p_.depth * std::sin(2.0 * std::numbers::pi * 2.5 * t / kRate)));
    }
    for (const Knob& k : p_.knobs) kn[k.letter - 'A'] = static_cast<float>(k.value);
    if (r_ == Regime::Moving) kn[p_.moving - 'A'] = static_cast<float>(base * (1.0 + p_.depth * std::sin(0.05 * static_cast<double>(b))));
    for (uint32_t g = 0; g < groups_; ++g)
      for (uint32_t f = 0; f < kBlock; ++f)
        for (uint32_t l = 0; l < 8; ++l)
          vin_[((static_cast<size_t>(b) * groups_ + g) * kBlock + f) * 8 + l] = x[f] * laneGain(g * 8 + l);
  }
}

void Feed::bind(const engine::ImageInterface& io) {
  bound_ = &io;
  paramLetter_.clear();
  for (const graph::ParamSlot& ps : io.params) {
    int32_t letter = -1;
    for (const Knob& k : p_.knobs)
      if (ps.defaultValue == static_cast<float>(k.value) && ps.rangeMin == static_cast<float>(k.lo) && ps.rangeMax == static_cast<float>(k.hi))
        letter = k.letter - 'A';
    if (letter < 0) die(p_.name + ": a param slot matches no knob");
    paramLetter_.push_back(letter);
  }
  params_.assign(io.params.size(), 0.0f);
  gout_.assign(io.globalOut.size(), std::vector<float>(kBlock));
  outP_.clear();
  for (auto& b : gout_) outP_.push_back(b.data());
  inP_.assign(io.globalIn.size(), nullptr);
  sig_.assign(static_cast<size_t>(groups_) * engine::kVoiceSignalCount, std::vector<float>(kBlock * 8, 0.0f));
  vout_.assign(static_cast<size_t>(groups_) * io.voiceOut.size(), std::vector<float>(kBlock * 8));
  sigP_.assign(groups_, {}), vinP_.assign(groups_, {}), voutP_.assign(groups_, {});
  gio_.assign(groups_, {});
  for (uint32_t gi = 0; gi < groups_; ++gi) {
    for (uint32_t s = 0; s < engine::kVoiceSignalCount; ++s) {
      std::vector<float>& b = sig_[gi * engine::kVoiceSignalCount + s];
      for (uint32_t f = 0; f < kBlock; ++f)
        for (uint32_t l = 0; l < 8; ++l) {
          if (s == static_cast<uint32_t>(engine::VoiceSignal::Gate)) b[f * 8 + l] = dsp::boolMask(gi * 8 + l < voices_);
          if (s == static_cast<uint32_t>(engine::VoiceSignal::Hz)) b[f * 8 + l] = 220.0f;
          if (s == static_cast<uint32_t>(engine::VoiceSignal::Velocity)) b[f * 8 + l] = 0.8f;
        }
      sigP_[gi].push_back(b.data());
    }
    vinP_[gi].assign(io.voiceIn.size(), nullptr);
    for (size_t k = 0; k < io.voiceOut.size(); ++k) voutP_[gi].push_back(vout_[gi * io.voiceOut.size() + k].data());
    gio_[gi].laneMask = 0xFF;
    gio_[gi].signals = sigP_[gi].data();
    gio_[gi].in = vinP_[gi].data();
    gio_[gi].numIn = static_cast<uint32_t>(vinP_[gi].size());
    gio_[gi].out = voutP_[gi].data();
    gio_[gi].numOut = static_cast<uint32_t>(voutP_[gi].size());
  }
  vt_.groups = gio_.data();
  vt_.numGroups = groups_;
  ctx_ = {};
  ctx_.frames = kBlock;
  ctx_.in = inP_.data();
  ctx_.numIn = static_cast<uint32_t>(inP_.size());
  ctx_.out = outP_.data();
  ctx_.numOut = static_cast<uint32_t>(outP_.size());
  ctx_.params = params_.data();
  ctx_.numParams = static_cast<uint32_t>(params_.size());
  ctx_.voices = groups_ ? &vt_ : nullptr;
}

void Feed::run(engine::ProgramImage& img, std::vector<float>* out) {
  const engine::ImageInterface& io = img.io();
  if (bound_ != &io) bind(io);
  const uint32_t b = static_cast<uint32_t>(block_ % cycle_);
  const float* kn = &knobs_[static_cast<size_t>(b) * 26];
  for (size_t i = 0; i < params_.size(); ++i) params_[i] = kn[paramLetter_[i]];
  for (size_t i = 0; i < io.globalIn.size(); ++i)  // ordinal 0: x (global programs); the other: the moving letter
    inP_[i] = voices_ == 0 && io.globalIn[i].ordinal == 0 ? &x_[static_cast<size_t>(b) * kBlock] : &m_[static_cast<size_t>(b) * kBlock];
  for (uint32_t gi = 0; gi < groups_; ++gi) {
    for (auto& p : vinP_[gi]) p = &vin_[(static_cast<size_t>(b) * groups_ + gi) * kBlock * 8];
    gio_[gi].startMask = block_ == 0 ? 0xFFu : 0u;
  }
  img.process(ctx_);
  if (out != nullptr) {
    if (voices_ == 0) out->insert(out->end(), gout_[0].begin(), gout_[0].end());
    else
      for (uint32_t f = 0; f < kBlock; ++f) out->push_back(vout_[0][f * 8]);
  }
  ++block_;
}

void Feed::run(Twin& twin, std::vector<float>* out) {
  const uint32_t b = static_cast<uint32_t>(block_ % cycle_);
  const uint32_t nv = voices_ ? voices_ : 1;
  if (tout_.size() != nv) tout_.assign(nv, std::vector<float>(kBlock));
  float* o[64];
  for (uint32_t v = 0; v < nv; ++v) o[v] = tout_[v].data();
  twin.block(&x_[static_cast<size_t>(b) * kBlock], r_ == Regime::Audio ? &m_[static_cast<size_t>(b) * kBlock] : nullptr,
             &knobs_[static_cast<size_t>(b) * 26], kBlock, o);
  if (out != nullptr) out->insert(out->end(), tout_[0].begin(), tout_[0].end());
  ++block_;
}

}  // namespace pq::mo
