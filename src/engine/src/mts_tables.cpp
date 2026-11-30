// VP.11: MTS-ESP tables, engine side (pq/engine/mts_tables.h).
#include "pq/engine/mts_tables.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace pq::engine {

namespace {

constexpr double kSnap = 4e-7;  // as kernels_tuning.cpp: |hz / hz₀ − 1| below this is the key's own static pitch

double exactOr(float in, float f, double d) noexcept { return in == f ? d : static_cast<double>(in); }  // RT-safe
bool finitePositive(double hz) noexcept { return hz > 0.0 && hz <= 3.4e38; }                         // RT-safe
bool inRange(const dsp::TuningCoefficients& c, double g, double P) noexcept {                       // RT-safe
  return g >= std::fma(c.lo, P, c.loMargin) && g < std::fma(c.hi, P, -c.hiMargin);
}
double twelveTet(uint32_t key) noexcept { return 440.0 * std::exp2((static_cast<double>(key) - 69.0) / 12.0); }

}  // namespace

// ---- MtsOutput ------------------------------------------------------------------------------------------------------

void MtsOutput::read(uint32_t k, Table& out) const noexcept {  // RT-safe
  const Slot& s = t_[k & (kMtsTables - 1)];
  for (;;) {
    const uint32_t a = s.seq.load(std::memory_order_acquire);
    if ((a & 1u) != 0) continue;  // a write is in flight
    out.used = s.used.load(std::memory_order_relaxed);
    out.version = s.version.load(std::memory_order_relaxed);
    out.mapped[0] = s.mapped[0].load(std::memory_order_relaxed);
    out.mapped[1] = s.mapped[1].load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < kMtsKeys; ++i) out.hz[i] = s.hz[i].load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (s.seq.load(std::memory_order_relaxed) == a) return;
  }
}

