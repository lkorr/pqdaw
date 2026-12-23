#pragma once

// VS.15 test support: a track behind a latent device, and lanes on what comes after it: a Utility's Gain (a step on every half
// beat) and the track's volume. A lane waits for the sound it is written over, so the track's own sound, its latency taken off,
// is the same whatever that latency is; a render of the track (frozen, asleep) has to wait alike.

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <utility>

#include "blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_panels.h"
#include "pq/document/panel.h"
#include "pq/document/store.h"

namespace test_blocks {

struct LatentLanes {
  pq::doc::DeviceId latent, utility, gain;
};

inline void steps(pq::doc::DocumentStore& s, pq::doc::TrackId t, pq::doc::ParamRef param, std::string name, float a, float b, pq::Ticks from) {
  using namespace pq::doc;
  auto l = std::make_shared<AutomationLane>();
  l->id = s.ids().lane();
  l->param = param;
  l->paramName = std::move(name);
  for (int k = 0; k < 16; ++k) {
    const pq::Ticks at = from + k * pq::kPpq / 2;
    const float now = k % 2 == 0 ? a : b, was = k % 2 == 0 ? b : a;
    if (k > 0) l->points.push_back({at, was, 0.0f, s.ids().breakpoint()});
    l->points.push_back({at, now, 0.0f, s.ids().breakpoint()});
  }
  REQUIRE(s.dispatch(AddAutomationLane{t, std::move(l)}).ok());
}

// How late the sound is behind `latent` (frames; whole blocks: a lane is read once a block, so then at the same places).
inline pq::doc::Command setLatency(const pq::doc::DocumentStore& s, pq::doc::DeviceId latent, double frames) {
  const auto e = pq::doc::ops::setDeviceSetting(*s.current(), latent, "frames", frames);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  return e->command;
}

// `shown`: the Utility's panel has a scope of what the Gain gives (a render has no displays).
inline LatentLanes latentLanes(pq::doc::DocumentStore& s, pq::doc::TrackId t, double frames, bool shown) {
  using namespace pq::doc;
  LatentLanes r;
  r.latent = appendAfter(s, t, std::string(kAtomDevicePrefix) + "latency");
  REQUIRE(s.dispatch(setLatency(s, r.latent, frames)).ok());
  r.utility = appendAfter(s, t, std::string(kModuleItemPrefix) + "utility");
  r.gain = member(*s.current(), r.utility, "Gain");
  REQUIRE(r.gain.valid());
  steps(s, t, ParamRef::device(r.gain, kValueParam), std::string(kValueParam), 0.67f, 0.5f, 0);
  steps(s, t, ParamRef::track(ParamKind::TrackVolume, t), {}, -3.0f, -9.0f, pq::kPpq / 4);
  if (shown) {
    const Device* g = findDevice(*s.current(), r.utility).device;
    Panel p = g->hasPanel() ? *g->panel : Panel{};
    PanelElement scope;
    scope.id = 900;
    scope.kind = "scope";
    scope.w = scope.h = 10.0f;
    scope.bindings.push_back(signalBinding(r.gain, std::string(kValueOutput)));
    p.elements.push_back(std::move(scope));
    REQUIRE(s.dispatch(SetGroupPanel{r.utility, std::make_shared<const Panel>(std::move(p))}).ok());
    REQUIRE_FALSE(panelTaps(*findDevice(*s.current(), r.utility).device->panel).empty());
  }
  return r;
}

}  // namespace test_blocks
