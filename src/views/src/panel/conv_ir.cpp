// CV.2: the Convolution Reverb face's IR display ("convir") and IR menu ("convirmenu"): pq/views/panel/conv_ir.h.
// UI thread only.

#include "pq/views/panel/conv_ir.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

#include "elements_internal.h"
#include "pq/document/edit_meta.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/model.h"
#include "pq/dsp/conv_irs.h"
#include "pq/meta/convolver.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"engine"};
constexpr float kTextPx = 7.0f;
constexpr double kFloorDb = -72.0;  // (the built-ins run to −72 dB)
constexpr double kLn1000 = 6.907755278982137;

uint64_t hmix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}

// The Convolver engine's data in the target's project (null: none).
const meta::DataValue* engineData(const PanelTarget& t, doc::DeviceId engine) {
  const doc::Project* p = t.project();
  const doc::Device* d = p != nullptr ? doc::findDevice(*p, engine).device : nullptr;
  const doc::MetaInstance* m = d != nullptr ? d->metaAt("") : nullptr;
  return m != nullptr ? m->data.get() : nullptr;
}

// ---- convir: the IR display -----------------------------------------------------------------------------------------

class ConvIrDisplay final : public Element {
public:
  explicit ConvIrDisplay(const doc::PanelElement& d) : Element(d) {}

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.target != nullptr) refresh(*env.target);
    const float w = desc_.w, h = desc_.h;
    p.roundedRect({0.0f, 0.0f, w, h}, 4.0f, ui::lerp(th.face.body, th.face.track, 0.45f));
    // dB rules (−24, −48) and the floor.
    for (const double db : {-24.0, -48.0}) {
      const float y = yOf(db);
      p.line({kPad, y}, {w - kPad, y}, 0.5f, ui::mulAlpha(th.face.tick, 0.35f));
    }
    if (!sum_ || sum_->seconds <= 0.0) {
      p.line({kPad, yOf(kFloorDb)}, {w - kPad, yOf(kFloorDb)}, 1.0f, ui::mulAlpha(th.face.ink, 0.4f));
      if (!env.ghost)
        p.text({w * 0.5f, h * 0.5f}, waiting_ ? "Preparing the IR\xE2\x80\xA6" : "No IR yet", kTextPx, ui::mulAlpha(th.face.ink, 0.7f));
      return;
    }
    rebuild();
    const float base = yOf(kFloorDb);
    // The whole source, dimmed (the trimmed parts stay so), then the kept part as it plays, in the accent.
    p.fillUnder(dim_, base, ui::mulAlpha(th.face.ink, 0.22f), ui::mulAlpha(th.face.ink, 0.06f));
    p.polyline(dim_, 0.8f, ui::mulAlpha(th.face.ink, 0.35f));
    if (kept_.size() >= 2) {
      p.fillUnder(kept_, base, ui::mulAlpha(th.face.value, 0.55f), ui::mulAlpha(th.face.value, 0.12f));
      p.polyline(kept_, 1.2f, th.face.value);
      const float x0 = xOf(shown_.start), x1 = xOf(shown_.end);
      p.line({x0, kTop}, {x0, base}, 1.0f, ui::mulAlpha(th.face.handle, 0.8f));
      p.line({x1, kTop}, {x1, base}, 1.0f, ui::mulAlpha(th.face.handle, 0.8f));
      if (shown_.reverse) {  // ◀ at the top of the kept part: it plays from its right edge
        const float cx = std::max(x0 + 6.0f, x1 - 6.0f), cy = kTop + 5.0f;
        p.triangle({cx - 4.0f, cy}, {cx + 2.0f, cy - 3.5f}, {cx + 2.0f, cy + 3.5f}, th.face.value);
      }
    }
    if (env.ghost) return;
    if (shown_.pastEnd) {  // BR.X: said, not clamped: the wet signal is silent until Start comes back inside the IR
      p.line({w - kPad, kTop}, {w - kPad, base}, 1.0f, ui::mulAlpha(th.face.handle, 0.8f));
      p.text({w * 0.5f, h * 0.45f}, "Start is past the IR end", kTextPx, ui::mulAlpha(th.face.ink, 0.75f));
    }
    char buf[48];
    if (shown_.rt60 > 0.0) std::snprintf(buf, sizeof buf, "RT60 %.2f s", shown_.rt60);
    else std::snprintf(buf, sizeof buf, "RT60 \xE2\x80\x94");
    p.textAligned({w - kPad - 1.0f, kTop + 4.0f}, buf, kTextPx, th.face.ink, 1.0f);
    std::snprintf(buf, sizeof buf, "%.2f s", shown_.seconds);
    p.textAligned({w - kPad - 1.0f, h - 6.0f}, buf, kTextPx * 0.9f, ui::mulAlpha(th.face.ink, 0.6f), 1.0f);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}

  uint64_t liveKey(const PanelTarget& t) const override {
    const doc::Binding* b = binding();
    if (b == nullptr) return 0;
    ensureFields(b->device);
    uint64_t h = 0x434F4E56ull;
    for (const doc::Binding& f : fields_) h = hmix(h, std::bit_cast<uint64_t>(t.position(f)));
    // The data's IR key against the summary's: a new IR to wait for (the poll), or the summary that came.
    const meta::DataValue* data = engineData(t, b->device);
    if (!keyed_ || data != keyOf_) {  // (null data: the type's default — a key too)
      keyed_ = true;
      keyOf_ = data;
      key_ = meta::convolverIrKey(data);
    }
    auto s = t.convolverIr(b->device);
    if (s != sum_) sum_ = std::move(s);
    waiting_ = t.convolverIrSource() && (!sum_ || sum_->key != key_);
    h = hmix(h, reinterpret_cast<uintptr_t>(sum_.get()));
    h = hmix(h, waiting_ ? 1u : 0u);
    return h == kAnyChange ? h - 1 : h;
  }
  bool frameTick(PanelTarget& t) override {
    if (!waiting_) return false;
    const doc::Binding* b = binding();
    if (b == nullptr) return false;
    auto s = t.convolverIr(b->device);
    if (s == sum_) return false;
    sum_ = std::move(s);
    waiting_ = !sum_ || sum_->key != key_;
    return true;
  }
  bool ticking() const noexcept override { return waiting_; }

  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = "Impulse response";
    body = "The IR's decay (its level in dB over its whole length). Start and Length keep the lit part, the dim rest is "
           "trimmed away; Reverse plays the kept part backwards (drawn mirrored), Decay fades it out. RT60: the time the "
           "prepared IR takes to fall 60 dB (500 Hz \xE2\x80\xA6 2 kHz). A Start past the IR's end keeps nothing (the reverb "
           "is silent, and the display says so). Drop a sample on the reverb to make it the IR.";
  }

  const ConvIrShown& shown() const noexcept { return shown_; }

