// VS.11: a dynamic EQ band on a panel (band_gain.h): its switch ("banddynamic"), its one stage ("bandstages") and the gain it
// applies now ("bandgain").

#include "band_gain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/ui/lines.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/meta/paint_probe.h"
#include "pq/views/panel/response_display.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

bool BandShare::poll(PanelTarget& t, const doc::Binding& share, const std::function<void()>& wake) {
  if (shown_) return false;
  devices::SpectrumFeed* f = share.bound() ? t.signalFeed(share) : nullptr;
  const float was = share_;
  if (f != feed_) {
    release();
    if (f != nullptr) f->acquire(devices::kWantScope, 1);
    if (f != nullptr && wake) f->addWaker(this, wake);
    feed_ = f;
  }
  if (feed_ == nullptr) return was != 0.0f;
  bool settled = true;
  const uint64_t end = feed_->scopeEnd(settled);
  if (end != 0 && end != end_) {
    end_ = end;
    float v[4] = {};
    float* ch[4] = {&v[0], &v[1], &v[2], &v[3]};
    // (a tap of four channels carries the beat and the note first: signal_tap)
    if (feed_->scopeRead(end - 1, 1, ch) == 1) share_ = v[feed_->scopeChannels() >= 4 ? 2 : 0];
    if (!std::isfinite(share_)) share_ = 0.0f;
  }
  if (std::fabs(share_ - was) < 1.0f / 1024.0f && (share_ == 0.0f) == (was == 0.0f)) {
    share_ = was;  // (a slow drift adds up to a step that shows)
    return false;
  }
  return true;
}

void BandShare::release() {
  if (feed_ != nullptr) feed_->removeWaker(this), feed_->release(devices::kWantScope);
  feed_ = nullptr;
  end_ = 0;
  share_ = 0.0f;
}

namespace {

constexpr std::array<std::string_view, 1> kInputSlot = {"input"};
constexpr std::array<std::string_view, 1> kValueSlot = {"value"};
constexpr std::array<std::string_view, 2> kGainSlots = {"signal", "gain"};

// ---- the switch ----------------------------------------------------------------------------------------------------
class BandDynamic final : public Element {
public:
  using Element::Element;
  bool interactive() const noexcept override { return true; }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const bool on = dynamic(*env.target), hot = env.hovered || env.focused;
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    p.roundedRect(r, 3.0f, on ? ui::mulAlpha(th.device.response, 0.24f) : th.device.display);
    outlineRect(p, r, 3.0f, 1.0f, on ? ui::mulAlpha(th.device.response, hot ? 1.0f : 0.75f) : ui::mulAlpha(th.device.responseGrid, hot ? 5.0f : 3.0f));
    p.text({desc_.w * 0.5f, desc_.h * 0.5f}, desc_.w >= 48.0f ? "Dynamic" : "Dyn", 7.0f, on ? th.device.response : th.device.displayText);
  }
  uint64_t liveKey(const PanelTarget& t) const override { return dynamic(t) ? 2 : 1; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    turn(t);
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0 || (e.key != ui::key::kReturn && e.key != ui::key::kSpace)) return false;
    turn(t);
    return true;
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = "Dynamic";
    body = dynamic(t) ? "On: the band answers to the sound. Its Gain is the most it does, reached as the level in the band rises over "
                        "Threshold. A held sound over Threshold keeps it at work all the time. Click to make it static."
                      : "Off: the band does its Gain all the time. Click to let it answer to the sound: nothing under Threshold, more and "
                        "more of its Gain above it. It has one stage then.";
  }

private:
  void turn(PanelTarget& t) const {
    const doc::Binding* b = binding();
    if (b == nullptr) return;
    const bool on = !dynamic(t);
    (void)t.run([g = b->device, on](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setBandDynamic(p, ids, g, on); });
  }
  // Whether the band is dynamic now, read again when the document changed.
  bool dynamic(const PanelTarget& t) const {
    const doc::Project* p = t.project();
    const uint64_t rev = t.revision();
    if (p == seen_ && rev == seenRev_) return on_;
    seen_ = p;
    seenRev_ = rev;
    const doc::Binding* b = binding();
    const std::optional<doc::BandInfo> band = p != nullptr && b != nullptr ? doc::bandInfo(*p, b->device) : std::nullopt;
    return on_ = band && band->isDynamic;
  }
  mutable const doc::Project* seen_ = nullptr;
  mutable uint64_t seenRev_ = 0;
  mutable bool on_ = false;
};

