#pragma once

// VS.2: a VisualizerPort for tests, and a small song to look at: synthesised tracks (drums, bass, pad, keys, lead, a voice,
// a wide texture, a reverb-like tail), analysed by the real dsp::SourceAnalyzer and printed on the song's time as the app's
// worker will do it. The instruments are played once (8 bars at 120 BPM) and kept for the test run; a song places their
// bars where it wants them.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "pq/core/time.h"
#include "pq/dsp/print_store.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/views/visualizer_port.h"

namespace pq::views::vtest {

// A column as SourceAnalyzer::newest() gives it of a sound that lasts: the power around each width cell.
inline dsp::SourceColumn steady(dsp::SourceColumn c) {
  constexpr uint32_t W = dsp::SourceColumn::kWidthCells, R = dsp::SourceColumn::kWidthRows;
  std::array<float, W + 2> cell{};
  for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) cell[1 + r / R] += c.power[r];
  for (uint32_t w = 0; w < W; ++w) c.heard[w] = cell[w + 1] + 0.5f * (cell[w] + cell[w + 2]);
  return c;
}

class TestVisualizerPort final : public VisualizerPort {
public:
  TestVisualizerPort() = default;
  explicit TestVisualizerPort(const dsp::PrintStore::Config& c) : store(c) {}
  std::vector<VisualizerSource> list;
  dsp::PrintStore store;
  bool looking = false;
  int looks = 0;  // how often it was switched
  void look(bool on) override {
    looking = on, ++looks;
    if (!on) addedAlone = {};  // (as the service)
  }
  doc::TrackId addedAlone;  // VS.52: only what this chain adds is heard
  void hearAdded(doc::TrackId container) override { addedAlone = container; }
  doc::TrackId addedHeard() const override { return addedAlone; }
  std::span<const VisualizerSource> sources() override { return list; }
  dsp::PrintStore& prints() override { return store; }
  std::map<uint32_t, dsp::SourceColumn> live;  // newest(): what each source sounds like now (none: silent)
  int asked = 0;  // newest() calls
  const dsp::SourceColumn* newest(uint32_t source) override {
    ++asked;
    const auto it = live.find(source);
    return it != live.end() && !it->second.silent ? &it->second : nullptr;
  }
  // VS.12: the chains there are, by their track; which were asked for, and with what is after them (chainsAsked's second).
  std::map<uint32_t, VisualizerChain> chains;
  std::map<uint32_t, bool> chainsAsked;
  const VisualizerChain* chain(doc::TrackId container, bool after) override {
    const auto it = chains.find(container.value);
    if (it == chains.end()) return nullptr;
    chainsAsked[container.value] = chainsAsked[container.value] || after;
    return &it->second;
  }
  doc::TrackId shown;  // shows()
  bool shownAfter = false;
  void shows(doc::TrackId container, bool after) override { shown = container, shownAfter = after; }
  VisualizerSource* byName(std::string_view n) {
    for (VisualizerSource& s : list)
      if (s.name == n) return &s;
    return nullptr;
  }
};

// ---- the instruments -------------------------------------------------------------------------------------------------------

inline constexpr double kRate = 48000.0, kBpm = 120.0, kTau = 6.283185307179586;
inline constexpr int kPhraseBars = 8;
inline constexpr double kBarSec = 2.0;
inline constexpr auto kPhrase = static_cast<size_t>(kPhraseBars * kBarSec * kRate);

struct Sound {
  std::vector<float> l = std::vector<float>(kPhrase), r = std::vector<float>(kPhrase);
  void add(size_t i, double v, double pan) {
    if (i >= l.size()) return;
    l[i] += static_cast<float>(v * std::cos((pan + 1.0) * kTau / 8.0));
    r[i] += static_cast<float>(v * std::sin((pan + 1.0) * kTau / 8.0));
  }
  void mix(const Sound& s, double g) {
    for (size_t i = 0; i < l.size(); ++i) l[i] += static_cast<float>(g) * s.l[i], r[i] += static_cast<float>(g) * s.r[i];
  }
};

