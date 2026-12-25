#pragma once

// The display tap of dynamic bands (src/views/src/visualizer/band_history.h), written by a test as the engine writes it: at each frame the
// beat and the band's share. The feeds that read it (devices::SpectrumFeed) have no thread here: they run in write(), on a clock that goes
// on by what is written and by nothing else. So when write() is back they have taken in all of it, and nothing but it, however long the
// test was held up before. A feed on its own thread and the PC's clock appends silence without a beat once nothing came for 0.15 s
// (analysis.cpp "No input"): then "as many frames as were written" are not the frames that were written, and the newest were not read yet.
#include <doctest/doctest.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/core/tap_ring.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/view_context.h"

namespace pq::views::vtest {

class BandTap {
public:
  static constexpr uint32_t kMost = 4096;  // frames a write

  // From now on every dynamic band in `ctx` has this tap; nothing else has one.
  explicit BandTap(ViewContext& ctx, double sampleRate = 48000.0) : its_(std::make_shared<Its>()) {
    its_->rate = sampleRate;
    ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, sampleRate);
    ctx.setSignalTapSource([its = its_, hub = ctx.analysisHub()](doc::DeviceId band, std::string_view path) -> std::shared_ptr<TapRing> {
      if (path != doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput)) return nullptr;
      if (std::shared_ptr<devices::SpectrumFeed>& f = its->feeds[band.value]; f == nullptr) {  // (the hub looks for it after this)
        f = std::make_shared<devices::SpectrumFeed>(*its->ring, devices::AnalysisHub::config(its->rate), devices::SpectrumFeed::Manual{});
        hub->adoptPath(band, path, its->ring, f);
      }
      return its->ring;
    });
  }

  TapRing& ring() const noexcept { return *its_->ring; }
  bool wanted() const noexcept { return its_->ring->wanted(); }
  // `dynamics` (doc::PaintBand::share): is that band's tap read? (Not before somebody's first look at it.)
  bool watched(doc::DeviceId dynamics) const {
    const auto f = its_->feeds.find(dynamics.value);
    return f != its_->feeds.end() && f->second->consumers() > 0;
  }

  // The next `n` frames of the engine. Returns how many feeds are watched (0: it is not written, as in the engine); each has all of it.
  size_t write(const float* beat, const float* share, uint32_t n) const {
    REQUIRE(n <= kMost);
    const std::vector<float> none(n, 0.0f);
    const float* ch[4] = {beat, none.data(), share, share};
    bool settled = false;
    std::vector<std::pair<devices::SpectrumFeed*, uint64_t>> watched;
    for (const auto& [band, f] : its_->feeds)
      if (f->consumers() > 0) watched.emplace_back(f.get(), f->scopeEnd(settled));
    its_->ring->write(ch, 4, n);
    its_->now += static_cast<double>(n) / its_->rate;
    for (const auto& [f, end] : watched) {
      (void)f->step(its_->now);
      REQUIRE(f->scopeEnd(settled) == end + n);  // (also while the feed rests)
    }
    return watched.size();
  }

private:
  struct Its {  // (the context's tap source holds it too)
    double rate = 48000.0, now = 1.0;
    std::shared_ptr<TapRing> ring = std::make_shared<TapRing>(4, 65536, kMost);
    std::map<uint32_t, std::shared_ptr<devices::SpectrumFeed>> feeds;  // by band
  };
  std::shared_ptr<Its> its_;
};

}  // namespace pq::views::vtest
