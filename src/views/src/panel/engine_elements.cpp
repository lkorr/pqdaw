// GU.7 (docs/plans/GU.md "Phases" 7): the RICH ELEMENTS of the native engines' faces — the Wavetable's, the Envelope's
// and the analysers' faces split into registered element kinds, each working alone on any panel:
//
//   drawtools    the Wavetable's top row: the Phase / Shape mode switch, the draw tools, the table selector (WT.7)
//   harmonics    the harmonic editor: the edited keyframe's amplitude and phase bars, their scrollbar
//   wavetable    the table display: the stacked frames, the highlighted frame and the voices' dots (draw mode's cycle and
//                grid), the position slider with the keyframe markers and the gap glyphs
//   warpmode     the warp-mode glyph switch (with the fold / sync glyphs of that row)
//   wtbuttons    WT.4: the button stack right of the knobs: Print, the oversampling cell
//   envelope     the envelope editor: the shape, its breakpoints and bends, the voices' dots
//   scope        the oscilloscope (chips, trace, measurement, settings sheet); bound to several signals: the trace scope
//                (MX.3, trace_element.cpp)
//   spectrum     the spectrum display
//   spectrogram  the scrolling spectrogram
//   meter        a level meter (new): the signal's peak and RMS per channel, from its analysis tap; DY.3: or a gain-
//                reduction meter (mode reduction: the signal as dB of reduction, drawn down from the top)
//   noise        NZ.1: the Noise engine's display (the output's trace, the voices' dots, the colour's slope line)
//   samplewave   SM.10: the Sampler's waveform well (the played region, each sounding voice's playhead)
//   sampleedit   SM.11: the Sampler's expanded editor (the whole sample: Start / End, loop, fades, slices, the beat
//                ruler's warp markers, the playheads; every drag one undo step)
//   sampleroot   SM.11: the Sampler's root field (Hz, or the nearest identity of the track's tuning + cents; typed)
//   sampleslice  SM.12: the Sampler's slicing row (Transient | Beat | Region | Manual, the amount, Slice to Notes)
//   sampleharm   SM.13: the Sampler's harmonic grain ratios (n/d chips: type, remove, add; the data's `harmonics`)
//   grainlens    GV.1: one grain of the Sampler (its window over the source it reads at the pitch; the shape cells)
//   grainstream  GV.1: the Sampler's grains over time (spacing, skips, pitch / pan spray) and their overlap
//
// The face's plain controls are generic elements (the Wavetable's phase slider and fold / warp / sync knobs, the
// Envelope's amount slider: pq/document/modules.h enginePanel).
//
// An engine element is a VIEW OF ONE SECTION of the engine's face (the face classes of pq/views/meta, the code that drew
// and edited them before): the face is made by the panel's target (PanelTarget::engineFace) and SHARED by every element
// of the panel bound to the same engine, so the sections are one face's state (a keyframe marker selected on the table
// display is the keyframe the harmonic editor edits; a draw tool chosen in the top row puts the display in draw mode).
// Each element draws the whole face clipped to its section, scaled into its rect (aspect kept, centred), and routes
// pointer events, keys and the wheel to the face in face units, but only where the face has a control inside its
// section: elsewhere a press is the panel's (the block's). Bindings (slot 0):
//   Data     an engine block (doc::dataBinding: its params, settings and DATA — the harmonic table, the keyframes, the
//            display state — edited through the document: one undo step per gesture, no recompile)
//   Signal   (the analysers and the meter) any block's output: the lowering taps it while the element is placed
//            (pq/document/panel.h "Displays tapped by the lowering"); the display state is then the element's own
//
// Costs (UI thread only): a paint draws the face's static layers directly (no tiles: they depend on the engine's data)
// and its live layer, once per section shown; nothing runs while the panel is idle.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/ui/overlay.h"
#include "pq/views/devices/analysis.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

// ---- SignalWindow (elements_internal.h) ----

devices::SpectrumFeed* SignalWindow::feedOf(PanelTarget& t, const doc::Binding* b) {
  return b != nullptr && b->kind == doc::BindingKind::Signal ? t.signalFeed(*b) : nullptr;
}

void SignalWindow::acquire(PanelTarget& t, const doc::Binding* b) {
  if (feed_ != nullptr) return;
  feed_ = feedOf(t, b);
  if (feed_ == nullptr) return;
  feed_->acquire(devices::kWantScope, kFrames);
  feed_->addWaker(this, pollWaker(host_));
  for (auto& v : buf_) v.assign(kFrames, 0.0f);
}

void SignalWindow::release() {
  if (feed_ != nullptr) {
    feed_->removeWaker(this);
    feed_->release(devices::kWantScope);
  }
  feed_ = nullptr;
  end_ = 0;
  got_ = 0;
}