// One period of a tone with the given partials.
struct Cycle {
  std::array<float, 2049> t{};
  template <class Amp>
  Cycle(double hz, Amp&& amp, uint32_t seed = 1) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> phase(0.0, kTau);
    const int n = std::min(320, static_cast<int>(19000.0 / hz));
    for (int h = 1; h <= n; ++h) {
      const double a = amp(h, h * hz), p = phase(rng);
      if (a < 1e-6) continue;
      // (a rotation instead of 2048 sines)
      const double c = std::cos(kTau * h / 2048.0), s = std::sin(kTau * h / 2048.0);
      double x = std::cos(p), y = std::sin(p);
      for (float& v : t) {
        v += static_cast<float>(a * y);
        const double nx = x * c - y * s;
        y = x * s + y * c;
        x = nx;
      }
    }
  }
  double at(double ph) const {
    const double x = (ph - std::floor(ph)) * 2048.0;
    const auto i = static_cast<size_t>(x);
    return t[i] + (x - static_cast<double>(i)) * (t[i + 1] - t[i]);
  }
};

inline double midiHz(double m) { return 440.0 * std::exp2((m - 69.0) / 12.0); }

inline const Sound& instrument(const std::string& name) {
  static std::map<std::string, Sound> made;
  if (const auto it = made.find(name); it != made.end()) return it->second;
  Sound& s = made[name];
  std::mt19937 rng(7);
  std::uniform_real_distribution<double> u(-1.0, 1.0);
  const double beat = 60.0 / kBpm;
  const auto at = [](double sec) { return static_cast<size_t>(sec * kRate); };
  // A note from two cycles, the second fading into the first (a filter closing).
  auto note = [&](double t0, double len, double hz, const Cycle& dark, const Cycle& bright, double g, double pan, auto&& env, auto&& open, double vib = 0.0) {
    double ph = u(rng);
    const size_t n = at(len), i0 = at(t0);
    for (size_t i = 0; i < n && i0 + i < kPhrase; ++i) {
      const double t = static_cast<double>(i) / kRate, o = open(t);
      ph += hz * (1.0 + vib * std::sin(kTau * 5.4 * t) * std::min(1.0, t / 0.25)) / kRate;
      s.add(i0 + i, g * env(t) * (dark.at(ph) * (1.0 - o) + bright.at(ph) * o), pan);
    }
  };
  static constexpr int kRoots[8] = {33, 33, 29, 31, 33, 36, 29, 31};  // A A F G A C F G
  static constexpr int kChords[8][4] = {{57, 60, 64, 67}, {57, 60, 64, 71}, {53, 57, 60, 64}, {55, 59, 62, 66}, {57, 60, 64, 67}, {55, 60, 64, 67}, {53, 57, 60, 69}, {55, 59, 62, 67}};
  if (name == "Tones") {  // three of them, −30 dB each
    for (size_t i = 0; i < kPhrase; ++i)
      for (const double hz : {100.0, 1000.0, 10000.0}) {
        const double v = 0.0316227766 * std::sin(kTau * hz * static_cast<double>(i) / kRate);
        s.l[i] += static_cast<float>(v), s.r[i] += static_cast<float>(v);
      }
  } else if (name == "Pink") {  // the same power in every octave from 20 Hz up (Kellet's filter)
    double b[6] = {};
    for (size_t i = 0; i < kPhrase; ++i) {
      const double x = u(rng);
      b[0] = 0.99886 * b[0] + 0.0555179 * x, b[1] = 0.99332 * b[1] + 0.0750759 * x, b[2] = 0.96900 * b[2] + 0.1538520 * x;
      b[3] = 0.86650 * b[3] + 0.3104856 * x, b[4] = 0.55000 * b[4] + 0.5329522 * x, b[5] = -0.7616 * b[5] - 0.0168980 * x;
      const auto v = static_cast<float>(0.05 * (b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + 0.5362 * x));
      s.l[i] = s.r[i] = v;
    }
  } else if (name == "Kick") {
    for (int b = 0; b < kPhraseBars * 4; ++b) {
      if (b == 31) continue;
      double ph = 0.0;
      for (size_t i = 0; i < at(0.42); ++i) {
        const double t = static_cast<double>(i) / kRate;
        ph += kTau * (47.0 + 210.0 * std::exp(-t * 38.0)) / kRate;
        s.add(at(b * beat) + i, 0.8 * std::exp(-t * 7.5) * std::sin(ph) + 0.22 * std::exp(-t * 320.0) * u(rng), 0.0);
      }
    }
  } else if (name == "Snare") {
    for (int b = 1; b < kPhraseBars * 4; b += 2)
      for (const double off : {0.0, b == 31 ? 0.25 : -1.0, b == 31 ? 0.375 : -1.0}) {
        if (off < 0.0) continue;
        double low = 0.0;
        for (size_t i = 0; i < at(0.3); ++i) {
          const double t = static_cast<double>(i) / kRate, x = u(rng);
          low += 0.12 * (x - low);
          s.add(at((b + off) * beat) + i, 0.35 * std::exp(-t * 16.0) * (x - low) * 0.7 + 0.35 * std::exp(-t * 24.0) * std::sin(kTau * (185.0 * t + 1.2 * (1.0 - std::exp(-t * 60.0)))), 0.05);
        }
      }
  } else if (name == "Hats") {
    for (int e = 0; e < kPhraseBars * 8; ++e) {
      const bool openHat = e % 8 == 7;
      double a = 0.0, b = 0.0;
      for (size_t i = 0; i < at(openHat ? 0.24 : 0.09); ++i) {
        const double t = static_cast<double>(i) / kRate, x = u(rng);
        a += 0.62 * (x - a);
        b += 0.62 * (x - a - b);
        s.add(at((e * 0.5 + (e % 2 != 0 ? 0.06 : 0.0)) * beat) + i, (e % 2 != 0 ? 0.24 : 0.13) * std::exp(-t * (openHat ? 14.0 : 60.0)) * (x - a - b), -0.25);
      }
    }
  } else if (name == "Bass") {
    for (int b = 0; b < kPhraseBars; ++b)
      for (const double e : {0.0, 0.75, 1.5, 2.5, 3.0, 3.5}) {
        const double hz = midiHz(kRoots[b] + (e == 3.5 ? 12 : 0)), len = (e == 0.75 || e == 1.5 ? 0.6 : 0.42) * beat;
        const Cycle dark(hz, [](int h, double f) { return std::exp(-f / 160.0) / h; }), bright(hz, [](int h, double f) { return 1.0 / h / (1.0 + std::pow(f / 1500.0, 3.0)); }, 1);
        note((b * 4 + e) * beat, len, hz, dark, bright, 0.42, 0.0, [&](double t) { return std::min({1.0, t / 0.004, (len - t) / 0.03}); }, [](double t) { return std::exp(-t * 9.0); });
      }
  } else if (name == "Pad") {
    for (int b = 0; b < kPhraseBars; ++b)
      for (const int m : kChords[b])
        for (const double side : {-0.85, 0.85}) {
          const double hz = midiHz(m) * (1.0 + 0.0023 * side), len = 4.0 * beat, x = static_cast<double>(b) / kPhraseBars;
          const double cut = 700.0 + 3800.0 * x;
          const Cycle dark(hz, [&](int h, double f) { return 1.0 / h / (1.0 + std::pow(f / cut, 4.0)); }, static_cast<uint32_t>(m)), bright(hz, [&](int h, double f) { return 1.0 / h / (1.0 + std::pow(f / (1.6 * cut), 4.0)); }, static_cast<uint32_t>(m));
          note(b * 4 * beat, len, hz, dark, bright, 0.035, side, [&](double t) { return std::min({1.0, t / 0.35, (len - t) / 0.2}); }, [&](double t) { return t / len; });
        }
  } else if (name == "Keys") {
    for (int b = 0; b < kPhraseBars; ++b)
      for (int e = 0; e < 16; ++e) {
        if ((e * 5) % 8 > 4) continue;
        const double hz = midiHz(kChords[b][(e * 3) % 4] + 12 + (e % 5 == 0 ? 12 : 0)), len = 0.34;
        const Cycle c(hz, [](int h, double f) { return (h % 2 == 1 ? 1.0 : 0.25) / (h * h) * (1.0 + (f > 2500.0 && f < 4500.0 ? 1.2 : 0.0)); });
        note((b * 4 + e * 0.25) * beat, len, hz, c, c, 0.12 + 0.05 * (e % 4 == 0), (e % 2 != 0 ? 0.45 : -0.45), [&](double t) { return std::min({1.0, t / 0.002, (len - t) / 0.02}) * std::exp(-t * 7.0); }, [](double) { return 0.0; });
      }
  } else if (name == "Lead") {
    static constexpr int kMelody[32] = {76, 0, 79, 81, 83, 0, 81, 79, 77, 76, 0, 72, 74, 0, 76, 0, 81, 0, 83, 84, 88, 86, 84, 0, 84, 81, 0, 77, 79, 0, 0, 0};
    for (int e = 0; e < 32; ++e) {
      if (kMelody[e] == 0) continue;
      const double hz = midiHz(kMelody[e] - 12), len = (e + 1 < 32 && kMelody[e + 1] == 0 ? 1.85 : 0.95) * beat;
      const Cycle dark(hz, [](int h, double f) { return 1.0 / h / (1.0 + std::pow(f / 1800.0, 2.0)); }), bright(hz, [](int h, double f) { return 1.0 / h / (1.0 + std::pow(f / 7000.0, 2.0)); });
      note(e * beat, len, hz, dark, bright, 0.13, 0.15, [&](double t) { return std::min({1.0, t / 0.02, (len - t) / 0.08}) * (0.6 + 0.4 * std::exp(-t * 3.0)); }, [](double t) { return 0.25 + 0.6 * std::exp(-t * 4.0); }, 0.006);
    }
  } else if (name == "Vocal" || name == "Double") {
    const double detune = name == "Double" ? 1.006 : 1.0, late = name == "Double" ? 0.018 : 0.0;
    struct Vowel {
      double f[4];
    };
    static constexpr Vowel kVowels[4] = {{{730, 1090, 2440, 3400}}, {{530, 1840, 2480, 3500}}, {{570, 840, 2410, 3300}}, {{300, 2240, 3010, 3700}}};
    auto formants = [](const Vowel& v) {
      return [&v](int h, double f) {
        double a = 0.012;
        static constexpr double g[4] = {1.0, 0.7, 0.35, 0.2}, w[4] = {90, 120, 190, 260};
        for (int k = 0; k < 4; ++k) a += g[k] * std::exp(-0.5 * std::pow((f - v.f[k]) / w[k], 2.0));
        return a / std::pow(h, 0.55) * (f < 9000.0 ? 1.0 : 0.1);
      };
    };
    struct Syllable {
      double at, len;
      int note, vowel;
    };
    static constexpr Syllable kLine[] = {{0.5, 0.9, 64, 0}, {1.5, 0.45, 67, 1}, {2.0, 1.6, 69, 2}, {4.5, 0.45, 67, 3}, {5.0, 0.45, 64, 1}, {5.5, 2.0, 62, 0}, {8.5, 0.9, 60, 2}, {9.5, 0.45, 64, 1}, {10.0, 2.4, 65, 0}, {13.0, 0.45, 62, 3}, {13.5, 2.2, 59, 1},
                                         {16.5, 0.9, 64, 0}, {17.5, 0.45, 67, 1}, {18.0, 1.7, 72, 0}, {20.5, 0.9, 71, 3}, {21.5, 2.2, 67, 1}, {24.5, 0.45, 69, 2}, {25.0, 0.45, 67, 1}, {25.5, 2.3, 64, 0}, {28.5, 3.2, 62, 2}};
    double air = 0.0;
    for (const Syllable& y : kLine) {
      const double hz = midiHz(y.note) * detune, len = y.len * beat;
      const Cycle a(hz, formants(kVowels[y.vowel]), 3), b(hz, formants(kVowels[(y.vowel + 1) % 4]), 3);
      note(y.at * beat + late, len, hz, a, b, 0.14, name == "Double" ? 0.5 : 0.0, [&](double t) { return std::min({1.0, t / 0.05, (len - t) / 0.09}); }, [&](double t) { return 0.7 * t / len; }, 0.012);
      // A consonant before it: a hiss.
      for (size_t i = 0; i < at(0.09); ++i) {
        const double t = static_cast<double>(i) / kRate, x = u(rng);
        air += 0.55 * (x - air);
        const double start = y.at * beat + late - 0.07;
        if (start > 0.0) s.add(at(start) + i, 0.055 * std::sin(kTau * 0.5 * t / 0.09) * (x - air), 0.0);
      }
    }
  } else if (name == "Texture") {
    // A wide noise band that sweeps up over the phrase, different on each side.
    double xl = 0, yl = 0, xr = 0, yr = 0;
    for (size_t i = 0; i < kPhrase; ++i) {
      const double x = static_cast<double>(i) / static_cast<double>(kPhrase), f = 500.0 * std::pow(14.0, 0.5 - 0.5 * std::cos(kTau * x));
      const double w = 2.0 * std::sin(0.5 * kTau * f / kRate), q = 0.35;
      auto band = [&](double in, double& lo, double& bp) {
        lo += w * bp;
        bp += w * (in - lo - q * bp);
        return bp;
      };
      s.l[i] += static_cast<float>(0.035 * band(u(rng), xl, yl));
      s.r[i] += static_cast<float>(0.035 * band(u(rng), xr, yr));
    }
  } else if (name == "Reverb") {
    // Keys and Vocal through a cloud of decaying echoes.
    const Sound &a = instrument("Keys"), &b = instrument("Vocal");
    Sound& out = made["Reverb"];
    std::array<std::vector<float>, 6> line;
    std::array<size_t, 6> pos{};
    static constexpr size_t kLen[6] = {4799, 5987, 7103, 8311, 9203, 10501};
    std::array<double, 6> damp{};
    for (int k = 0; k < 6; ++k) line[static_cast<size_t>(k)].assign(kLen[k], 0.0f);
    for (size_t i = 0; i < kPhrase; ++i) {
      double sum = 0.0;
      std::array<double, 6> v{};
      for (size_t k = 0; k < 6; ++k) damp[k] += 0.4 * (line[k][pos[k]] - damp[k]), v[k] = damp[k], sum += v[k];
      const double in = 0.25 * (a.l[i] + a.r[i] + b.l[i] + b.r[i]);
      for (size_t k = 0; k < 6; ++k) {
        line[k][pos[k]] = static_cast<float>(in + 0.86 * (v[k] - sum / 3.0));
        pos[k] = (pos[k] + 1) % kLen[k];
      }
      out.l[i] = static_cast<float>(0.16 * (v[0] - v[2] + v[4])), out.r[i] = static_cast<float>(0.16 * (v[1] - v[3] + v[5]));
    }
    return out;
  } else if (name == "Drums") {
    Sound sum;
    for (const char* n : {"Kick", "Snare", "Hats"}) sum.mix(instrument(n), 1.0);
    return made["Drums"] = std::move(sum);
  } else if (name == "Vocals") {
    Sound sum;
    for (const char* n : {"Vocal", "Double"}) sum.mix(instrument(n), n == std::string("Double") ? 0.5 : 1.0);
    return made["Vocals"] = std::move(sum);
  } else {
    FAIL("no instrument " << name);
  }
  return made[name];
}

