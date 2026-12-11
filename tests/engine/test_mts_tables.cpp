// VP.11: the engine's MTS-ESP tables (pq/engine/mts_tables.h) on their own: a static table written once; a tuning node's
// params moving per block recompute the Degree keys (== a tuning built at the moved generator / period / reference,
// resolveHzDouble) and write them only when a key moved; the definition's values give the keys' own static Hz exactly;
// unmapped keys carry their lower neighbour's Hz and are not mapped; a table the next image drops is cleared; the
// seqlock reader gets whole tables; every process() under RtScope.

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/mts_tables.h"
#include "pq/engine/tuning_signal.h"
#include "pq/tuning/mos_tuning.h"
#include "pq/tuning/tuning.h"

namespace eng = pq::engine;
namespace tun = pq::tuning;

namespace {

constexpr double kRef = 261.626;

tun::Tuning mos(double gen, double period = 1200.0, double ref = kRef) {
  tun::MosParams p;
  p.n = 7;
  p.period = period;
  p.periodsPerEquave = 1;
  p.generator = gen;
  auto m = tun::Mos::make(p);
  REQUIRE(m.ok());
  auto t = tun::Tuning::make(m.value(), ref);
  REQUIRE(t.ok());
  return t.value();
}

double degreeHz(const tun::Tuning& t, int key) {  // key 60 = degree 0, 7 degrees per equave
  const int d = key - 60;
  const int eq = d >= 0 ? d / 7 : -((-d + 6) / 7);
  return *tun::resolveHzDouble(tun::PitchId::fromDegree(d - 7 * eq, eq), t, {});
}

void process(eng::MtsTables& m, const std::vector<float>& params) {
  pq::alloc_trap::ExpectViolations expect;
  {
    pq::RtScope rt;
    m.process(params);
  }
  CHECK(expect.count() == 0);
}

}  // namespace

TEST_CASE("VP.11 MtsTables: a tuning node's params move the Degree keys per block; static keys and the definition exact") {
  const tun::Tuning t700 = mos(700.0);
  auto table = eng::makeTuningTable(t700);
  REQUIRE(table.ok());
  const pq::dsp::TuningTableView& v = table->view();
  auto out = std::make_shared<eng::MtsOutput>();
  eng::MtsTables m(out);
  auto img = std::make_unique<eng::MtsTableImage>();
  eng::MtsTableDesc d;
  d.table = 0;
  d.view = &v;
  d.generator = 0;
  d.period = 1;
  d.stretch = 2;
  d.reference = 3;
  for (int k = 0; k < 128; ++k) {
    eng::MtsKey& key = d.keys[k];
    key.hz = degreeHz(t700, k);
    key.follow = eng::MtsFollow::Degree;
    key.degree = k - 60;
  }
  d.keys[61].hz = 0.0;  // unmapped (a .kbm 'x')
  d.keys[61].follow = eng::MtsFollow::Static;
  eng::MtsTableDesc s;  // table 2: static keys (a private tuning), no node
  s.table = 2;
  for (int k = 0; k < 128; ++k) s.keys[k].hz = 440.0 * std::exp2((k - 69) / 12.0);
  img->tables = {d, s};
  m.publish(std::move(img));
  std::vector<float> params = {v.generatorF, v.periodF, v.stretchF, v.referenceF, 0.0f};

  process(m, params);
  eng::MtsOutput::Table got;
  out->read(0, got);
  REQUIRE(got.used);
  for (int k = 0; k < 128; ++k) {
    CAPTURE(k);
    if (k == 61) {
      CHECK_FALSE(got.isMapped(61));
      CHECK(got.hz[61] == got.hz[60]);
    } else {
      CHECK(got.isMapped(k));
      CHECK(got.hz[k] == d.keys[k].hz);  // the definition's values: the static Hz exactly
    }
  }
  out->read(2, got);
  CHECK(got.used);
  CHECK(got.hz[69] == 440.0);
  out->read(1, got);
  CHECK_FALSE(got.used);
  const uint64_t written = m.written();
  CHECK(written == 2);

  // Nothing moved: nothing computed, nothing written.
  const uint64_t computed = m.computed();
  for (int b = 0; b < 4; ++b) process(m, params);
  CHECK(m.computed() == computed);
  CHECK(m.written() == written);

  // The generator sweeps 700 → 710 c over 10 blocks: every block's table == a tuning built at that generator.
  for (int b = 1; b <= 10; ++b) {
    const double g = 700.0 + b;
    params[0] = static_cast<float>(g);
    const uint64_t c0 = out->changes();
    process(m, params);
    CHECK(out->changes() == c0 + 1);
    const tun::Tuning tg = mos(static_cast<float>(g));
    out->read(0, got);
    for (int k = 0; k < 128; ++k) {
      if (k == 61) continue;
      CAPTURE(k);
      CHECK(std::fabs(1200.0 * std::log2(got.hz[k] / degreeHz(tg, k))) <= 1e-6);
    }
    CHECK(got.hz[61] == got.hz[60]);
  }
  CHECK(m.written() == written + 10);  // table 2 (static) never again
  {  // Cost (information): a moving table per block, and a block where nothing moved.
    const auto t0 = std::chrono::steady_clock::now();
    for (int b = 0; b < 2000; ++b) {
      params[0] = static_cast<float>(705.0 + 0.001 * b);
      m.process(params);
    }
    const auto t1 = std::chrono::steady_clock::now();
    for (int b = 0; b < 2000; ++b) m.process(params);
    const auto t2 = std::chrono::steady_clock::now();
    MESSAGE("MtsTables::process: one moving 128-key MOS table " << std::chrono::duration<double, std::micro>(t1 - t0).count() / 2000
            << " us per block; nothing moved " << std::chrono::duration<double, std::nano>(t2 - t1).count() / 2000 << " ns");
  }

  // The reference and the period too.
  params[0] = v.generatorF;
  params[1] = 1205.0f;
  params[3] = 300.0f;
  process(m, params);
  out->read(0, got);
  const tun::Tuning tp = mos(700.0, 1205.0, 300.0);
  for (int k : {0, 30, 59, 60, 62, 67, 90, 127}) {
    CAPTURE(k);
    CHECK(std::fabs(1200.0 * std::log2(got.hz[k] / degreeHz(tp, k))) <= 1e-6);
  }

  // Back to the definition: the static Hz exactly again.
  params = {v.generatorF, v.periodF, v.stretchF, v.referenceF, 0.0f};
  process(m, params);
  out->read(0, got);
  CHECK(got.hz[64] == d.keys[64].hz);

  // An image without table 2 clears it; null clears every table.
  auto img2 = std::make_unique<eng::MtsTableImage>();
  img2->tables = {d};
  m.publish(std::move(img2));
  process(m, params);
  out->read(2, got);
  CHECK_FALSE(got.used);
  out->read(0, got);
  CHECK(got.used);
  m.publish(nullptr);
  process(m, params);
  out->read(0, got);
  CHECK_FALSE(got.used);
  m.collect(true);
}