bool SignalWindow::poll(PanelTarget& t, const doc::Binding* b) {
  if (feed_ == nullptr) return false;  // (not painted: a paint takes it)
  if (devices::SpectrumFeed* f = feedOf(t, b); f != feed_) {
    release();
    if (f == nullptr) return false;
    acquire(t, b);
  }
  bool settled = true;
  const uint64_t end = feed_->scopeEnd(settled);
  if (end == end_) return false;
  end_ = end;
  const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(end, kFrames));
  if (n == 0) return false;
  float* ch[4] = {buf_[0].data(), buf_[1].data(), buf_[2].data(), buf_[3].data()};
  got_ = feed_->scopeRead(end - n, n, ch);
  left_ = feed_->scopeChannels() >= 4 ? 2 : 0;
  right_ = feed_->scopeChannels() >= 4 ? 3 : 1;
  return true;
}

std::span<const float> SignalWindow::channel(int c) const noexcept {
  const std::vector<float>& v = buf_[c == 0 ? left_ : right_];
  return {v.data(), std::min<size_t>(got_, v.size())};
}

VoiceTapReader* SignalWindow::reader(PanelTarget& t, const doc::Binding* b) const {
  reader_.feed = feedOf(t, b);
  return reader_.feed != nullptr ? &reader_ : nullptr;
}

bool SignalWindow::live() const noexcept { return feed_ != nullptr && feed_->live(); }
bool SignalWindow::Reader::live() const noexcept { return feed != nullptr && feed->live(); }

namespace {

constexpr std::array<std::string_view, 1> kEngineSlot = {"engine"};
constexpr std::array<std::string_view, 1> kSignalSlot = {"signal"};
constexpr std::array<std::string_view, 3> kScopeSlots = {"signal", "trace 2", "trace 3"};  // MX.3: 2, 3: a trace scope

// A kind's section of its type's face (face units) and whether its whole rect reacts (an analyser's plot is
// interactive though the face calls it its frame).
struct Section {
  std::string_view kind, label, type;
  Rect r;
  bool display = false;  // a Signal binding is allowed (the analysers)
};
constexpr Section kSections[] = {
    {"drawtools", "Draw Tools", "wavetable", {8.0f, 13.0f, 196.0f, 34.0f}},
    {"harmonics", "Harmonic Editor", "wavetable", {10.0f, 34.0f, 194.0f, 76.0f}},
    {"wavetable", "Table Display", "wavetable", {8.0f, 76.0f, 200.0f, 176.0f}},
    {"warpmode", "Warp Mode", "wavetable", {20.0f, 225.0f, 156.0f, 241.0f}},
    {"wtbuttons", "Print / Oversampling", "wavetable", {158.0f, 194.0f, 202.0f, 227.0f}},  // WT.4: the stack
    {"envelope", "Envelope Editor", "envelope", {6.0f, 6.0f, 184.0f, 122.0f}},
    {"scope", "Oscilloscope", "oscilloscope", {0.0f, 0.0f, 260.0f, 160.0f}, true},
    {"spectrum", "Spectrum", "spectrum", {0.0f, 0.0f, 240.0f, 150.0f}, true},
    {"spectrogram", "Spectrogram", "spectrogram", {0.0f, 0.0f, 300.0f, 170.0f}, true},
    {"noise", "Noise Display", "noise", {0.0f, 0.0f, 220.0f, 44.0f}},  // NZ.1: the trace, the voices, the slope
    {"samplewave", "Sample Waveform", "sampler", {24.0f, 8.0f, 128.0f, 42.0f}},  // SM.10: the waveform, the playheads
    {"sampleedit", "Sample Editor", "sampler", {0.0f, 200.0f, 328.0f, 320.0f}},   // SM.11: the expanded waveform editor
    {"sampleroot", "Sample Root", "sampler", {0.0f, 330.0f, 120.0f, 346.0f}},     // SM.11: the root (Hz / identity)
    {"sampleslice", "Sample Slicing", "sampler", {0.0f, 360.0f, 328.0f, 390.0f}},  // SM.12: slice by, amount, to notes
    {"sampleharm", "Grain Ratios", "sampler", {0.0f, 400.0f, 328.0f, 424.0f}},     // SM.13: harmonic grains' n/d chips
    {"grainlens", "Grain Lens", "sampler", {0.0f, 440.0f, 140.0f, 536.0f}},        // GV.1: one grain (window × source)
    {"grainstream", "Grain Stream", "sampler", {0.0f, 550.0f, 182.0f, 646.0f}},    // GV.1: the grains over time, overlap
    {"levelmeter", "Level Meter", "level_meter", {0.0f, 0.0f, 100.0f, 160.0f}, true},            // VZ.4
    {"lufsmeter", "LUFS Meter", "lufs_meter", {0.0f, 0.0f, 200.0f, 160.0f}, true},               // VZ.4
    {"loudnesshistory", "Loudness History", "loudness_history", {0.0f, 0.0f, 300.0f, 160.0f}, true},  // VZ.4
    {"stereofield", "Stereo Field", "stereo_field", {0.0f, 0.0f, 180.0f, 170.0f}, true},          // VZ.5
    {"stereoimage", "Stereo Image", "stereo_image", {0.0f, 0.0f, 220.0f, 170.0f}, true},          // VZ.5
    {"phasescope", "Phase Scope", "phase_scope", {0.0f, 0.0f, 280.0f, 150.0f}, true},             // VZ.5
    {"bandlevels", "Band Levels", "band_levels", {0.0f, 0.0f, 300.0f, 160.0f}, true},             // VZ.6
    {"waveform", "Waveform", "waveform", {0.0f, 0.0f, 300.0f, 160.0f}, true},                     // VZ.6
    {"waterfall", "Waterfall", "waterfall", {0.0f, 0.0f, 320.0f, 190.0f}, true},                    // VZ.7
    {"stereospectrogram", "Stereo Spectrogram", "stereo_spectrogram", {0.0f, 0.0f, 300.0f, 200.0f}, true},  // VZ.7
    {"tuner", "Tuner", "tuner", {0.0f, 0.0f, 240.0f, 150.0f}, true},                              // FX.3
};
// SI.4: `compact` (off / on): the face's compact variant (MetaFace::setCompact; the Phase Scope's strip).
constexpr std::array<std::string_view, 2> kOffOn = {"off", "on"};
constexpr StyleSpec kCompactStyle[] = {{"compact", StyleSpec::Type::Choice, 0, "off", kOffOn}};
const Section* sectionOf(std::string_view kind) noexcept {
  for (const Section& s : kSections)
    if (s.kind == kind) return &s;
  return nullptr;
}

class EngineSection final : public Element {
public:
  EngineSection(const doc::PanelElement& d, const Section& s) : Element(d), sec_(s), r_(s.r) {}
  ~EngineSection() override {
    if (face_ && pressed_) face_->cancelDrag();
  }

