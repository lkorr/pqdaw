// DR.4 (docs/plans/DR.md "DR.4"; pq/document/note_devices.h the Drum Sequencer's panel): the element kind the Drum
// Sequencer's panel adds — general: bound to a note device by a Data binding, never to the sequencer by name.
//
//   drumpattern  the BAR a Drum Sequencer plays (slot 0: a Data binding naming the device): doc::drumPattern — the
//                stage's own functions run offline over the device's values, the kit after it and the track's groove
//                section at the song position (PanelTarget::songTick). A row per role that has a pad (cymbals on top,
//                the kick at the bottom), time across at the PLAYED places: a tick per step of the figure (long steps
//                bright, short ones faint), beat lines, a dot per note — its size the velocity, ghosts faint, notes
//                between steps (subdivisions, a fill's extra notes) hollow —, the fill's stretch and notes tinted.
//                While the device's stage plays (PanelTarget::noteStatus: its step, its bar in the phrase) the playing
//                step is lit and the view follows the bar of the phrase; idle it shows the bar its chip names ("Bar
//                1 / 4", top left: a click steps through the phrase — view state). Recomputed only when its input key
//                (the device's values, the track, the timeline, the tempo, the bar) moved.
//
// Cost: the status is read only while painted: per host frame tick a few relaxed loads. UI thread only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "elements_internal.h"
#include "pq/core/note_stage_status.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_pattern.h"
#include "pq/views/panel/drum_seq_elements.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::array<std::string_view, 1> kPatternSlots = {"device"};

uint64_t hmix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}
uint64_t bitsOf(double v) noexcept {
  uint64_t b = 0;
  std::memcpy(&b, &v, sizeof b);
  return b;
}