TEST_CASE("VP.11 MtsOutput: the reader never sees a half-written table") {
  auto out = std::make_shared<eng::MtsOutput>();
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    double hz[128];
    const uint64_t mapped[2] = {~0ull, ~0ull};
    for (uint32_t i = 1; !stop.load(std::memory_order_relaxed); ++i) {
      for (double& h : hz) h = double(i);
      out->write(5, true, hz, mapped);
    }
  });
  eng::MtsOutput::Table t;
  int torn = 0, seen = 0;
  // VP.13a: the reads start once the writer has run (under load the thread could start after 20000 reads: seen 0).
  while (out->changes() == 0) std::this_thread::yield();
  for (int r = 0; r < 20000; ++r) {
    out->read(5, t);
    if (!t.used) continue;
    ++seen;
    for (double h : t.hz) torn += h != t.hz[0];
  }
  stop = true;
  writer.join();
  CHECK(seen > 0);
  CHECK(torn == 0);
}

// AU.1: the audio thread knew a new image by its address. While the device is stopped collect(true) frees every retired
// image, the last one it saw included, and the next image can be allocated at that address: it was taken for the old
// one and its tables never written. The allocator decides the address, so the test makes images until one lands on the
// old address (holding each miss, so the freed block is eventually the one left).
TEST_CASE("VP.11 MtsTables: a new image at a freed image's address is still a new image (AU.1)") {
  auto out = std::make_shared<eng::MtsOutput>();
  eng::MtsTables m(out);
  auto staticTable = [](double a4) {
    eng::MtsTableDesc s;
    s.table = 2;
    for (int k = 0; k < 128; ++k) s.keys[k].hz = a4 * std::exp2((k - 69) / 12.0);
    return s;
  };
  auto x = std::make_unique<eng::MtsTableImage>();
  x->tables = {staticTable(440.0)};
  const void* xAt = x.get();
  m.publish(std::move(x));
  const std::vector<float> params;
  process(m, params);
  eng::MtsOutput::Table got;
  out->read(2, got);
  REQUIRE(got.hz[69] == 440.0);
  m.publish(std::make_unique<eng::MtsTableImage>());  // never processed (the device is stopped)
  m.collect(true);                                     // frees x
  // Images held (each takes another free block of the size class) until one is at x's old address.
  std::vector<std::unique_ptr<eng::MtsTableImage>> held;
  bool hit = false;
  for (int k = 0; k < 100000 && !hit; ++k) {
    auto z = std::make_unique<eng::MtsTableImage>();
    if (z.get() != xAt) {
      held.push_back(std::move(z));
      continue;
    }
    hit = true;
    z->tables = {staticTable(430.0)};
    m.publish(std::move(z));
  }
  held.clear();
  if (!hit) {
    MESSAGE("no image landed on the freed address: nothing to check on this heap");
    return;
  }
  process(m, params);
  out->read(2, got);
  CHECK(got.hz[69] == 430.0);
  m.collect(true);
}