private:
  static constexpr float kPad = 4.0f, kTop = 4.0f, kBottom = 3.0f;
  static constexpr const char* kFields[] = {"start", "length", "stretch", "decay", "reverse"};
  enum : size_t { kStart, kLength, kStretch, kDecay, kReverse };

  float yOf(double db) const noexcept {
    const double c = std::clamp(db, kFloorDb, 0.0) / kFloorDb;  // 0 at the top … 1 at the floor
    return kTop + static_cast<float>(c) * (desc_.h - kTop - kBottom);
  }
  float xOf(double seconds) const noexcept {
    const double s = shown_.seconds > 0.0 ? std::clamp(seconds / shown_.seconds, 0.0, 1.0) : 0.0;
    return kPad + static_cast<float>(s) * (desc_.w - 2.0f * kPad);
  }
  void ensureFields(doc::DeviceId engine) const {
    if (engine == fieldsOf_) return;
    fieldsOf_ = engine;
    for (size_t i = 0; i < fields_.size(); ++i) fields_[i] = doc::settingBinding(engine, kFields[i]);
  }
  double value(const PanelTarget& t, size_t i, double def) const {
    const BoundInfo& in = t.info(fields_[i]);
    return in.valid ? dsp::evalCurve(in.curve, t.position(fields_[i])) : def;
  }
  // The summary and the prep values as shown now (cheap: the target caches its positions).
  void refresh(PanelTarget& t) {
    const doc::Binding* b = binding();
    if (b == nullptr) return;
    (void)liveKey(t);  // (the summary, the key)
    const dsp::ConvPrep d = meta::convolverDefaultPrep();
    Prep p;
    p.start = std::max(0.0, value(t, kStart, d.start));
    p.length = value(t, kLength, d.length);
    p.stretch = std::clamp(value(t, kStretch, d.stretch), 0.5, 2.0);
    p.decay = value(t, kDecay, d.decay);
    p.reverse = value(t, kReverse, 0.0) >= 0.5;
    prep_ = p;
    shown_.waiting = waiting_;
    shown_.key = key_;
    shown_.summaryKey = sum_ ? sum_->key : 0;
  }
  // The polylines, when the summary, a prep value or the size changed.
  void rebuild() {
    const Key k{sum_.get(), prep_, desc_.w, desc_.h};
    if (k == built_) return;
    built_ = k;
    ++shown_.builds;
    const dsp::ConvIrSummary& s = *sum_;
    shown_.summary = true;
    shown_.seconds = s.seconds;
    shown_.rt60 = s.rt60;
    shown_.start = std::min(prep_.start, s.seconds);
    shown_.end = prep_.length > 0.0 ? std::min(s.seconds, shown_.start + prep_.length) : s.seconds;
    shown_.reverse = prep_.reverse;
    shown_.pastEnd = prep_.start >= s.seconds;  // (prepareIr keeps nothing: an empty IR)
    constexpr uint32_t n = dsp::kConvEnvelopeBins;
    const double bin = s.seconds / n;
    auto peakAt = [&](double sec) {  // the source's envelope at `sec` (its bin)
      const auto i = static_cast<uint32_t>(std::clamp(sec / bin, 0.0, n - 1.0));
      return static_cast<double>(s.peak[i]);
    };
    auto db = [](double a) { return a > 1e-6 ? 20.0 * std::log10(a) : kFloorDb; };
    dim_.clear();
    for (uint32_t i = 0; i < n; ++i) {
      const double t = (i + 0.5) * bin;
      dim_.push_back({xOf(t), yOf(db(s.peak[i]))});
    }
    // The kept part as it plays: display time τ ∈ [start, end], u = τ − start into the prepared IR (× stretch), read
    // from the source at τ (or mirrored), faded by Decay.
    kept_.clear();
    const double a = shown_.start, e = shown_.end;
    const bool fade = prep_.decay > 0.0 && prep_.decay < dsp::kConvMaxSeconds;
    auto keptAt = [&](double tau) {
      const double src = prep_.reverse ? a + e - tau : tau;
      double v = peakAt(src);
      if (fade) v *= std::exp(-kLn1000 * (tau - a) * prep_.stretch / prep_.decay);
      kept_.push_back({xOf(tau), yOf(db(v))});
    };
    if (e > a) {
      keptAt(a);
      for (uint32_t i = 0; i < n; ++i) {
        const double tau = (i + 0.5) * bin;
        if (tau > a && tau < e) keptAt(tau);
      }
      keptAt(e);
    }
    shown_.kept = kept_;
  }

  struct Prep {
    double start = 0.0, length = 0.0, stretch = 1.0, decay = 0.0;
    bool reverse = false;
    friend bool operator==(const Prep&, const Prep&) = default;
  };
  struct Key {
    const dsp::ConvIrSummary* sum = nullptr;
    Prep prep;
    float w = 0.0f, h = 0.0f;
    friend bool operator==(const Key&, const Key&) = default;
  };
  mutable std::array<doc::Binding, 5> fields_{};
  mutable doc::DeviceId fieldsOf_;
  mutable std::shared_ptr<const dsp::ConvIrSummary> sum_;
  mutable const meta::DataValue* keyOf_ = nullptr;
  mutable uint64_t key_ = 0;
  mutable bool keyed_ = false;
  mutable bool waiting_ = false;
  Prep prep_;
  Key built_;
  std::vector<Vec2> dim_, kept_;
  ConvIrShown shown_;
};