// What the analyser makes of it: a phrase that loops, so its columns can follow each other anywhere.
struct Analysed {
  std::vector<dsp::SourceColumn> columns;  // column i is centred on i · hop frames of the phrase
  double hop = 512.0;
};
inline const Analysed& analysed(const std::string& name) {
  static std::map<std::string, Analysed> made;
  if (const auto it = made.find(name); it != made.end()) return it->second;
  const Sound& s = instrument(name);
  Analysed& a = made[name];
  static dsp::SourceKernel kernel(kRate);
  a.hop = kernel.hopFrames();
  const auto n = static_cast<int64_t>(static_cast<double>(kPhrase) / a.hop);
  a.columns.resize(static_cast<size_t>(n));
  const size_t before = static_cast<size_t>(16 * a.hop), after = kernel.delayFrames() + static_cast<size_t>(2 * a.hop);
  dsp::SourceAnalyzer x(kernel, -static_cast<double>(before));
  auto sink = [&](const dsp::SourceColumn& c) {
    const auto i = static_cast<int64_t>(std::llround(c.centre / a.hop));
    if (i >= 0 && i < n) a.columns[static_cast<size_t>(i)] = steady(c);
  };
  x.push(s.l.data() + (kPhrase - before), s.r.data() + (kPhrase - before), static_cast<uint32_t>(before), sink);
  x.push(s.l.data(), s.r.data(), static_cast<uint32_t>(kPhrase), sink);
  x.push(s.l.data(), s.r.data(), static_cast<uint32_t>(after), sink);
  return a;
}

