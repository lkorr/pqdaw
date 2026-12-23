#include "print_lift.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>

#include "pq/core/time.h"
#include "print_picture.h"

namespace pq::views::visualizer {

using dsp::PrintStore;

namespace {

constexpr int kBins = 256 + 64;  // a level's byte and up to ±32 of tilt

class Flat final : public RowGain {
public:
  explicit Flat(int db) noexcept { factor_.fill(std::pow(10.0f, 0.1f * static_cast<float>(db))); }
  const float* still() const noexcept override { return factor_.data(); }
  uint32_t over(double, double, float* out) const noexcept override {
    std::copy(factor_.begin(), factor_.end(), out);
    return 1;
  }

private:
  alignas(32) std::array<float, kRows> factor_;
};

// The tilt of each row in the store's steps, 32 on.
std::array<uint8_t, kRows> tilts() noexcept {
  std::array<uint8_t, kRows> t;
  for (uint32_t r = 0; r < kRows; ++r)
    t[r] = static_cast<uint8_t>(std::clamp(32.0f + kTiltDb * std::log2(dsp::sourceRowHz(static_cast<float>(r)) / 1000.0f) / PrintStore::kDbStep + 0.5f, 0.0f, 63.0f));
  return t;
}

// The last level of each row that is as good as black (15 % of the brightness), of what is drawn `lift` dB louder.
std::array<uint8_t, kRows> dark(float lift) noexcept {
  std::array<uint8_t, kRows> t;
  for (uint32_t r = 0; r < kRows; ++r) {
    const float hz = dsp::sourceRowHz(static_cast<float>(r)), floor = floorDbAt(hz);
    const float db = floor + 0.15f * (kCeilDb - floor) - kTiltDb * std::log2(hz / 1000.0f) - lift;
    t[r] = static_cast<uint8_t>(std::clamp((db - PrintStore::kDbFloor) / PrintStore::kDbStep + 1.0f, 0.0f, 255.0f));
  }
  return t;
}

}  // namespace

void PrintLift::show(std::optional<uint32_t> source, uint32_t whole) noexcept {
  if (source == source_ && whole == whole_) return;
  source_ = source, whole_ = whole;
  state_ = State::Unknown;
  others_ = 0;
  db_ = aim_ = 0;
  way_ = 0.0;
}

bool PrintLift::look(PrintStore& store, double t0, double t1, bool playing) {
  if (!source_ || !(t1 > t0)) return false;
  constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
  const auto c0 = static_cast<int64_t>(std::max(0.0, std::floor((2.0 * t0 - t1) / kColumn))), c1 = static_cast<int64_t>(std::ceil(t1 / kColumn));
  static const std::array<uint8_t, kRows> kTilt = tilts();
  static const std::array<uint8_t, kRows> kDark = dark(kMostDb), kDarkAll = dark(0.0f);
  std::array<uint32_t, kBins> count{};
  std::array<uint32_t, kStretches> lit{}, sounds{};  // cells: of it, of all that is there
  double heard = 0.0;  // columns of the finest grid something is in
  const auto each = [&](uint32_t source, const std::array<uint8_t, kRows>& black, std::array<uint32_t, kStretches>& out, auto&& column) {
    store.view(false).blocks(source, c0, c1, 0, [&](const PrintStore::Block& b) {
      if (!b.cells) return;
      const int64_t wide = PrintStore::span(b.level), step = std::max<int64_t>(1, (c1 - c0) / wide / kColumns);
      for (int64_t k = std::max<int64_t>(0, (c0 - b.column) / wide); k < b.columns && b.column + k * wide < c1; k += step) {
        const uint8_t* v = b.levels + static_cast<size_t>(k) * kRows;
        uint32_t n = 0;
        for (uint32_t r = 0; r < kRows; ++r) n += v[r] > black[r] ? 1u : 0u;
        const auto in = static_cast<size_t>(std::clamp<int64_t>((b.column + k * wide - c0) * kStretches / (c1 - c0), 0, kStretches - 1));
        out[in] += n;
        column(v, n, static_cast<double>(step * wide), in);
      }
    });
  };
  each(whole_, kDarkAll, sounds, [&](const uint8_t*, uint32_t n, double wide, size_t) { heard += n != 0 ? wide : 0.0; });
  // The rows that are lit (or one beside them) in every column of a stretch so far.
  std::array<uint8_t, kRows + 2> now{}, held{};
  size_t stretch = kStretches;
  uint32_t columns = 0;
  bool stays = false;
  const auto close = [&] {
    if (columns >= 8) stays = stays || std::find(held.begin() + 1, held.end() - 1, uint8_t{1}) != held.end() - 1;
  };
  each(*source_, kDark, lit, [&](const uint8_t* v, uint32_t n, double wide, size_t in) {
    if (in != stretch) close(), stretch = in, columns = 0, held.fill(1);
    ++columns;
    for (uint32_t r = 0; r < kRows; ++r) now[r + 1] = v[r] > kDark[r] ? uint8_t{1} : uint8_t{0};
    for (uint32_t r = 1; r <= kRows; ++r) held[r] = static_cast<uint8_t>(held[r] & (now[r - 1] | now[r] | now[r + 1]));
    if (n == 0) return;
    for (uint32_t r = 0; r < kRows; ++r) ++count[size_t{v[r]} + (v[r] != 0 ? kTilt[r] : 0u)];
    heard += wide;  // (a tail after the sound: hardly anything else is there)
  });
  close();
  if (heard == 0.0 || (playing && heard * kColumn < std::min(kEnoughBeats * static_cast<double>(kPpq), 0.25 * (t1 - t0)))) return false;
  // A stretch with next to nothing in it says nothing.
  const auto few = static_cast<uint32_t>(0.02 * static_cast<double>(kRows) * static_cast<double>(std::min(2 * kColumns, c1 - c0)) / static_cast<double>(kStretches)) + 1;
  float most = 0.0f;
  for (size_t i = 0; i < lit.size(); ++i) most = std::max(most, static_cast<float>(lit[i]) / static_cast<float>(std::max({lit[i], sounds[i], few})));
  const State was = state_;
  state_ = stays || most >= (was == State::There ? kGone : kThere) ? State::There : State::Nothing;
  if (state_ == was) others_ = 0;
  else if (playing && was != State::Unknown && ++others_ < kLooks) {
    state_ = was;
    return false;
  }
  others_ = 0;
  if (state_ == State::Nothing) {
    db_ = aim_ = 0;
    return state_ != was;
  }
  uint64_t all = 0;  // (0 … 32: nothing is there, or as good as)
  for (size_t i = 33; i < count.size(); ++i) all += count[i];
  size_t at = count.size() - 1;
  for (uint64_t over = count[at]; at > 33 && static_cast<double>(over) < kLoud * static_cast<double>(all);) over += count[--at];
  const float loud = PrintStore::kDbFloor + PrintStore::kDbStep * (static_cast<float>(at) - 33.0f), want = std::min(kAimDb - loud, kMostDb);
  const int aim = want < kLeastDb ? 0 : static_cast<int>(std::lround(want));
  if (was != State::There) {
    db_ = aim_ = aim;
    return true;
  }
  if (static_cast<float>(std::abs(aim - aim_)) >= kStillDb) aim_ = aim;
  return false;
}

bool PrintLift::move(double dt) noexcept {
  if (!moving()) {
    way_ = 0.0;
    return false;
  }
  way_ += kPerSecond * std::clamp(dt, 0.0, 0.1);
  const int steps = std::min(static_cast<int>(way_), std::abs(aim_ - db_));
  way_ -= steps;
  db_ += aim_ > db_ ? steps : -steps;
  return steps != 0;
}

RowGainPtr PrintLift::gain() const {
  if (db_ == 0) return nullptr;
  if (gain_ == nullptr || gainDb_ != db_) gain_ = std::make_shared<Flat>(db_), gainDb_ = db_;
  return gain_;
}

std::string PrintLift::text() const {
  if (state_ == State::Nothing) return "Nothing added";
  if (db_ == 0) return {};
  char buf[48];
  std::snprintf(buf, sizeof buf, "%s, shown +%d dB", kAddedName, db_);
  return buf;
}

}  // namespace pq::views::visualizer
