#include "band_history.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "pq/core/tap_ring.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/band_dynamics.h"

namespace pq::views::visualizer {

namespace {
constexpr double kColumnTicks = static_cast<double>(dsp::PrintStore::kColumnTicks);
// The most the song goes on within a step (32 frames; at 999 BPM and 44.1 kHz it is an 83rd of a beat). More is a jump.
constexpr double kMostBeats = 1.0 / 16.0;
constexpr double kAheadBeats = 0.5;         // how far the playhead can be ahead of what was read last (a poll and a buffer)
constexpr uint32_t kBeat = 0, kShare = 2;  // the tap's channels (signal_tap: the beat, the note, the signal)
constexpr uint32_t kMost = 1u << 17;       // frames a poll reads at most: 2.7 s at 48 kHz
}  // namespace

BandHistory::Kept* BandHistory::kept(doc::DeviceId band) noexcept {
  for (const auto& k : all_)
    if (k->band.id == band) return k.get();
  return nullptr;
}

void BandHistory::release(Kept& k) {
  if (k.feed != nullptr) k.feed->release(devices::kWantScope);
  k.feed = nullptr;
  k.runs = false, k.column = -1, k.sum = 0.0, k.n = 0;
  k.share = 0.0f;
}

void BandHistory::follow(uint32_t source, const doc::PaintEq* eq) {
  const auto dynamic = [&](const doc::PaintBand& b) { return b.dynamic && b.active && eq->active; };
  if (std::exchange(source_, source) != source) ++stamp_;
  followed_ = 0;
  if (eq != nullptr)
    for (const doc::PaintBand& b : eq->bands)
      if (dynamic(b)) {
        Kept* k = kept(b.id);
        if (k == nullptr) k = all_.emplace_back(std::make_unique<Kept>()).get();
        k->band = b;
        ++followed_;
      }
  for (const auto& k : all_) {
    const bool on = eq != nullptr && std::any_of(eq->bands.begin(), eq->bands.end(), [&](const doc::PaintBand& b) { return b.id == k->band.id && dynamic(b); });
    if (std::exchange(k->followed, on) == on) continue;
    ++stamp_;
    if (!on) release(*k);
  }
}

void BandHistory::clear() {
  for (const auto& k : all_) release(*k);
  all_.clear();
  followed_ = 0;
  ++stamp_;
}

bool BandHistory::poll() {
  bool any = false;
  for (const auto& k : all_) {
    if (!k->followed) continue;
    const float before = k->share;
    if (read(*k)) ++stamp_, any = true;
    any = any || std::fabs(k->share - before) > 1.0f / 512.0f || (k->share == 0.0f) != (before == 0.0f);
  }
  return any;
}

bool BandHistory::read(Kept& k) {
  const std::string path = doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput);
  devices::SpectrumFeed* f = ctx_.analysisFeed(k.band.share, path);
  if (f != k.feed) {  // the first time, or the engine made another tap
    release(k);
    if (f != nullptr) f->acquire(devices::kWantScope);
    k.feed = f;
    bool settled = true;
    if (f != nullptr) k.next = f->scopeEnd(settled);
  }
  if (f == nullptr || f->scopeChannels() != dsp::kSignalTapChannels) return false;
  bool settled = true;
  const uint64_t end = f->scopeEnd(settled);
  const auto late = static_cast<int64_t>(std::llround(f->tap().latency()));  // (below 0: a Track Delay ahead of time)
  const auto last = static_cast<int64_t>(end) - std::max<int64_t>(0, -late);  // the frames whose beat is there already
  auto next = static_cast<int64_t>(k.next);
  if (last - next > kMost) next = last - kMost, k.runs = false;
  if (end + kStep < k.next) next = std::max<int64_t>(0, last), k.runs = false;  // (another ring under the same feed)
  bool changed = false;
  if (last > next) {
    const auto n = static_cast<uint32_t>(last - next);
    beats_.resize(n), shares_.resize(n);
    float* out[dsp::kSignalTapChannels] = {};
    out[kShare] = shares_.data();
    (void)f->scopeRead(static_cast<uint64_t>(next), n, out);
    out[kShare] = nullptr, out[kBeat] = beats_.data();
    const int64_t from = next - late;  // (what lies before the history reads as no clock)
    const auto missing = static_cast<uint32_t>(std::clamp<int64_t>(-from, 0, n));
    std::fill_n(beats_.begin(), missing, std::nanf(""));
    out[kBeat] += missing;
    if (missing < n) (void)f->scopeRead(static_cast<uint64_t>(from + missing), n - missing, out);
    uint32_t i = 0;
    for (; i < n; i += kStep) {
      const float beat = beats_[i], share = std::isfinite(shares_[i]) ? shares_[i] : 0.0f;
      k.share = share;
      const double way = static_cast<double>(beat) - k.beat;
      const bool on = k.runs && way > 0.0 && way < kMostBeats;
      const bool clock = std::isfinite(beat);
      const auto column = clock ? static_cast<int64_t>(std::floor(static_cast<double>(beat) * static_cast<double>(kPpq) / kColumnTicks)) : int64_t{-1};
      // A run starts with its second reading: whether the song goes on is seen by then. (The first one, at a loop's start, is
      // a 32nd of a column.)
      if (!on || column != k.column) {
        const int64_t was = k.column;
        changed = close(k, was) || changed;
        k.column = on ? column : -1;
        k.sum = 0.0, k.n = 0;
        // (a tempo at which the song passes more than a column a step)
        if (on && was >= 0 && column > was + 1) {
          k.sum = static_cast<double>(share), k.n = 1;
          changed = close(k, was + 1) || changed;
          k.sum = 0.0, k.n = 0;
        }
      }
      if (on && column >= 0) k.sum += static_cast<double>(share), ++k.n;
      k.runs = clock;
      k.beat = clock ? static_cast<double>(beat) : 0.0;
    }
    k.next = static_cast<uint64_t>(next) + i;  // (the next reading a step after the last one, also when it is not there yet)
    changed = close(k, k.column) || changed;   // what there is of the open one
  }
  return changed;
}