  void bind(PanelTarget& t, FaceHost* host) override {
    host_ = host;
    face_.reset();
    if (const doc::Binding* b = binding()) face_ = t.engineFace(*b, sec_.type, host);
    // SI.4: style `compact` — the face's compact variant where it has one (the section is then that whole face).
    r_ = sec_.r;
    if (face_ && face_->setCompact(desc_.text("compact", "off") == "on")) {
      const Vec2 size = face_->worldSize();
      r_ = {0.0f, 0.0f, size.x, size.y};
    }
    if (face_) face_->attach(host);
    if (face_ && shown_ >= 0) face_->setShown(shown_ == 1);
  }
  // BR.U: the face's own clock (a display that moves at the display's rate between the readout polls).
  bool update(double now) override { return face_ && face_->update(now); }
  double nextWake() const noexcept override { return face_ ? face_->nextWake() : std::numeric_limits<double>::infinity(); }
  // SM.10: the panel on screen or not: the shared face hears it (its voice reader may stop sampling while hidden).
  void setShown(bool shown) override {
    shown_ = shown ? 1 : 0;
    if (face_) face_->setShown(shown);
  }
  void stillShown() override {  // AQ.9
    if (face_) face_->setShownPart(r_);
  }

  // ---- painting ----
  // bug-mod-ghost: the native face's own ghosts (MetaFace::paintGhosts: its controls at their modulated values) under
  // its live layer, in this section's window — so the section has no ghost pass of its own.
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override { paintSection(p, env); }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  // CP.1: the section hands its face's static layers (its region of them, clipped) to the panel, which draws them from
  // tiles keyed by the face's type and its per-layer key, instead of every section re-tessellating the whole face's
  // static layers in every live repaint (a Wavetable shown as five sections drew its stacked frames five times a frame).
  uint32_t staticLayerCount() const noexcept override { return face_ ? face_->staticLayerCount() : 0; }
  ui::Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return face_ ? face_->staticLayerColour(th, layer) : 0;
  }
  uint64_t staticLayerKey(uint32_t layer) const override {
    uint64_t h = staticKey() ^ (reinterpret_cast<uintptr_t>(&face_->type()) * 0x9E3779B97F4A7C15ull);
    return h ^ ((face_->staticKey(layer) + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full);
  }
  bool staticLayerVolatile(uint32_t layer) const noexcept override {
    return face_ && face_->dragging() && face_->staticKey(layer) != 0;  // (as the canvas: TMM.7)
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    if (!face_) return;
    const Fit f = fit();
    const ui::FaceTransform& t = p.transform();
    ui::DrawList& dl = p.drawList();
    dl.pushClip({t.origin.x + f.ox * t.scale, t.origin.y + f.oy * t.scale, t.origin.x + (f.ox + r_.width() * f.k) * t.scale,
                 t.origin.y + (f.oy + r_.height() * f.k) * t.scale});
    ui::FacePainter q = p.at({{t.origin.x + (f.ox - r_.x0 * f.k) * t.scale, t.origin.y + (f.oy - r_.y0 * f.k) * t.scale},
                              t.scale * f.k});
    face_->paintStatic(q, layer);
    dl.popClip();
  }
  void paintSection(ui::FacePainter& p, const ElementEnv& env) {
    if (!face_) {
      paintMissing(p, env);
      return;
    }
    if (!env.hovered && hover_ != Face::kNone && face_->hoveredPart() == hover_ && !pressed_) {
      (void)face_->setHoveredPart(Face::kNone);
      hover_ = Face::kNone;
    }
    const Fit f = fit();
    const ui::FaceTransform& t = p.transform();
    ui::DrawList& dl = p.drawList();
    dl.pushClip({t.origin.x + f.ox * t.scale, t.origin.y + f.oy * t.scale, t.origin.x + (f.ox + r_.width() * f.k) * t.scale,
                 t.origin.y + (f.oy + r_.height() * f.k) * t.scale});
    ui::FacePainter q = p.at({{t.origin.x + (f.ox - r_.x0 * f.k) * t.scale, t.origin.y + (f.oy - r_.y0 * f.k) * t.scale},
                              t.scale * f.k});
    FaceEnv fe;
    fe.theme = env.theme;
    fe.hovered = env.hovered;
    fe.uiScale = env.uiScale;
    fe.section = true;
    ghosts_.paintedNow(*face_);
    face_->paintGhosts(q, fe);
    face_->paintLive(q, fe);
    dl.popClip();
  }
  // AQ.6: live modulation moves only the face's ghosts, where it paints them: most sections of a Wavetable hold none.
  bool modulatedRects(std::vector<Rect>& out) override {
    const size_t from = out.size();
    if (face_) ghosts_.take(*face_, out);
    toElement(out, from);
    return true;
  }

  // ---- interaction ----
  bool interactive() const noexcept override { return face_ != nullptr; }
  bool hit(Vec2 local) const noexcept override { return part(local, 1.0f) != Face::kNone; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (!face_) return false;
    using K = FacePointer::Kind;
    const Fit f = fit();
    FacePointer x = e;
    x.local = toFace(e.local, f);
    x.pxPerUnit = e.pxPerUnit * f.k;
    switch (e.kind) {
      case K::Down: {
        const int32_t pt = part(e.local, x.pxPerUnit);
        if (pt == Face::kNone) return false;
        if (e.button == ui::PointerButton::Right && openCommands(e, x, t)) return true;
        (void)face_->setHoveredPart(pt);
        hover_ = pt;
        const bool used = face_->onPointer(x);
        pressed_ = used && face_->dragging();
        return used;
      }
      case K::Move: {
        if (pressed_) return face_->onPointer(x);
        const int32_t pt = part(e.local, x.pxPerUnit);
        bool changed = face_->setHoveredPart(pt);
        hover_ = pt;
        changed = face_->onPointer(x) || changed;  // (a face may track the hover itself)
        return changed;
      }
      case K::Up: {
        const bool was = pressed_;
        pressed_ = false;
        return face_->onPointer(x) || was;
      }
      case K::Wheel: return part(e.local, x.pxPerUnit) != Face::kNone && face_->onPointer(x);
      case K::Leave: {
        bool changed = false;
        if (!pressed_ && hover_ != Face::kNone && face_->hoveredPart() == hover_) changed = face_->setHoveredPart(Face::kNone);
        hover_ = Face::kNone;
        return face_->onPointer(x) || changed;
      }
    }
    return false;
  }
  bool dragging() const noexcept override { return pressed_ && face_ && face_->dragging(); }
  bool holdsMoves() const noexcept override { return pressed_ && face_ && face_->holdsMoves(); }
  // BR.AF: the engine's own sample slot (the Sampler's well) under `local`: this engine takes the sample.
  doc::DeviceId sampleTargetAt(Vec2 local, const PanelTarget& /*t*/) const override {
    const doc::Binding* b = binding();
    return face_ && b != nullptr && face_->sampleWellAt(toFace(local, fit())) ? b->device : doc::DeviceId{};
  }
  // MD.2: an Alt+press on the face's depth arc is the face's (it flips the cable's polarity).
  bool altPress(Vec2 local, const PanelTarget& /*t*/, float pxPerUnit = 0.0f) const override {
    return face_ && face_->altPress(toFace(local, fit()), pxPerUnit * fit().k);
  }
  void cancelDrag(PanelTarget& /*t*/) override {
    if (face_ && pressed_) face_->cancelDrag();
    pressed_ = false;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& /*t*/) override { return face_ && face_->onKey(e); }
  bool onText(const ui::TextEvent& e, PanelTarget& /*t*/) override { return face_ && face_->onText(e); }
  bool wantsText() const noexcept override { return face_ && face_->wantsText(); }
  void focusLost(PanelTarget& /*t*/) override {
    if (face_) face_->focusLost();
  }
  ui::Cursor cursor() const noexcept override { return face_ ? face_->cursor(face_->hoveredPart()) : ui::Cursor::Inherit; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    if (!face_) return Element::describe(t, title, body);
    face_->describe(face_->hoveredPart() != Face::kNone ? face_->hoveredPart() : Face::kFrame, title, body);
  }

  // ---- the face's floating popup (an analyser's settings sheet beside it), at this section's fit ----
  std::optional<Rect> popupRect() const noexcept override {
    if (!face_) return std::nullopt;
    const std::optional<Rect> r = face_->popupRect();
    if (!r) return std::nullopt;
    const Fit f = fit();
    return Rect{f.ox + (r->x0 - r_.x0) * f.k, f.oy + (r->y0 - r_.y0) * f.k, f.ox + (r->x1 - r_.x0) * f.k, f.oy + (r->y1 - r_.y0) * f.k};
  }
  void paintPopup(ui::FacePainter& p, const ElementEnv& env) override {
    if (!face_ || env.theme == nullptr) return;
    const Fit f = fit();
    const ui::FaceTransform& t = p.transform();
    ui::FacePainter q = p.at({{t.origin.x + (f.ox - r_.x0 * f.k) * t.scale, t.origin.y + (f.oy - r_.y0 * f.k) * t.scale}, t.scale * f.k});
    FaceEnv fe;
    fe.theme = env.theme;
    fe.hovered = env.hovered;
    fe.uiScale = env.uiScale;
    face_->paintPopup(q, fe);
  }
  void setPopupOverFace(bool on) override {
    if (face_) face_->setPopupOverFace(on);
  }

  // ---- voices, analysis ----
  VoiceTapReader* voiceReader(PanelTarget& /*t*/) const override { return face_ ? face_->voices() : nullptr; }
  // (A face shared by several sections is polled by each: the first poll of a frame reads the records, the others
  // find nothing new — the reader's serial — and the panel repaints once.)
  bool pollVoices(PanelTarget& /*t*/) override { return face_ && face_->pollVoices(); }
  bool animating() const noexcept override { return face_ && face_->animating(); }
  // PX.4: the face's live rects inside this section (an analyser's plot, not its whole face), element-local.
  void liveRects(std::vector<Rect>& out) const override {
    if (!face_) return Element::liveRects(out);
    const size_t from = out.size();
    face_->sectionLiveRects(out);
    toElement(out, from);
  }
  // `out` from `from` on: face-local rects, made element-local, clipped to the section, those outside it dropped.
  void toElement(std::vector<Rect>& out, size_t from) const {
    const Fit f = fit();
    size_t n = from;
    for (size_t i = from; i < out.size(); ++i) {
      const Rect r{std::max(out[i].x0, r_.x0), std::max(out[i].y0, r_.y0), std::min(out[i].x1, r_.x1), std::min(out[i].y1, r_.y1)};
      if (r.x1 <= r.x0 || r.y1 <= r.y0) continue;  // (another section's)
      out[n++] = {std::max(0.0f, f.ox + (r.x0 - r_.x0) * f.k), std::max(0.0f, f.oy + (r.y0 - r_.y0) * f.k),
                  std::min(desc_.w, f.ox + (r.x1 - r_.x0) * f.k), std::min(desc_.h, f.oy + (r.y1 - r_.y0) * f.k)};
    }
    out.resize(n);
  }
  const void* liveSource() const noexcept override { return face_.get(); }

  // ---- wires into the engine's params: they end on the face's control inside this section ----
  const doc::Binding* controlAt(Vec2 local) const override {
    if (!face_ || binding() == nullptr || binding()->kind != doc::BindingKind::Data) return nullptr;
    const std::string param = face_->paramAt(toFace(local, fit()));
    if (param.empty()) return nullptr;
    scratch_ = doc::controlBinding(binding()->device, param, binding()->meta);
    return &scratch_;
  }
  // GU.13: the face's controls inside this section (the drop targets, LEDs and rings of a native engine's params).
  void visitControls(const ControlVisitor& fn) const override {
    const doc::Binding* b = binding();
    if (!face_ || b == nullptr || b->kind != doc::BindingKind::Data) return;
    const Fit f = fit();
    const meta::Type& type = face_->type();
    for (size_t k = 0; k < type.params.size(); ++k) {
      const std::optional<Rect> r = face_->paramRect(k);
      if (!r || !inside({(r->x0 + r->x1) * 0.5f, (r->y0 + r->y1) * 0.5f})) continue;
      const Rect er{f.ox + (r->x0 - r_.x0) * f.k, f.oy + (r->y0 - r_.y0) * f.k, f.ox + (r->x1 - r_.x0) * f.k,
                    f.oy + (r->y1 - r_.y0) * f.k};
      fn(doc::controlBinding(b->device, std::string(type.params[k].name), b->meta), er);
    }
  }
  // MD.4: the face draws the ranges of the controls it has a depth track for (MetaFace::drawsDepth); the panel draws the
  // others' round their paramRect.
  std::optional<DepthTrack> depthTrackFor(const doc::Binding& b, const Rect& r) const override {
    if (face_)
      for (size_t k = 0; k < face_->type().params.size(); ++k)
        if (face_->type().params[k].name == b.name && face_->drawsDepth(k)) return std::nullopt;
    return Element::depthTrackFor(b, r);
  }
  std::optional<ControlAnchor> anchorFor(const doc::Binding& want, bool /*shownOnly*/) const override {
    const doc::Binding* b = binding();
    if (!face_ || b == nullptr || b->kind != doc::BindingKind::Data || want.kind != doc::BindingKind::Control ||
        want.device != b->device || want.meta != b->meta)
      return std::nullopt;
    std::optional<ControlAnchor> a = face_->controlAnchor(want.name);
    if (!a || !inside(a->at)) return std::nullopt;
    const Fit f = fit();
    a->at = {f.ox + (a->at.x - r_.x0) * f.k, f.oy + (a->at.y - r_.y0) * f.k};
    a->radius *= f.k;
    a->clear *= f.k;
    return a;
  }

private:
  struct Fit {
    float k = 1.0f, ox = 0.0f, oy = 0.0f;
  };
  Fit fit() const noexcept {
    const doc::EmbedFit e = doc::embedFit(desc_.w, desc_.h, r_.width(), r_.height());
    return {e.k, e.x, e.y};
  }
  Vec2 toFace(Vec2 l, const Fit& f) const noexcept { return {r_.x0 + (l.x - f.ox) / f.k, r_.y0 + (l.y - f.oy) / f.k}; }
  bool inside(Vec2 fl) const noexcept { return fl.x >= r_.x0 && fl.x <= r_.x1 && fl.y >= r_.y0 && fl.y <= r_.y1; }
  // The face's part under element-local `l` inside the section (kNone: none of the section's; the frame counts only
  // for a display, whose plot is the frame of its face).
  int32_t part(Vec2 l, float ppu) const noexcept {
    if (!face_) return Face::kNone;
    const Vec2 fl = toFace(l, fit());
    if (const std::optional<Rect> pop = face_->popupRect(); pop && fl.x >= pop->x0 && fl.x <= pop->x1 && fl.y >= pop->y0 && fl.y <= pop->y1)
      return face_->hitTest(fl, ppu);  // (the face's open popup reaches outside the section)
    if (!inside(fl)) return Face::kNone;
    const int32_t p = face_->hitTest(fl, ppu);
    if (p == Face::kFrame && !sec_.display) return Face::kNone;
    return p;
  }
  // SI.4: the face's commands (MetaFace::commands: what a compact face's chips did) as a context menu at a right press.
  // False: the face has none here (the host's menu).
  bool openCommands(const FacePointer& e, const FacePointer& atFace, PanelTarget& t) {
    ui::Widget* host = t.menuHost();
    if (host == nullptr) return false;
    std::vector<MetaFace::Command> cmds;
    face_->commands(cmds);
    if (cmds.empty()) return false;
    std::vector<ui::MenuItem> menu;
    for (MetaFace::Command& c : cmds) {
      ui::MenuItem item = ui::MenuItem::item(std::move(c.label), [face = std::weak_ptr<MetaFace>(face_), id = c.id, atFace, host] {
        const std::shared_ptr<MetaFace> f = face.lock();
        if (f && f->runCommand(id, atFace)) host->markDirty();
      });
      item.checked = c.checked;
      menu.push_back(std::move(item));
    }
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
    return true;
  }
  void paintMissing(ui::FacePainter& p, const ElementEnv& env) const {
    const Rect box{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    p.roundedRect(box, 6.0f, ui::mulAlpha(env.theme->face.track, 0.35f));
    outlineRect(p, box, 6.0f, 1.0f, env.theme->face.frame);
    p.text({desc_.w * 0.5f, desc_.h * 0.5f}, sec_.label, 7.0f, env.theme->face.ink);
  }
  const Section& sec_;
  Rect r_;  // the face rect shown (the section's; SI.4: a compact face's whole rect)
  std::shared_ptr<MetaFace> face_;
  MetaFace::GhostTrail ghosts_;  // AQ.6: where this section painted ghosts
  FaceHost* host_ = nullptr;
  bool pressed_ = false;
  int32_t hover_ = Face::kNone;
  int8_t shown_ = -1;
  mutable doc::Binding scratch_;
};

template <size_t I>
std::unique_ptr<Element> makeSection(const doc::PanelElement& d) {
  // MX.3: a scope bound to several signals is a trace scope (trace_element.cpp: one tap of them all).
  if (kSections[I].kind == "scope" && !doc::elementTraces(d).empty()) return makeTraceScope(d);
  return std::make_unique<EngineSection>(d, kSections[I]);
}

// ---- meter ----------------------------------------------------------------------------------------------------------

// A meter, two bars (L, R) from the last 50 ms of the bound signal's analysis feed (its tap's signal channels), read
// once per frame while the feed moves. Style `mode`:
//   level      the RMS as a bar with the peak as a line, over `floor` … 0 dBFS (the top 6 dB warm)
//   reduction  DY.3: the signal read as dB of gain reduction (≥ 0: a compressor's GR output), its largest value in the
//              window drawn DOWNWARD from the top over `range` dB (12 / 24 / 48), a tick every quarter of the range
// `scale` (AU.dsp, RB-DY L13; 0: none): px on the left for the dB of the quarter ticks (reduction 6 / 12 / 18 for 24
// dB; level 12 / 24 / 36, dB below full scale, for a −48 floor; the level mode then draws the ticks too), the bars in the
// rest. No sign: it would run into the ticks of a meter to the left.
class Meter final : public Element {
public:
  using Element::Element;
  static constexpr std::string_view kModes[] = {"level", "reduction"};
  static constexpr StyleSpec kStyle[] = {
      {"mode", StyleSpec::Type::Choice, 0, "level", kModes},
      {"floor", StyleSpec::Type::Number, -60.0, {}, {}, -120.0, -6.0},
      {"range", StyleSpec::Type::Number, 24.0, {}, {}, 12.0, 48.0},
      {"colour", StyleSpec::Type::Token, 0, "signal"},
      {"scale", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 16.0},
  };

  uint32_t staticLayerCount() const noexcept override { return reduction() || scaleW() > 0.0f ? 2 : 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? th.face.track : th.face.tick;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    if (layer == 0) {
      for (int c = 0; c < 2; ++c) p.roundedRect(bar(c), 1.5f, ui::rgba(255, 255, 255));
      return;
    }
    // reduction (and a scaled level): a tick every quarter of the range, across both bars
    const Rect b0 = bar(0), b1 = bar(1);
    for (int q = 1; q < 4; ++q) {
      const float y = b0.y0 + (b0.y1 - b0.y0) * static_cast<float>(q) * 0.25f;
      p.line({b0.x0, y}, {b1.x1, y}, 0.6f, ui::rgba(255, 255, 255));
    }
  }
  void bind(PanelTarget& /*t*/, FaceHost* host) override { window_.attach(host); }
  void setShown(bool shown) override {  // AQ.9: off the screen: the feed goes at once (the next paint takes it again)
    if (!shown) window_.release();
  }
  void stillShown() override { probe_.seen(MetaFace::clockNow()); }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.target != nullptr) {
      probe_.seen(MetaFace::clockNow());
      if (!window_.acquired()) {  // (one that just appeared draws the level there is)
        window_.acquire(*env.target, binding());
        (void)readLevels(*env.target);
      }
    }
    if (const float sw = scaleW(); sw > 0.0f) {  // the quarter ticks' dB, right-aligned left of the bars
      const Rect b0 = bar(0);
      const double floor = std::clamp(num("floor", -60.0), -120.0, -6.0), range = rangeDb();
      for (int q = 1; q < 4; ++q) {
        const float y = b0.y0 + (b0.y1 - b0.y0) * static_cast<float>(q) * 0.25f;
        const double v = (reduction() ? range : -floor) * q / 4.0;
        char buf[8];
        std::snprintf(buf, sizeof buf, "%.0f", v);
        p.textAligned({sw, y}, buf, kScalePx, th.face.ink, 1.0f);  // (midway between the bars either side)
      }
    }
    if (reduction()) {
      // (the reduction's colour: the value accent unless the style names one)
      const Rgba col = colour(th, "colour", "value", th.face.value);
      const double range = rangeDb();
      for (int c = 0; c < 2; ++c) {
        const Rect b = bar(c);
        const float f = static_cast<float>(std::clamp(static_cast<double>(gr_[c]) / range, 0.0, 1.0));
        if (f > 0.0f) p.roundedRect({b.x0, b.y0, b.x1, b.y0 + (b.y1 - b.y0) * f}, 1.5f, col);
      }
      return;
    }
    const Rgba col = colour(th, "colour", "signal", th.face.signal);
    for (int c = 0; c < 2; ++c) {
      const Rect b = bar(c);
      const float rms = level(rms_[c]), peak = level(peak_[c]);
      if (rms > 0.0f) p.roundedRect({b.x0, b.y1 - (b.y1 - b.y0) * rms, b.x1, b.y1}, 1.5f, col);
      if (peak > 0.0f) {
        const float y = b.y1 - (b.y1 - b.y0) * peak;
        p.line({b.x0, y}, {b.x1, y}, 1.2f, peak > level(0.5f) ? th.face.valueDriven : th.face.handle);
      }
    }
  }
  VoiceTapReader* voiceReader(PanelTarget& t) const override { return window_.reader(t, binding()); }
  bool pollVoices(PanelTarget& t) override {
    if (!window_.acquired()) return false;
    const PaintProbe::Seen seen = probe_.poll(MetaFace::clockNow());
    if (seen == PaintProbe::Seen::Hidden) {
      window_.release();
      return false;
    }
    return readLevels(t) || seen == PaintProbe::Seen::Ask;
  }
  // The levels of the window's newest frames; true: a bar moved.
  bool readLevels(PanelTarget& t) {
    if (!window_.poll(t, binding())) return false;
    bool changed = false;
    for (int c = 0; c < 2; ++c) {
      const std::span<const float> x = window_.channel(c);
      double s = 0.0;
      float pk = 0.0f, gr = 0.0f;
      for (const float v : x) {
        s += static_cast<double>(v) * v;
        pk = std::max(pk, std::fabs(v));
        gr = std::max(gr, v);  // (a NaN is skipped)
      }
      const float rms = !x.empty() ? static_cast<float>(std::sqrt(s / static_cast<double>(x.size()))) : 0.0f;
      // BR.U: a repaint when a bar or its peak line moves — in 1 / 512 of the bar (under a device px of any meter drawn)
      // — not at every poll of a running feed: a silent or steady signal's meter was repainted 30 times a second.
      const auto step = [](float f) { return std::lround(std::clamp(f, 0.0f, 1.0f) * 512.0f); };
      if (reduction()) {
        const double range = rangeDb();
        changed = changed || step(static_cast<float>(gr / range)) != step(static_cast<float>(gr_[c] / range));
      } else {
        changed = changed || step(level(rms)) != step(level(rms_[c])) || step(level(pk)) != step(level(peak_[c])) ||
                  (level(pk) > level(0.5f)) != (level(peak_[c]) > level(0.5f));
      }
      rms_[c] = rms;
      peak_[c] = pk;
      gr_[c] = gr;
    }
    return changed;
  }
  bool animating() const noexcept override { return window_.live(); }