// ---- its stages ------------------------------------------------------------------------------------------------------
// The box where a static band's Stages are: "×1", dimmed. It can't be turned; a press or the wheel says why.
class BandStages final : public Element {
public:
  using Element::Element;
  bool interactive() const noexcept override { return true; }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    p.roundedRect(r, 3.0f, ui::mulAlpha(ui::lerp(th.face.body, th.face.track, 0.5f), 0.5f));
    outlineRect(p, r, 3.0f, 1.0f, ui::mulAlpha(th.face.frame, 0.5f));
    p.text({desc_.w * 0.5f, desc_.h * 0.5f}, "\xC3\x97" "1", 8.5f, ui::mulAlpha(th.face.ink, 0.5f));
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    const bool press = e.kind == FacePointer::Kind::Down && e.button == ui::PointerButton::Left;
    if (!press && !(e.kind == FacePointer::Kind::Wheel && e.valueGestures && e.wheel.y != 0.0f && (e.mods & ui::mod::kCtrl) == 0)) return false;
    t.notice(doc::kBandOneStage);
    return true;
  }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    title = "Stages";
    body = std::string(doc::kBandOneStage) + " Make the band static for more.";
  }
};

// ---- the gain now --------------------------------------------------------------------------------------------------
// A cut's bar grows down from the top, a boost's up from the bottom, over the band's Gain; the dB beside or under it.
class BandGain final : public Element {
public:
  using Element::Element;
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    probe_.seen(MetaFace::clockNow());
    (void)read(t);  // (the paint takes the tap, a poll does not: AQ.9)
    const double most = gainDb(t), now = dsp::bandDynamicsGainDb(share_.now(), most);
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    p.roundedRect(r, 3.0f, th.device.display);
    outlineRect(p, r, 3.0f, 1.0f, ui::mulAlpha(th.device.responseGrid, 2.0f));
    const Rect bar{r.x0 + 4.0f, r.y0 + 4.0f, r.x0 + 9.0f, r.y1 - 4.0f};
    p.roundedRect(bar, 1.5f, ui::mulAlpha(th.device.responseGrid, 2.0f));
    if (const auto f = static_cast<float>(std::fabs(most) > 0.0 ? std::clamp(now / most, 0.0, 1.0) : 0.0); f > 0.0f) {
      const float h = (bar.y1 - bar.y0) * f;
      p.roundedRect(most < 0.0 ? Rect{bar.x0, bar.y0, bar.x1, bar.y0 + h} : Rect{bar.x0, bar.y1 - h, bar.x1, bar.y1}, 1.5f, th.device.response);
    }
    char text[24];
    std::snprintf(text, sizeof text, std::fabs(now) < 0.05 ? "0.0 dB" : "%+.1f dB", now);
    p.textAligned({r.x1 - 4.0f, (r.y0 + r.y1) * 0.5f}, text, 6.5f, std::fabs(now) < 0.05 ? th.device.displayText : th.device.response, 1.0f);
  }
  VoiceTapReader* voiceReader(PanelTarget& t) const override {
    reader_.feed = binding() != nullptr ? t.signalFeed(*binding()) : nullptr;
    return reader_.feed != nullptr ? &reader_ : nullptr;
  }
  bool pollVoices(PanelTarget& t) override {
    if (share_.feed() == nullptr) return false;
    const PaintProbe::Seen seen = probe_.poll(MetaFace::clockNow());
    if (seen == PaintProbe::Seen::Hidden) {
      share_.release();
      return false;
    }
    return read(t) || seen == PaintProbe::Seen::Ask;
  }
  void bind(PanelTarget& /*t*/, FaceHost* host) override { host_ = host; }
  void stillShown() override { probe_.seen(MetaFace::clockNow()); }
  bool animating() const noexcept override { return share_.live(); }
  void setShown(bool shown) override {
    if (!shown) share_.release();
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = "Gain Now";
    char text[64];
    std::snprintf(text, sizeof text, "What the band does now, of its %+.1f dB at most.", gainDb(t));
    body = text;
  }
  void show(float share) noexcept { share_.showForTest(share); }

private:
  struct Reader final : VoiceTapReader {
    devices::SpectrumFeed* feed = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override { return feed != nullptr && feed->live(); }
  };
  bool read(PanelTarget& t) {
    busy_ = true;
    const bool moved = binding() != nullptr && share_.poll(t, *binding(), [this] {
      if (!busy_ && host_ != nullptr) host_->wakePoll();
    });
    busy_ = false;
    return moved;
  }
  double gainDb(const PanelTarget& t) const {
    const doc::Binding* g = binding(1);
    return g != nullptr ? dsp::evalCurveUnits(t.info(*g).curve, std::clamp(t.position(*g), 0.0, 1.0)) : 0.0;
  }
  BandShare share_;
  FaceHost* host_ = nullptr;
  PaintProbe probe_;
  bool busy_ = false;
  mutable Reader reader_;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerBandElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                      float, float, ElementFactory)) {
  reg("banddynamic", "Band Dynamic", {}, kInputSlot, 58, 18, &make<BandDynamic>);
  reg("bandstages", "Band Stages (Dynamic)", {}, kValueSlot, 60, 18, &make<BandStages>);
  reg("bandgain", "Band Gain Now", {}, kGainSlots, 56, 30, &make<BandGain>);
}

namespace test {
bool showBandShare(Element& e, float share) {
  auto* g = dynamic_cast<BandGain*>(&e);
  if (g == nullptr) return false;
  g->show(share);
  return true;
}
}  // namespace test

}  // namespace pq::views::panel