inline constexpr double kTicksPerFrame = kBpm / 60.0 * static_cast<double>(kPpq) / kRate;

// Prints beats [from, to) of the song for `source`: the instrument's phrase (which starts at song beat 0 and repeats), or
// silence. `shift`: rows up (another register for the scenes with many sources).
inline void print(dsp::PrintStore& store, uint32_t source, uint32_t revision, const std::string& name, double from, double to, bool sounds = true, int shift = 0, float gain = 1.0f) {
  static const dsp::SourceColumn kSilent{};
  const Analysed& a = analysed(name);
  const double step = a.hop * kTicksPerFrame;  // ticks per analysed column
  const auto i0 = static_cast<int64_t>(std::floor(from * static_cast<double>(kPpq) / step)), i1 = static_cast<int64_t>(std::ceil(to * static_cast<double>(kPpq) / step));
  dsp::SourceColumn moved;
  for (int64_t i = i0; i < i1; ++i) {
    const double t0 = std::max((static_cast<double>(i) - 0.5) * step, from * static_cast<double>(kPpq));
    const double t1 = std::min((static_cast<double>(i) + 0.5) * step, to * static_cast<double>(kPpq));
    if (!(t1 > t0)) continue;
    const dsp::SourceColumn* c = sounds ? &a.columns[static_cast<size_t>(i % static_cast<int64_t>(a.columns.size()))] : &kSilent;
    if (sounds && (shift != 0 || gain != 1.0f) && !c->silent) {
      moved = *c;
      for (int r = 0; r < static_cast<int>(dsp::SourceColumn::kRows); ++r) {
        const int from2 = r - shift;
        const bool in = from2 >= 0 && from2 < static_cast<int>(dsp::SourceColumn::kRows);
        moved.power[static_cast<size_t>(r)] = in ? gain * c->power[static_cast<size_t>(from2)] : 0.0f;
        moved.side[static_cast<size_t>(r)] = in ? gain * c->side[static_cast<size_t>(from2)] : 0.0f;
      }
      c = &moved;
    }
    store.write(source, t0, t1, revision, *c);
  }
  store.flush(source);
}

}  // namespace pq::views::vtest