  // Tests (a golden's level without a running engine): both bars' values (level: linear RMS = peak; reduction: dB).
  void show(float a, float b) noexcept {
    rms_[0] = peak_[0] = gr_[0] = a;
    rms_[1] = peak_[1] = gr_[1] = b;
  }

private:
  static constexpr float kScalePx = 5.5f;
  bool reduction() const noexcept { return txt("mode", "level") == "reduction"; }
  float scaleW() const noexcept { return static_cast<float>(std::clamp(num("scale", 0.0), 0.0, 16.0)); }
  double rangeDb() const noexcept { return std::clamp(num("range", 24.0), 12.0, 48.0); }
  Rect bar(int c) const noexcept {
    const float sw = scaleW(), bw = desc_.w - sw;
    const float gap = std::max(1.0f, bw * 0.12f), w = (bw - 3.0f * gap) * 0.5f;
    const float x0 = sw + gap + static_cast<float>(c) * (w + gap);
    return {x0, 2.0f, x0 + w, desc_.h - 2.0f};
  }
  float level(float amp) const noexcept {
    if (!(amp > 0.0f)) return 0.0f;
    const double floor = std::clamp(num("floor", -60.0), -120.0, -6.0);
    const double dbv = 20.0 * std::log10(static_cast<double>(amp));
    return static_cast<float>(std::clamp((dbv - floor) / -floor, 0.0, 1.0));
  }
  SignalWindow window_;
  PaintProbe probe_;
  float rms_[2] = {0.0f, 0.0f}, peak_[2] = {0.0f, 0.0f}, gr_[2] = {0.0f, 0.0f};
};