void MtsOutput::write(uint32_t k, bool used, const double* hz, const uint64_t mapped[2]) noexcept {  // RT-safe
  Slot& s = t_[k & (kMtsTables - 1)];
  const uint32_t q = s.seq.load(std::memory_order_relaxed);
  s.seq.store(q + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  s.used.store(used, std::memory_order_relaxed);
  s.version.store(s.version.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  s.mapped[0].store(mapped[0], std::memory_order_relaxed);
  s.mapped[1].store(mapped[1], std::memory_order_relaxed);
  for (uint32_t i = 0; i < kMtsKeys; ++i) s.hz[i].store(hz[i], std::memory_order_relaxed);
  s.seq.store(q + 2, std::memory_order_release);
  changes_.fetch_add(1, std::memory_order_release);
}

// ---- MtsTables ------------------------------------------------------------------------------------------------------

struct MtsTables::State {
  bool used = false;  // the output holds this table as used (we wrote it)
  bool have = false;  // `bits` hold the params of the last compute
  uint32_t bits[4] = {};
  dsp::TuningCoefficients co[kMtsKeys];
  double invHz0[kMtsKeys] = {};  // 1 / the key's Hz at the table's definition (Degree keys)
  bool coValid[kMtsKeys] = {};
  double hz[kMtsKeys] = {};
  uint64_t mapped[2] = {};
};

MtsTables::MtsTables(std::shared_ptr<MtsOutput> out) : out_(std::move(out)) {
  if (out_) state_.reset(new State[kMtsTables]);
}

MtsTables::~MtsTables() = default;

void MtsTables::publish(std::unique_ptr<const MtsTableImage> image) {  // UI thread
  current_.store(image.get(), std::memory_order_release);
  const uint64_t e = epoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (owned_) retired_.push_back({std::move(owned_), e});
  owned_ = std::move(image);
}

void MtsTables::collect(bool audioStopped) {  // UI thread
  const uint64_t done = done_.load(std::memory_order_acquire);
  std::erase_if(retired_, [&](const Retired& r) { return audioStopped || r.until <= done; });
}

void MtsTables::process(std::span<const float> params) noexcept {  // RT-safe
  if (!out_) return;
  const uint64_t epoch = epoch_.load(std::memory_order_acquire);
  const MtsTableImage* img = current_.load(std::memory_order_acquire);
  const bool fresh = img != seen_;
  bool listed[kMtsTables] = {};
  if (img != nullptr) {
    for (const MtsTableDesc& d : img->tables) {
      if (d.table >= kMtsTables || listed[d.table]) continue;
      listed[d.table] = true;
      State& st = state_[d.table];
      float p[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      if (const dsp::TuningTableView* v = d.view) {
        auto at = [&](uint32_t s, float def) { return s < params.size() ? params[s] : def; };
        p[0] = at(d.generator, v->generatorF);
        p[1] = at(d.period, v->periodF);
        p[2] = at(d.stretch, v->stretchF);
        p[3] = at(d.reference, v->referenceF);
      }
      const uint32_t bits[4] = {std::bit_cast<uint32_t>(p[0]), std::bit_cast<uint32_t>(p[1]),
                                std::bit_cast<uint32_t>(p[2]), std::bit_cast<uint32_t>(p[3])};
      if (!fresh && st.have && std::memcmp(bits, st.bits, sizeof bits) == 0) continue;  // nothing moved
      std::memcpy(st.bits, bits, sizeof bits);
      st.have = true;
      compute(d, st, p, fresh);
    }
  }
  for (uint32_t k = 0; k < kMtsTables; ++k) {  // tables this image does not use any more
    State& st = state_[k];
    if (listed[k]) continue;
    st.have = false;
    if (!st.used) continue;
    st.used = false;
    std::memset(st.hz, 0, sizeof st.hz);
    st.mapped[0] = st.mapped[1] = 0;
    out_->write(k, false, st.hz, st.mapped);
    written_.fetch_add(1, std::memory_order_relaxed);
  }
  seen_ = img;
  done_.store(epoch, std::memory_order_release);
}

void MtsTables::compute(const MtsTableDesc& d, State& st, const float p[4], bool fresh) noexcept {  // RT-safe
  const dsp::TuningTableView* v = d.view;
  bool unmodulated = true;
  double g = 0.0, P = 0.0, stretch = 0.0, r = 0.0;
  if (v != nullptr) {
    const bool edo = v->kind == dsp::TuningTableKind::Edo;
    unmodulated = p[1] == v->periodF && p[3] == v->referenceF && (edo || (p[0] == v->generatorF && p[2] == v->stretchF));
    P = exactOr(p[1], v->periodF, v->period);
    r = exactOr(p[3], v->referenceF, v->referenceHz);
    g = edo ? P / static_cast<double>(v->n) : exactOr(p[0], v->generatorF, v->generator);
    stretch = edo ? v->stretch : exactOr(p[2], v->stretchF, v->stretch);
  }
  double hz[kMtsKeys];
  uint64_t mapped[2] = {0, 0};
  for (uint32_t k = 0; k < kMtsKeys; ++k) {
    const MtsKey& key = d.keys[k];
    double h = key.hz;
    if (h > 0.0) mapped[k >> 6] |= uint64_t{1} << (k & 63u);
    if (fresh) st.coValid[k] = false;
    if (v != nullptr && !unmodulated && h > 0.0) {
      double out = h;
      if (key.follow == MtsFollow::Degree) {
        if (!st.coValid[k]) {  // the definition's pitch once per image, as the kernel's definitionPitch
          const double tc0 = dsp::tuningCents(*v, key.degree, v->generator, v->period, v->stretch);
          st.invHz0[k] = 1.0 / (v->referenceHz * std::exp2(tc0 / 1200.0));
          st.co[k] = dsp::tuningCoefficients(*v, key.degree, g, P);
          st.coValid[k] = true;
        } else if (!inRange(st.co[k], g, P)) {
          st.co[k] = dsp::tuningCoefficients(*v, key.degree, g, P);
        }
        const dsp::TuningCoefficients& c = st.co[k];
        const double tc = std::fma(c.K, g + c.nudge, -(c.M * P)) * (1200.0 + stretch) / 1200.0;
        double e = h * st.invHz0[k];
        if (std::fabs(e - 1.0) < kSnap) e = 1.0;
        out = r * std::exp2(tc / 1200.0) * e;
      } else if (key.follow == MtsFollow::Reference) {
        out = h * (r / v->referenceHz);
      }
      if (finitePositive(out)) h = out;
    }
    hz[k] = h;
  }
  // Unmapped keys: the nearest lower mapped key's Hz, else the nearest higher's (none mapped: 12-TET).
  int32_t lastMapped = -1;
  for (uint32_t k = 0; k < kMtsKeys; ++k) {
    if (hz[k] > 0.0 && d.keys[k].hz > 0.0) lastMapped = static_cast<int32_t>(k);
    else if (lastMapped >= 0) hz[k] = hz[lastMapped];
  }
  int32_t nextMapped = -1;
  for (int32_t k = static_cast<int32_t>(kMtsKeys) - 1; k >= 0; --k) {
    if (d.keys[k].hz > 0.0) nextMapped = k;
    else if (!(hz[k] > 0.0)) hz[k] = nextMapped >= 0 ? hz[nextMapped] : twelveTet(static_cast<uint32_t>(k));
  }
  computed_.fetch_add(1, std::memory_order_relaxed);
  if (st.used && std::memcmp(hz, st.hz, sizeof hz) == 0 && mapped[0] == st.mapped[0] && mapped[1] == st.mapped[1])
    return;  // no key moved
  std::memcpy(st.hz, hz, sizeof hz);
  st.mapped[0] = mapped[0];
  st.mapped[1] = mapped[1];
  st.used = true;
  out_->write(d.table, true, hz, mapped);
  written_.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace pq::engine
