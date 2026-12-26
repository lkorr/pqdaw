// PL.1: the tracks and groups that sound show it with their level, so that one sees which they are with the whole song in view, as the
// meters beside the arrangement show it (user, 2026-12-25). What is read: the level each track puts out (MeterSource: after its fader,
// mute and solo), a group's the sum of what is in it. What is drawn: the ground's paintLights (Islands: ground_islands.cpp): its line
// a little brighter, and (PL.3) contour lines that run out of it, each as bright as it was when the line left: a beat travels outwards.
//
// Cost. One read of all tracks' levels per readout tick while something can sound and the canvas is on screen, then none. Nothing of the
// circuit is painted again for it: the light is drawn over the finished picture on its way to the screen (ui::Widget::paintLights), about a
// thousand triangles an island. A frame per tick while lines are on their way (they move), none when all have gone. UI thread only.

#include <algorithm>
#include <cmath>
#include <vector>

#include "internal.h"
#include "ground.h"
#include "pq/ui/controls.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

namespace {

constexpr float kFloorDb = 60.0f;      // silent under that; 0 dB is full
constexpr float kStep = 1.0f / 40.0f;  // of the brightness
constexpr double kFall = 0.14;         // seconds to half of what stood above the new level
constexpr double kMean = 0.45;         // … the mean goes to the level

// How bright: that it sounds at all, how loud it is, and its beats (what stands above its mean of late).
float brightness(float level, float mean) noexcept {
  if (level <= 0.0f) return 0.0f;
  const float beat = std::clamp(4.0f * (level - mean), 0.0f, 1.0f);
  return std::min(1.0f, ProjectCanvas::kLightLeast + 0.40f * level * level + 0.35f * beat);
}

}  // namespace

void ProjectCanvas::wakeLights() {
  if (lightTimer_ == 0) pollLights();
}

void ProjectCanvas::onTimer(uint32_t id) {
  if (id != 0 && id == lightTimer_) {
    lightTimer_ = 0;
    pollLights();
    return;
  }
  CircuitCanvas::onTimer(id);
}

void ProjectCanvas::pollLights() {
  if (tree() == nullptr) return;
  MeterSource* m = view_.meterSource();
  const ProjectPatch& pp = view_.patch();
  const size_t n = pp.bands.size();
  const bool on = view_.wholeSong() && scene() != nullptr && n != 0, sounds = on && m != nullptr && m->live();
  const bool seen = on && !tree()->shownPart(*this, rect()).empty(), live = seen && sounds;
  lightsAway_ = sounds && !seen;
  const auto dark = [](float x) { return x <= 0.0f; };
  if (!live && !lightWasLive_ && std::all_of(lightShown_.begin(), lightShown_.end(), dark) && !lightsGoing_) return;

  if (!seen) {  // (nobody looks: dark at once, or it would come back lit)
    light_.clear(), lightShown_.clear(), lightPast_.clear(), lightQuiet_.clear();
    lightWasLive_ = lightsGoing_ = false, lightLast_ = -1.0;
    setLights(false);
    return;
  }

  const double now = tree()->now(), dt = lightLast_ < 0.0 ? 1.0 / 60.0 : std::clamp(now - lightLast_, 0.0, 0.25);
  lightLast_ = now;
  const auto toHalf = [dt](double half) { return static_cast<float>(std::exp2(-dt / half)); };
  const float fall = toHalf(kFall), mean = toHalf(kMean);
  light_.resize(n);
  bool moved = lightShown_.size() != n, any = false;
  lightShown_.resize(n, 0.0f);
  lightLevels_.clear();
  if (m != nullptr) {
    lightIds_.resize(n);
    for (size_t b = 0; b < n; ++b) lightIds_[b] = pp.bands[b].track;
    lightLevels_.resize(n);
    m->read(lightIds_, lightLevels_);
  }
  for (size_t b = 0; b < n; ++b) {
    float at = 0.0f;
    if (b < lightLevels_.size()) {
      const ui::MeterLevels& l = lightLevels_[b];
      at = std::clamp(1.0f + std::max(l.peakDb[0], l.channels > 1 ? l.peakDb[1] : -200.0f) / kFloorDb, 0.0f, 1.0f);
    }
    Light& l = light_[b];
    l.level = at >= l.level ? at : at + (l.level - at) * fall;
    if (l.level < 0.02f) l.level = 0.0f;
    const float raw = brightness(l.level, l.mean), show = raw > 0.0f ? std::max(1.0f, std::round(raw / kStep)) * kStep : 0.0f;
    l.mean = l.level > 0.0f ? l.level + (l.mean - l.level) * mean : 0.0f;
    if (show != lightShown_[b]) lightShown_[b] = show, moved = true;
    any = any || show > 0.0f;
  }
  keepLights(now);
  const bool went = lightsGoing_;
  lightsGoing_ = false;
  for (uint32_t b = 0; b < n; ++b) lightsGoing_ = lightsGoing_ || lightGoing(b);
  lightWasLive_ = live;
  setLights(lightsGoing_);
  if (moved || lightsGoing_ || went) tree()->lightsChanged();
  if (live || any || lightsGoing_) lightTimer_ = requestReadoutTimer();
  else lightLast_ = -1.0;
}

// Steps of 1 / kLightRate s whatever the readout's rate: the time since the last ones, all as bright as it is now.
void ProjectCanvas::keepLights(double now) {
  const size_t n = lightShown_.size();
  if (lightQuiet_.size() != n) {
    lightPast_.assign(n * kLightKept, 0), lightQuiet_.assign(n, UINT32_MAX);
    lightPastAt_ = now - 1.0 / static_cast<double>(kLightRate);
  }
  const double due = std::floor((now - lightPastAt_) * static_cast<double>(kLightRate) + 1e-6);
  if (due < 1.0) return;
  const uint32_t steps = static_cast<uint32_t>(std::min(due, static_cast<double>(kLightKept)));
  lightPastAt_ += due / static_cast<double>(kLightRate);
  for (size_t b = 0; b < n; ++b) {
    const uint8_t v = static_cast<uint8_t>(std::lround(255.0f * lightShown_[b]));
    for (uint32_t i = 1; i <= steps; ++i) lightPast_[b * kLightKept + (lightHead_ + i) % kLightKept] = v;
    if (v != 0) lightQuiet_[b] = 0;
    else if (lightQuiet_[b] < UINT32_MAX - kLightKept) lightQuiet_[b] += steps;
  }
  lightHead_ = (lightHead_ + steps) % kLightKept;
}

float ProjectCanvas::lightBefore(uint32_t band, double now, float ago) const noexcept {
  if (size_t{band} * kLightKept >= lightPast_.size()) return 0.0f;
  const float at = std::max(0.0f, (ago - static_cast<float>(now - lightPastAt_)) * kLightRate);
  const uint32_t i = static_cast<uint32_t>(at);
  if (i + 1 >= kLightKept) return 0.0f;
  const uint8_t* p = lightPast_.data() + size_t{band} * kLightKept;
  const float a = p[(lightHead_ + kLightKept - i) % kLightKept], b = p[(lightHead_ + kLightKept - i - 1) % kLightKept];
  return (a + (b - a) * (at - static_cast<float>(i))) / 255.0f;
}

void ProjectCanvas::paintLights(ui::PaintContext& ctx) {
  if (scene() != nullptr) ground_->paintLights(ctx);
}

}  // namespace pq::views::project_patch
