#pragma once

// VS.12: sounds that are added up for the tests of the summed Visualizer: signals of any length instead of the fixture's phrases,
// printed as the app's worker does it, from real spectra: a sum is analysed as a sum, never put together from prints.

#include <cmath>
#include <functional>
#include <vector>

#include "pq/dsp/chain_fit.h"
#include "visualizer_fixture.h"

namespace pq::views::vtest {

struct Signal {
  std::vector<float> l, r;
  explicit Signal(double beats) : l(static_cast<size_t>(beats * static_cast<double>(kPpq) / kTicksPerFrame)), r(l.size()) {}
  size_t size() const noexcept { return l.size(); }
  // f(seconds), the same on both sides.
  Signal& add(const std::function<double(double)>& f) {
    for (size_t i = 0; i < l.size(); ++i) {
      const auto v = static_cast<float>(f(static_cast<double>(i) / kRate));
      l[i] += v, r[i] += v;
    }
    return *this;
  }
  Signal& mix(const Signal& s, float g = 1.0f) {
    for (size_t i = 0; i < std::min(l.size(), s.l.size()); ++i) l[i] += g * s.l[i], r[i] += g * s.r[i];
    return *this;
  }
};
inline std::function<double(double)> sine(double hz, double amp, double phase = 0.0) {
  return [=](double t) { return amp * std::sin(kTau * hz * t + phase); };
}

// The PrintStore row a frequency is in.
inline double rowOf(double hz) { return static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))); }

inline dsp::SourceKernel& kernelOf() {
  static dsp::SourceKernel k(kRate);
  return k;
}

inline void write(dsp::PrintStore& store, uint32_t source, uint32_t revision, const dsp::SourceColumn& c, double end) {
  const double a = std::max(0.0, (c.centre - 0.5 * c.frames) * kTicksPerFrame), b = std::min(end, (c.centre + 0.5 * c.frames) * kTicksPerFrame);
  if (b > a) store.write(source, a, b, revision, c);
}

// Prints `s` from the song's start on. `spectra`: its windows' as well.
inline void print(dsp::PrintStore& store, uint32_t source, uint32_t revision, const Signal& s, dsp::SpectraQueue* spectra = nullptr) {
  dsp::SourceAnalyzer x(kernelOf(), 0.0);
  x.keep(spectra);
  const double end = static_cast<double>(s.size()) * kTicksPerFrame;
  const auto sink = [&](const dsp::SourceColumn& c) { write(store, source, revision, c, end); };
  x.push(s.l.data(), s.r.data(), static_cast<uint32_t>(s.size()), sink);
  x.pushSilence(kernelOf().delayFrames() + kernelOf().hopFrames(), sink);
  store.flush(source);
}

// Prints all there is of a chain: what goes in, what comes out, and what the fit makes of the two.
inline void print(dsp::PrintStore& store, const VisualizerChain& c, const Signal& before, const Signal& after) {
  dsp::SpectraQueue in, out;
  print(store, c.before, c.beforeRevision, before, &in);
  print(store, c.after, c.afterRevision, after, &out);
  dsp::ChainFit fit(kernelOf());
  dsp::SourceSpectra left;
  dsp::SourceAnalyzer rest(kernelOf(), 0.0);
  std::vector<float> gain(dsp::SourceColumn::kRows);
  dsp::SourceColumn g;
  g.frames = kernelOf().hopFrames();
  const double end = static_cast<double>(before.size()) * kTicksPerFrame;
  const float unit = std::pow(10.0f, 0.1f * VisualizerChain::kGainDb);
  std::vector<dsp::SourceColumn> columns;
  dsp::SourceAnalyzer whole(kernelOf(), 0.0);
  const auto keep = [&](const dsp::SourceColumn& x) { columns.push_back(x); };
  whole.push(after.l.data(), after.r.data(), static_cast<uint32_t>(after.size()), keep);
  whole.pushSilence(kernelOf().delayFrames() + kernelOf().hopFrames(), keep);
  size_t k = 0;
  while (!in.empty() && !out.empty()) {
    g.centre = in.front().centre, g.silent = false;
    fit.step(in.front(), out.front(), left, gain.data());
    in.pop(), out.pop();
    for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) g.power[r] = gain[r] * unit;
    write(store, c.gain, c.afterRevision, g, end);
    rest.pushSpectra(left, [&](const dsp::SourceColumn& x) {
      dsp::SourceColumn y = x;
      while (k < columns.size() && columns[k].centre < x.centre - 0.5) ++k;
      if (!x.silent && k < columns.size()) fit.settle(columns[k].power.data(), y);
      write(store, c.added, c.afterRevision, y, end);
    });
  }
  store.flush(c.gain), store.flush(c.added);
}

}  // namespace pq::views::vtest