bool BandHistory::close(Kept& k, int64_t from) {
  if (k.n == 0 || k.column < 0) return false;
  bool changed = false;
  for (int64_t c = std::max<int64_t>(0, from); c <= k.column; ++c) {
    const double gain = k.band.gain.at((static_cast<double>(c) + 0.5) * kColumnTicks);
    const double db = dsp::bandDynamicsGainDb(k.sum / k.n, gain);
    const auto v = static_cast<int8_t>(std::clamp<long>(std::lround(db * kPerDb), -127, 127));
    const auto chunk = static_cast<size_t>(c / kChunk);
    if (k.columns.size() <= chunk) k.columns.resize(chunk + 1);
    if (!k.columns[chunk]) k.columns[chunk] = std::make_unique<std::array<int8_t, kChunk>>(), k.columns[chunk]->fill(kUnknown);
    int8_t& at = (*k.columns[chunk])[static_cast<size_t>(c % kChunk)];
    changed = changed || at != v;
    at = v;
  }
  return changed;
}

float BandHistory::now(doc::DeviceId band) const noexcept {
  for (const auto& k : all_)
    if (k->band.id == band && k->followed)
      return static_cast<float>(dsp::bandDynamicsGainDb(k->share, k->band.gain.at(k->runs ? k->beat * static_cast<double>(kPpq) : 0.0)));
  return 0.0f;
}

size_t BandHistory::at(uint32_t source, double tick, std::span<BandMove> out) const {
  if (source != source_ || followed_ == 0 || !(tick >= 0.0)) return 0;
  const auto c = static_cast<size_t>(tick / kColumnTicks);
  const bool playing = ctx_.transport().playhead().playing;
  size_t n = 0;
  for (const auto& k : all_) {
    if (!k->followed || n == out.size()) continue;
    // The playhead moves on between two readings: there the band does what it did last, not what it did in the pass before.
    if (const double ahead = tick / static_cast<double>(kPpq) - k->beat; playing && k->runs && ahead > 0.0 && ahead < kAheadBeats) {
      if (const float db = now(k->band.id); std::fabs(db) >= 0.5f / static_cast<float>(kPerDb)) out[n++] = {k->band.id, db};
      continue;
    }
    if (c / kChunk >= k->columns.size() || !k->columns[c / kChunk]) continue;
    const int8_t v = (*k->columns[c / kChunk])[c % kChunk];
    if (v != kUnknown && v != 0) out[n++] = {k->band.id, static_cast<float>(v / kPerDb)};
  }
  return n;
}

}  // namespace pq::views::visualizer