std::unique_ptr<Element> makeMeter(const doc::PanelElement& d) { return std::make_unique<Meter>(d); }

}  // namespace

namespace test {
bool showMeter(Element& e, float a, float b) {
  auto* m = dynamic_cast<Meter*>(&e);
  if (m == nullptr) return false;
  m->show(a, b);
  return true;
}
}  // namespace test

void registerEngineElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                        float, float, ElementFactory)) {
  static_assert(std::size(kSections) == 28);
  constexpr ElementFactory kMake[] = {&makeSection<0>, &makeSection<1>, &makeSection<2>, &makeSection<3>, &makeSection<4>,
                                      &makeSection<5>, &makeSection<6>, &makeSection<7>, &makeSection<8>, &makeSection<9>,
                                      &makeSection<10>, &makeSection<11>, &makeSection<12>, &makeSection<13>,
                                      &makeSection<14>, &makeSection<15>, &makeSection<16>, &makeSection<17>, &makeSection<18>,
                                      &makeSection<19>, &makeSection<20>, &makeSection<21>,
                                      &makeSection<22>, &makeSection<23>, &makeSection<24>, &makeSection<25>, &makeSection<26>, &makeSection<27>};
  for (size_t i = 0; i < std::size(kSections); ++i) {
    const Section& s = kSections[i];
    const bool scope = s.kind == "scope";  // MX.3: its trace slots and style (a trace scope's)
    const bool compact = s.kind == "phasescope";  // SI.4: the kinds whose face has a compact variant
    reg(s.kind, s.label, scope ? traceScopeStyle() : compact ? std::span<const StyleSpec>(kCompactStyle) : std::span<const StyleSpec>{},
        scope ? std::span<const std::string_view>(kScopeSlots)
              : s.display ? std::span<const std::string_view>(kSignalSlot) : std::span<const std::string_view>(kEngineSlot),
        s.r.width(), s.r.height(), kMake[i]);
  }
  reg("meter", "Meter", Meter::kStyle, kSignalSlot, 24, 96, &makeMeter);
}

}  // namespace pq::views::panel
