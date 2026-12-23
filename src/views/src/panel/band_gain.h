#pragma once

// VS.11 (pq/document/modules_eq.h "DYNAMIC BAND"): what a dynamic EQ band does NOW, for the displays: the share of its filter that
// is applied (`band_dynamics`, 0 … 1), read off the tap a "bandgain" element puts on it (panel.h elementTap). One frame is read per
// poll; unwatched the tap costs the audio thread one relaxed load per block. Private to pq_views. UI thread only.

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "elements_internal.h"
#include "pq/views/devices/analysis.h"

namespace pq::views::panel {

class BandShare {
public:
  BandShare() = default;
  BandShare(const BandShare&) = delete;
  BandShare& operator=(const BandShare&) = delete;
  ~BandShare() { release(); }
  // The newest share of the Signal `share` names (acquires its feed at the first call; `wake`: sound after silence, AQ.9). True: it
  // moved by what can be seen.
  bool poll(PanelTarget& t, const doc::Binding& share, const std::function<void()>& wake = {});
  void release();
  float now() const noexcept { return share_; }  // 0 while nothing is known
  bool live() const noexcept { return feed_ != nullptr && feed_->live(); }
  devices::SpectrumFeed* feed() const noexcept { return feed_; }
  void showForTest(float share) noexcept { share_ = share, shown_ = true; }  // (a golden's, without a running engine)

private:
  devices::SpectrumFeed* feed_ = nullptr;
  uint64_t end_ = 0;
  float share_ = 0.0f;
  bool shown_ = false;
};

// "banddynamic": the switch that makes the band it is bound to dynamic (slot 0: a Signal, the band's In; the edit is
// ops::setBandDynamic). "bandstages": the Stages box of a dynamic band, always one (slot 0: its Stages). "bandgain": a
// bar of the gain a dynamic band applies now (slot 0: the share, slot 1: its Gain, the scale).
void registerBandElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                      std::span<const std::string_view> slots, float w, float h, ElementFactory f));

}  // namespace pq::views::panel