// ---- convirmenu: the IR's name and menu -----------------------------------------------------------------------------

class ConvIrMenu final : public Element {
public:
  explicit ConvIrMenu(const doc::PanelElement& d) : Element(d) {}

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r{0.0f, 0.5f, desc_.w, desc_.h - 0.5f};
    p.roundedRect(r, 3.0f, env.hovered ? ui::lerp(th.face.track, th.face.hover, 0.35f) : ui::lerp(th.face.body, th.face.track, 0.6f));
    if (env.ghost || env.target == nullptr) return;
    const float cy = desc_.h * 0.5f;
    p.textAligned({6.0f, cy}, name(*env.target), kTextPx, th.face.ink, 0.0f);
    const float x = desc_.w - 8.0f;  // ▾
    p.triangle({x - 3.0f, cy - 1.5f}, {x + 3.0f, cy - 1.5f}, {x, cy + 2.0f}, ui::mulAlpha(th.face.ink, 0.8f));
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override {
    const uint64_t h = std::hash<std::string>{}(name(t));
    return h == kAnyChange ? h - 1 : h;
  }

  bool interactive() const noexcept override { return true; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const doc::Binding* b = binding();
    ui::Widget* host = t.menuHost();
    const doc::Project* p = t.project();
    if (b == nullptr || host == nullptr || p == nullptr) return true;
    const doc::DeviceId engine = b->device;
    const doc::Device* d = doc::findDevice(*p, engine).device;
    const doc::DeviceId group = d != nullptr ? d->group : doc::DeviceId{};
    const meta::DataValue* data = engineData(t, engine);
    const uint32_t sample = meta::convolverSample(data);
    const dsp::ConvBuiltin now = meta::convolverBuiltin(data);
    std::vector<ui::MenuItem> menu;
    PanelTarget* target = &t;
    for (uint32_t k = 1; k <= dsp::kConvBuiltinCount; ++k) {
      const auto bi = static_cast<dsp::ConvBuiltin>(k);
      ui::MenuItem m = ui::MenuItem::item(std::string(dsp::convBuiltinInfo(bi).name), [target, group, bi] {
        (void)target->run([group, bi](const doc::Project& pr, doc::IdSource&) { return doc::ops::setConvolutionPreset(pr, group, bi); });
      });
      m.checked = sample == 0 && now == bi;
      m.enabled = group.valid();
      menu.push_back(std::move(m));
    }
    menu.push_back(ui::MenuItem::sep());
    const ui::Vec2 at = e.device;
    ui::MenuItem s = ui::MenuItem::item("Sample\xE2\x80\xA6", [target, engine, at] {
      (void)target->pickSample(at, "Set Convolution IR", [engine](const doc::Project& pr, doc::SampleId sid) {
        return doc::ops::setConvolutionIr(pr, engine, sid);
      });
    });
    s.checked = sample != 0;
    menu.push_back(std::move(s));
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
    return true;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = "IR: " + name(t);
    body = "The impulse response the reverb plays. Click for the built-in rooms (each a preset: its IR with its Predelay, "
           "Low Cut, High Cut, Width and Gain; Mix stays) or Sample\xE2\x80\xA6 to pick one from the library. Dropping a "
           "sample on the reverb makes it the IR too.";
  }

private:
  // The IR's name (cached per document and target revision).
  const std::string& name(const PanelTarget& t) const {
    const doc::Project* p = t.project();
    const uint64_t rev = t.revision();
    if (p == of_ && rev == rev_) return name_;
    of_ = p;
    rev_ = rev;
    const doc::Binding* b = binding();
    name_ = p != nullptr && b != nullptr ? doc::convolutionIrName(*p, engineData(t, b->device)) : std::string("IR");
    return name_;
  }
  mutable const doc::Project* of_ = nullptr;
  mutable uint64_t rev_ = ~0ull;
  mutable std::string name_;
};

std::unique_ptr<Element> makeConvIr(const doc::PanelElement& d) { return std::make_unique<ConvIrDisplay>(d); }
std::unique_ptr<Element> makeConvIrMenu(const doc::PanelElement& d) { return std::make_unique<ConvIrMenu>(d); }

}  // namespace

bool convIrShown(const Element& e, ConvIrShown& out) {
  const auto* d = dynamic_cast<const ConvIrDisplay*>(&e);
  if (d == nullptr) return false;
  out = d->shown();
  return true;
}

void registerConvElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                      float, float, ElementFactory)) {
  reg("convir", "IR Display", {}, kSlots, 312, 70, &makeConvIr);
  reg("convirmenu", "IR Menu", {}, kSlots, 172, 14, &makeConvIrMenu);
}

}  // namespace pq::views::panel