class DrumPatternView final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
  };
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.device.display; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.target != nullptr) {
      if (const NoteStageStatus* st = status(*env.target)) (void)read(*st);
      ensure(*env.target);
    }
    const Rgba accent = colour(th, "colour", "value", th.face.value);
    const Rgba ink = th.device.displayText;
    const Rgba tint = th.face.signal;
    if (!pat_.valid) {
      p.text({desc_.w * 0.5f, desc_.h * 0.5f}, "No pattern", 7.5f, ink);
      return;
    }
    // The bar chip and the figure.
    const Rect c = barChip();
    outlineRect(p, c, 2.5f, 1.0f, live() ? accent : (hoverChip_ ? th.face.hover : ink));
    char s[96];
    std::snprintf(s, sizeof s, "Bar %d / %d", pat_.bar + 1, pat_.phrase);
    p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, s, 6.0f, live() ? accent : ink);
    std::snprintf(s, sizeof s, "%s \xC2\xB7 %u note%s%s", pat_.figure.c_str(), pat_.count, pat_.count == 1 ? "" : "s",
                  pat_.fill ? " \xC2\xB7 fill" : "");
    p.textAligned({desc_.w - 6.0f, 8.5f}, s, 6.0f, ink, 1.0f);
    const Rect r = plot();
    if (!pat_.kit || pat_.rows.empty()) {
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f - 5.0f}, "No kit to play", 7.5f, ink);
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f + 6.0f},
             "Put a Drum Sampler after this device, load pads and give them roles (Kick, Snare, Hat \xE2\x80\xA6)", 6.0f,
             ui::mulAlpha(ink, 0.8f));
      return;
    }
    auto X = [&](float x) { return r.x0 + x * (r.x1 - r.x0); };
    const auto rows = static_cast<float>(pat_.rows.size());
    const float rowH = (r.y1 - r.y0) / rows;
    auto Y = [&](size_t row) { return r.y0 + (static_cast<float>(row) + 0.5f) * rowH; };
    // The fill's stretch.
    if (pat_.fill && pat_.fillFrom >= 0.0f) p.roundedRect({X(pat_.fillFrom) - 3.0f, r.y0, r.x1, r.y1}, 2.0f, ui::mulAlpha(tint, 0.10f));
    // The playing step.
    const int32_t lit = live() ? litStep_ : -1;
    if (lit >= 0 && lit < static_cast<int32_t>(pat_.steps.size())) {
      const float x0 = X(pat_.steps[static_cast<size_t>(lit)]);
      const float x1 = lit + 1 < static_cast<int32_t>(pat_.steps.size()) ? X(pat_.steps[static_cast<size_t>(lit) + 1]) : r.x1;
      p.roundedRect({x0 - 1.0f, r.y0, std::max(x1 - 1.0f, x0 + 1.0f), r.y1}, 1.5f, ui::mulAlpha(accent, 0.16f));
    }
    // Rows, beats, steps.
    for (size_t i = 0; i < pat_.rows.size(); ++i) {
      p.textAligned({r.x0 - 5.0f, Y(i)}, pat_.rows[i].name, std::min(6.5f, rowH * 0.8f), ink, 1.0f);
      if (i > 0) p.line({r.x0, r.y0 + static_cast<float>(i) * rowH}, {r.x1, r.y0 + static_cast<float>(i) * rowH}, 0.5f, ui::mulAlpha(th.device.displayGrid, 0.5f));
    }
    for (int32_t b = 0; b <= pat_.beats; ++b) {
      const float x = X(static_cast<float>(b) / static_cast<float>(pat_.beats));
      p.line({x, r.y0}, {x, r.y1}, b == 0 || b == pat_.beats ? 0.8f : 0.5f, th.device.displayGridMajor);
    }
    for (size_t k = 0; k < pat_.steps.size(); ++k) {
      const float x = X(pat_.steps[k]);
      const bool lng = pat_.cls[k] == 0;
      p.line({x, r.y1}, {x, r.y1 + (lng ? 5.0f : 3.0f)}, lng ? 1.0f : 0.7f, ui::mulAlpha(ink, lng ? 0.9f : 0.55f));
    }
    // The notes.
    const float maxR = std::clamp(rowH * 0.42f, 1.6f, 4.2f);
    for (size_t i = 0; i < pat_.rows.size(); ++i)
      for (const doc::DrumPatternHit& h : pat_.rows[i].hits) {
        const Vec2 at{X(h.x), Y(i)};
        const float rad = std::max(1.1f, maxR * (0.35f + 0.65f * h.velocity));
        const bool on = lit >= 0 && h.step == lit;
        const Rgba col = h.fill ? tint : accent;
        if (on) {
          p.beginGlow();
          p.glow(at, rad + 5.0f, ui::mulAlpha(col, 0.45f));
          p.endGlow();
        }
        if (h.step < 0) p.ring(at, rad, 0.9f, ui::mulAlpha(col, h.ghost ? 0.6f : 0.95f));  // between steps: hollow
        else p.disc(at, rad, ui::mulAlpha(col, on ? 1.0f : (h.ghost ? 0.5f : 0.9f)));
      }
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    uint64_t h = hmix(hmix(0x44525054ull, serial_), static_cast<uint64_t>(litStep_ + 2) | (static_cast<uint64_t>(barLive_ + 2) << 16));
    h = hmix(h, (hoverChip_ ? 1u : 0u) | (static_cast<uint64_t>(shownBar_) << 8));
    h = hmix(h, inputKey(t));
    return h == kAnyChange ? h - 1 : h;
  }
  bool frameTick(PanelTarget& t) override {
    playing_ = t.transportPlaying();
    const Ticks at = t.songTick();
    const bool moved = at != tick_;  // (the bar under the playhead: the figure follows the groove section there)
    const NoteStageStatus* st = status(t);
    const bool changed = st != nullptr && read(*st);
    return changed || (moved && inputKey(t) != key_);
  }
  bool ticking() const noexcept override { return status_ != nullptr && (playing_ || litStep_ >= 0); }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    title = "Pattern";
    body = std::string(txt("help", "The bar the sequencer plays."));
  }
  bool hit(Vec2 l) const noexcept override { return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= desc_.h; }
  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override { return hoverChip_ ? ui::Cursor::Pointer : ui::Cursor::Inherit; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const Rect c = barChip();
    const bool in = e.kind != K::Leave && e.local.x >= c.x0 && e.local.x <= c.x1 && e.local.y >= c.y0 && e.local.y <= c.y1;
    if (e.kind == K::Move || e.kind == K::Leave) {
      const bool changed = in != hoverChip_;
      hoverChip_ = in;
      return changed;
    }
    if (e.kind != K::Down || e.button != ui::PointerButton::Left || !in) return false;
    ensure(t);
    shownBar_ = (shownBar_ + 1) % std::max(pat_.phrase, 1);  // the next bar of the phrase (idle: what the view shows)
    ensure(t);
    return true;
  }
  // tests
  const doc::DrumPattern& pattern(const PanelTarget& t) {
    ensure(t);
    return pat_;
  }
  int32_t litStep() const noexcept { return live() ? litStep_ : -1; }
  uint64_t computes() const noexcept { return computes_; }
  Vec2 chipCentre() const noexcept {
    const Rect c = barChip();
    return {(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f};
  }

private:
  Rect barChip() const noexcept { return {5.0f, 3.0f, 55.0f, 14.0f}; }
  Rect plot() const noexcept { return {46.0f, 19.0f, desc_.w - 8.0f, desc_.h - 9.0f}; }
  bool live() const noexcept { return litStep_ >= 0; }
  const NoteStageStatus* status(const PanelTarget& t) {
    const doc::Binding* b = binding();
    if (!status_ && b != nullptr && b->device.valid()) status_ = t.noteStatus(b->device);
    return status_.get();
  }
  // The bar shown: the stage's bar of the phrase while it plays, else the chip's.
  int32_t barNow() const noexcept { return live() && barLive_ >= 0 ? barLive_ : shownBar_; }
  uint64_t inputKey(const PanelTarget& t) const {
    const doc::Binding* b = binding();
    const doc::Project* pr = t.project();
    if (b == nullptr || pr == nullptr) return 0;
    const doc::DeviceLoc loc = doc::findDevice(*pr, b->device);
    if (loc.device == nullptr) return 0;
    uint64_t h = hmix(0xD7u, reinterpret_cast<uintptr_t>(loc.track));  // (a track edit: the kit's pads, roles, samples)
    h = hmix(h, reinterpret_cast<uintptr_t>(loc.device));
    h = hmix(h, reinterpret_cast<uintptr_t>(pr->timeline.get()));  // the groove sections, the signatures
    if (const doc::NoteDeviceType* type = doc::noteDeviceTypeOf(*loc.device))
      for (const doc::NoteParamSpec& s : type->params) h = hmix(h, bitsOf(doc::noteDeviceValue(*loc.device, s)));
    // the cycle under the song position: the bar (a signature's bars; sections start on bars)
    const Ticks at = t.songTick();
    const int64_t bar = pr->timeline ? pr->timeline->sigMap.ticksToBarBeat(at).bar : at / kTicksPerWhole;
    h = hmix(h, static_cast<uint64_t>(bar));
    h = hmix(h, static_cast<uint64_t>(barNow() + 1));
    return hmix(h, bitsOf(t.tempoBpm()));
  }
  void ensure(const PanelTarget& t) {
    const uint64_t k = inputKey(t);
    if (k == key_ && computes_ > 0) return;
    key_ = k;
    tick_ = t.songTick();
    ++computes_;
    const doc::Binding* b = binding();
    const doc::Project* pr = t.project();
    pat_ = b != nullptr && pr != nullptr ? doc::drumPattern(*pr, b->device, tick_, barNow(), 100.0f / 127.0f, t.tempoBpm())
                                         : doc::DrumPattern{};
    if (pat_.valid) shownBar_ = std::clamp(shownBar_, 0, pat_.phrase - 1);
  }
  // A new status (its serial moved): the step played last and the bar of the phrase (−1: idle).
  bool read(const NoteStageStatus& st) {
    const uint64_t s = st.serial.load(std::memory_order_acquire);
    if (s == serial_) return false;
    serial_ = s;
    litStep_ = st.position.load(std::memory_order_relaxed);
    barLive_ = st.lane[0].load(std::memory_order_relaxed);
    return true;
  }
  std::shared_ptr<const NoteStageStatus> status_;
  uint64_t serial_ = 0;
  int32_t litStep_ = -1, barLive_ = -1;
  int32_t shownBar_ = 0;
  bool playing_ = false, hoverChip_ = false;
  doc::DrumPattern pat_;
  uint64_t key_ = 0, computes_ = 0;
  Ticks tick_ = 0;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerDrumSeqElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg("drumpattern", "Drum Pattern View", DrumPatternView::kStyle, kPatternSlots, 400, 160, &make<DrumPatternView>);
}

namespace test {

const doc::DrumPattern* drumPatternOf(Element& e, const PanelTarget& t) {
  auto* v = dynamic_cast<DrumPatternView*>(&e);
  return v != nullptr ? &v->pattern(t) : nullptr;
}
int32_t drumPatternLit(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->litStep() : -2;
}
uint64_t drumPatternComputes(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? v->computes() : 0;
}
std::optional<ui::Vec2> drumPatternBarChip(const Element& e) {
  const auto* v = dynamic_cast<const DrumPatternView*>(&e);
  return v != nullptr ? std::optional<ui::Vec2>(v->chipCentre()) : std::nullopt;
}

}  // namespace test

}  // namespace pq::views::panel
