// PB.4 (bug report 2026-12-05_14-22-01): a plugin device's PLUGIN FACE — the block of a plugin whose editor is not
// projected into it (its editor Off, in its own Window, refused by the node probe, still opening, none at all, or no
// editor host) is never an empty box: a title strip (the device's name), a line with the plugin's vendor and format, an
// "Open editor" button, and the plugin's own params as knobs (pluginFaceParams: PB.7: its strip params first — the
// configured, automated, wired and mapped ones, doc::pluginStripParams —, then the exposed ones; a knob turned here
// exposes its param, as the Device view's "+" does). A Depth cable into a knob shows its range ring (depth_arcs.h). Knobs edit through the document's panel target (one undo step
// per drag, Shift: fine, double-click: the default). Idle: nothing runs; it paints from the document.
// BR.S: the title has the Configure toggle too (audit finding 18: it was only on the node editor's title, so a plugin
// whose editor is in its Window could not collect strip params), and the button says "Loading…" while the plugin
// itself is still being created (PluginEditors::loading).

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include "internal.h"
#include "pq/document/model.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/depth_arcs.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/element.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/view_context.h"

namespace pq::views::project_patch {

namespace {

namespace m = metrics;
using ui::Rect;
using ui::Vec2;

constexpr uint32_t kHiddenFlags = 2u | 4u | 8u;  // plugins::ParamInfo::Flags Hidden | ReadOnly | Bypass
constexpr float kKnobR = 13.0f;
constexpr float kArc0 = 0.75f * 3.14159265f, kArcSpan = 1.5f * 3.14159265f;  // 7:30 o'clock → 4:30, clockwise

std::string formatName(std::string_view f) {
  if (f == "vst3") return "VST3";
  if (f == "clap") return "CLAP";
  std::string s(f);
  for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

std::string deviceTitle(const doc::Device& d) {
  if (!d.name.empty()) return d.name;
  return d.plugin != nullptr ? d.plugin->name : std::string("Plugin");
}

std::string vendorLine(const doc::Device& d) {
  if (d.plugin == nullptr) return "Plugin";
  std::string s = d.plugin->vendor.empty() ? std::string() : d.plugin->vendor + " · ";
  return s + formatName(d.plugin->format) + (d.kind == doc::DeviceKind::Instrument ? " instrument" : " effect");
}

class PluginFace final : public Face {
public:
  PluginFace(ProjectPatchView& view, doc::DeviceId device, Vec2 block, std::unique_ptr<panel::PanelTarget> target)
      : view_(view), device_(device), block_(block), target_(std::move(target)) {}

  Vec2 worldSize() const noexcept override { return block_; }
  FaceShape shape() const noexcept override {
    FaceShape s;
    s.radius = 4.0f;
    return s;
  }

  void paintLive(ui::FacePainter& p, const FaceEnv& env) override {
    if (env.theme == nullptr) return;
    const ui::Theme& th = *env.theme;
    const doc::Device* d = sync();
    p.roundedRect({0.0f, 0.0f, block_.x, block_.y}, 4.0f, th.face.body);
    p.roundedRect({0.0f, 0.0f, block_.x, m::kEditorTitleH}, 4.0f, th.face.frame);
    if (d == nullptr) return;
    paintPluginTitle(p, deviceTitle(*d), th);
    if (hovered_ == kConfigure) p.roundedRect(configureRect(), 3.0f, th.face.hover);
    paintConfigureGlyph(p, configureRect(), view_.context().pluginConfiguring(device_), th);
    p.textAligned({6.0f, m::kEditorTitleH + m::kPluginFaceInfoH * 0.5f + 1.0f}, vendorLine(*d), 9.5f, th.face.ink, 0.0f);
    {  // the button
      const Rect b = buttonRect();
      const bool usable = canOpen();
      p.roundedRect(b, 3.0f, hovered_ == kButton && usable ? th.face.hover : th.face.track);
      p.textAligned({(b.x0 + b.x1) * 0.5f, (b.y0 + b.y1) * 0.5f}, buttonLabel(), 10.5f, usable ? th.face.ink : th.face.tick, 0.5f);
    }
    if (params_.empty()) {
      p.textAligned({block_.x * 0.5f, knobsTop() + 10.0f}, "No parameters", 10.0f, th.face.tick, 0.5f);
    }
    for (size_t i = 0; i < params_.size(); ++i) {
      const doc::Binding b = binding(i);
      const Rect c = cellRect(i);
      const Vec2 o = pluginFaceKnobAt(i, params_.size(), block_.x);
      const double pos = target_ != nullptr ? std::clamp(target_->position(b), 0.0, 1.0) : 0.0;
      const bool hot = hovered_ == static_cast<int32_t>(i) || (dragging_ && drag_ == i);
      p.arc(o, kKnobR, kArc0, kArc0 + kArcSpan, 3.0f, th.face.track, ui::LineCap::Round);
      if (pos > 0.0) p.arc(o, kKnobR, kArc0, kArc0 + kArcSpan * static_cast<float>(pos), 3.0f, th.face.value, ui::LineCap::Round);
      p.disc(o, kKnobR - 4.0f, hot ? th.face.hover : th.face.hub);
      const float a = kArc0 + kArcSpan * static_cast<float>(pos);
      p.line(o, {o.x + std::cos(a) * (kKnobR - 5.0f), o.y + std::sin(a) * (kKnobR - 5.0f)}, 1.5f, th.face.handle);
      p.textAligned({o.x, c.y1 - 8.0f}, names_[i], 9.0f, th.face.ink, 0.5f);
      if (target_ != nullptr) {  // PB.7: a Depth cable's range ring (MD.3)
        const std::span<const DepthArc> arcs = target_->depthArcs(b);
        if (!arcs.empty()) paintDepthArcs(p, ringTrack(i), arcs, th.face.body, hot || (depth_.active() && drag_ == i));
      }
    }
    if (more_ > 0)
      p.textAligned({block_.x * 0.5f, block_.y - m::kPluginFaceMoreH * 0.5f - 1.0f}, "+" + std::to_string(more_) + " more in the editor",
                    9.0f, th.face.tick, 0.5f);
    if (env.selected || (env.hovered && hovered_ == kFrame)) {
      const ui::Rgba c = env.selected ? th.circuit.selected : th.circuit.hover;
      p.line({0, 0}, {block_.x, 0}, 1.5f, c);
      p.line({block_.x, 0}, {block_.x, block_.y}, 1.5f, c);
      p.line({block_.x, block_.y}, {0, block_.y}, 1.5f, c);
      p.line({0, block_.y}, {0, 0}, 1.5f, c);
    }
  }
  void liveRects(std::vector<Rect>& out) const override { out.push_back({0.0f, 0.0f, block_.x, block_.y}); }
  void attach(FaceHost* host) override { host_ = host; }

  int32_t hitTest(Vec2 l, float /*pxPerUnit*/) const noexcept override {
    (void)sync();
    if (l.x < 0.0f || l.y < 0.0f || l.x > block_.x || l.y > block_.y) return kNone;
    if (inside(configureRect(), l)) return kConfigure;
    if (inside(buttonRect(), l)) return kButton;
    for (size_t i = 0; i < params_.size(); ++i)
      if (inside(cellRect(i), l)) return static_cast<int32_t>(i);
    return kFrame;
  }

  bool altPress(Vec2 l, float /*pxPerUnit*/ = 0.0f) const override { return ringAt(l).has_value(); }
  bool onPointer(const FacePointer& e) override {
    using K = FacePointer::Kind;
    if (target_ != nullptr && depth_.pointer(e, *target_)) return true;  // PB.7: a ring's depth drag
    if (dragging_) {
      if (e.kind == K::Move || e.kind == K::Up) {
        const double pos = value_.move(e.device, e.mods, 0.0, -1.0 / (kDragPx * e.uiScale), 0.0, 1.0);
        if (target_ != nullptr && drag_ < params_.size()) target_->setPosition(binding(drag_), pos);
        if (e.kind == K::Up) {
          dragging_ = false;
          if (target_ != nullptr) target_->end();
        }
      }
      return true;
    }
    if (e.kind != K::Down) return false;
    if (e.button != ui::PointerButton::Left) return false;  // the block's menu (Editor: Off / Window / In Node)
    if (const std::optional<std::pair<size_t, size_t>> r = ringAt(e.local); r && target_ != nullptr) {  // PB.7
      const std::span<const DepthArc> arcs = target_->depthArcs(binding(r->first));
      if (r->second < arcs.size()) {
        drag_ = r->first;
        depth_.press(e, ringTrack(r->first), arcs[r->second], *target_);
        return true;
      }
    }
    const int32_t part = hitTest(e.local, e.pxPerUnit);
    if (part == kConfigure) {  // BR.S
      togglePluginConfiguring(view_.context(), device_);
      if (host_ != nullptr) host_->faceNeedsUpdate(*this);
      return true;
    }
    if (part == kButton) {
      if (canOpen()) openPluginEditor(view_.context(), device_);
      return true;
    }
    if (part >= 0 && static_cast<size_t>(part) < params_.size() && target_ != nullptr) {
      const doc::Binding b = binding(static_cast<size_t>(part));
      if (e.clicks >= 2) {
        target_->reset(b);
        return true;
      }
      drag_ = static_cast<size_t>(part);
      value_.press(e.device, std::clamp(target_->position(b), 0.0, 1.0));
      target_->begin(b, "Change Plugin Param");
      dragging_ = true;
      return true;
    }
    return false;  // the block's (select, move; a double-click opens the editor: the canvas, openPluginEditor)
  }
  bool dragging() const noexcept override { return dragging_ || depth_.active(); }
  void cancelDrag() override {
    if (dragging_ && target_ != nullptr) target_->cancel();
    if (target_ != nullptr) depth_.cancel(*target_);
    dragging_ = false;
  }
  ui::Cursor cursor(int32_t part) const noexcept override {
    if (part == kButton) return canOpen() ? ui::Cursor::Pointer : ui::Cursor::Arrow;
    if (part == kConfigure) return ui::Cursor::Pointer;
    if (part >= 0) return ui::Cursor::ResizeNS;
    return Face::cursor(part);
  }
  void describe(int32_t part, std::string& title, std::string& body) const override {
    const doc::Device* d = sync();
    if (d == nullptr) return;
    if (part >= 0 && static_cast<size_t>(part) < params_.size()) {
      title = deviceTitle(*d) + ": " + names_[static_cast<size_t>(part)];
      body = target_ != nullptr ? target_->format(binding(static_cast<size_t>(part)), target_->position(binding(static_cast<size_t>(part))))
                                : std::string();
      body += (body.empty() ? "" : ". ");
      body += "Drag up / down to change it (Shift: fine), double-click for its default. A wire dropped here drives it.";
      if (target_ != nullptr)  // PB.7: the rings' sources first
        if (const std::string help = depthArcsHelp(target_->depthArcs(binding(static_cast<size_t>(part))), *target_); !help.empty())
          body = help + body;
      return;
    }
    pluginBlockInfo(view_.context(), *d, title, body);
    if (part == kButton) body = buttonHelp() + " " + body;
    if (part == kConfigure) body = pluginConfigureHelp(view_.context().pluginConfiguring(device_));
  }
  std::string paramAt(Vec2 local) const override {
    const int32_t part = hitTest(local, 1.0f);
    return part >= 0 && static_cast<size_t>(part) < params_.size() ? doc::pluginParamName(params_[static_cast<size_t>(part)]) : std::string();
  }
  // PB.7: a wire into a param shown as a knob ends on the knob.
  std::optional<ControlAnchor> controlAnchor(std::string_view param) const override {
    (void)sync();
    const std::optional<uint32_t> id = doc::pluginParamId(param);
    for (size_t i = 0; id && i < params_.size(); ++i)
      if (params_[i] == *id) {
        ControlAnchor a;
        a.at = pluginFaceKnobAt(i, params_.size(), block_.x);
        a.radius = kKnobR;
        a.clear = m::kPluginFaceCellW * 0.5f - 2.0f;
        return a;
      }
    return std::nullopt;
  }

private:
  static constexpr int32_t kButton = 1000, kConfigure = 1001;
  static constexpr float kDragPx = 200.0f;  // logical px for the whole range

  PluginEditors* editors() const noexcept { return view_.context().pluginEditors(); }
  bool canOpen() const {
    PluginEditors* pe = editors();
    return pe != nullptr && pe->hasEditor(device_);
  }
  Rect configureRect() const noexcept { return {block_.x - 18.0f, 2.0f, block_.x - 2.0f, 18.0f}; }  // BR.S: the title's right end
  std::string buttonLabel() const {
    if (PluginEditors* pe = editors(); pe != nullptr && pe->loading(device_)) return "Loading\xE2\x80\xA6";  // BR.S
    if (!canOpen()) return editors() == nullptr ? "Open editor" : "No editor";
    return view_.context().store().view().editorMode(device_.value) == doc::PluginEditorMode::Window ? "Show editor window" : "Open editor";
  }
  std::string buttonHelp() const {
    if (editors() == nullptr) return "Plugin editors are not available here.";
    if (!canOpen()) return "The plugin has no editor (or it is not loaded).";
    PluginEditors& pe = *editors();
    const doc::PluginEditorMode now = view_.context().store().view().editorMode(device_.value);
    if (now == doc::PluginEditorMode::Window) return "Brings its editor window to the front.";
    if (pe.windowOnly(device_) || now == doc::PluginEditorMode::Node)
      return "Opens its editor in a window (it cannot be shown inside the node).";
    return "Shows its editor inside this node.";
  }
  // The params shown and their labels, again when the document changed (a knob exposed, a rename, PB.7: a param
  // configured, automated, wired or mapped).
  const doc::Device* sync() const {
    const doc::Snapshot& s = view_.context().doc();
    const doc::DeviceLoc loc = s != nullptr ? doc::findDevice(*s, device_) : doc::DeviceLoc{};
    if (loc.device == nullptr) return nullptr;
    const doc::Device* d = loc.device;
    if (s == synced_) return d;
    synced_ = s;
    params_ = pluginFaceParams(*d, doc::pluginStripParams(*s, *loc.track, *d), &more_);
    names_.clear();
    for (const uint32_t id : params_) {
      const doc::PluginParamRef* r = d->plugin != nullptr ? d->plugin->param(id) : nullptr;
      std::string n = r != nullptr ? r->name : doc::pluginParamName(id);
      if (n.size() > 9) n = n.substr(0, 8) + "…";
      names_.push_back(std::move(n));
    }
    return d;
  }
  doc::Binding binding(size_t i) const { return doc::controlBinding(device_, doc::pluginParamName(params_[i])); }
  // PB.7: knob i's range rings (just outside its arc) and the ring (knob, arc) under `l`.
  DepthTrack ringTrack(size_t i) const {
    return DepthTrack::rotary(pluginFaceKnobAt(i, params_.size(), block_.x), kKnobR + 3.0f, kArc0, kArcSpan, kDragPx);
  }
  std::optional<std::pair<size_t, size_t>> ringAt(Vec2 l) const {
    if (target_ == nullptr) return std::nullopt;
    (void)sync();
    for (size_t i = 0; i < params_.size(); ++i) {
      const size_t n = target_->depthArcs(binding(i)).size();
      if (n == 0) continue;
      if (const std::optional<size_t> k = depthArcAt(ringTrack(i), l, n)) return std::make_pair(i, *k);
    }
    return std::nullopt;
  }
  Rect buttonRect() const noexcept {
    const float y = m::kEditorTitleH + m::kPluginFaceInfoH + 2.0f;
    return {m::kPluginFacePad, y, block_.x - m::kPluginFacePad, y + m::kPluginFaceButtonH};
  }
  float knobsTop() const noexcept { return buttonRect().y1 + 4.0f; }
  Rect cellRect(size_t i) const noexcept {
    const size_t cols = std::min(m::kPluginFaceCols, std::max<size_t>(1, params_.size()));
    const float rowW = static_cast<float>(cols) * m::kPluginFaceCellW;
    const float x0 = (block_.x - rowW) * 0.5f + static_cast<float>(i % cols) * m::kPluginFaceCellW;
    const float y0 = knobsTop() + static_cast<float>(i / cols) * m::kPluginFaceCellH;
    return {x0, y0, x0 + m::kPluginFaceCellW, y0 + m::kPluginFaceCellH};
  }
  static bool inside(const Rect& r, Vec2 p) noexcept { return p.x >= r.x0 && p.x < r.x1 && p.y >= r.y0 && p.y < r.y1; }

  ProjectPatchView& view_;
  doc::DeviceId device_;
  Vec2 block_;
  std::unique_ptr<panel::PanelTarget> target_;
  FaceHost* host_ = nullptr;
  mutable doc::Snapshot synced_;  // the document the lists were made from (immutable: a change is a new one)
  mutable std::vector<uint32_t> params_;
  mutable std::vector<std::string> names_;
  mutable size_t more_ = 0;
  bool dragging_ = false;
  size_t drag_ = 0;
  ui::FineValue value_;
  DepthArcDrag depth_;  // PB.7
};

}  // namespace

std::vector<uint32_t> pluginFaceParams(const doc::Device& d, std::span<const uint32_t> strip, size_t* more) {
  std::vector<uint32_t> out;
  if (more != nullptr) *more = 0;
  if (d.plugin == nullptr) return out;
  size_t eligible = 0;
  // SV.1b: every param the user put in the strip has its knob, however many (pluginStripParams: those come first).
  const size_t knobs = std::max(m::kPluginFaceKnobs, std::min(strip.size(), d.configured.size()));
  for (const uint32_t id : strip) {  // PB.7: the strip first (whatever its flags: the user chose it)
    ++eligible;
    if (out.size() < knobs) out.push_back(id);
  }
  for (const bool exposed : {true, false})
    for (const doc::PluginParamRef& r : d.plugin->params) {
      if ((r.flags & kHiddenFlags) != 0) continue;
      // (a 2000-param synth with nothing exposed: no name built per param)
      if ((!d.params.empty() && d.param(doc::pluginParamName(r.id)) != nullptr) != exposed) continue;
      if (!strip.empty() && std::find(strip.begin(), strip.end(), r.id) != strip.end()) continue;
      ++eligible;
      if (out.size() < knobs) out.push_back(r.id);
    }
  if (more != nullptr) *more = eligible - out.size();
  return out;
}

ui::Vec2 pluginFaceKnobAt(size_t i, size_t count, float blockW) {
  const size_t cols = std::min(m::kPluginFaceCols, std::max<size_t>(1, count));
  const float rowW = static_cast<float>(cols) * m::kPluginFaceCellW;
  const float x0 = (blockW - rowW) * 0.5f + static_cast<float>(i % cols) * m::kPluginFaceCellW;
  const float top = m::kEditorTitleH + m::kPluginFaceInfoH + 2.0f + m::kPluginFaceButtonH + 4.0f;
  const float y0 = top + static_cast<float>(i / cols) * m::kPluginFaceCellH;
  return {x0 + m::kPluginFaceCellW * 0.5f, y0 + 4.0f + kKnobR};
}

ui::Vec2 pluginFaceSize(const doc::Device& d, std::span<const uint32_t> strip) {
  size_t more = 0;
  const size_t n = pluginFaceParams(d, strip, &more).size();
  const size_t cols = std::min(m::kPluginFaceCols, std::max<size_t>(1, n)), rows = n == 0 ? 0 : (n + cols - 1) / cols;
  const float w = std::max(m::kPluginFaceMinW, static_cast<float>(cols) * m::kPluginFaceCellW + 2.0f * m::kPluginFacePad);
  const float knobs = n == 0 ? 20.0f : static_cast<float>(rows) * m::kPluginFaceCellH;
  const float h = m::kEditorTitleH + m::kPluginFaceInfoH + 2.0f + m::kPluginFaceButtonH + 4.0f + knobs + (more > 0 ? m::kPluginFaceMoreH : 0.0f) + 4.0f;
  return {std::ceil(w / 4.0f) * 4.0f, std::ceil(h / 4.0f) * 4.0f};
}

void openPluginEditor(ViewContext& ctx, doc::DeviceId d) {
  PluginEditors* pe = ctx.pluginEditors();
  if (pe == nullptr || !pe->hasEditor(d)) return;
  // In a Window already: raised (setMode Window again). A node that could not show it (the plugin's flag, or Node asked
  // and not shown: it failed to open there): its Window. Else in the node.
  const doc::PluginEditorMode now = ctx.store().view().editorMode(d.value);
  // BIGSET-1: a plugin that is asleep did not fail to open there: its node was never tried.
  const bool window = now == doc::PluginEditorMode::Window || (now == doc::PluginEditorMode::Node && !pe->asleep(d)) || pe->windowOnly(d);
  pe->setMode(d, window ? doc::PluginEditorMode::Window : doc::PluginEditorMode::Node);
}

void pluginBlockInfo(ViewContext& ctx, const doc::Device& d, std::string& title, std::string& body) {
  title = deviceTitle(d);
  body = vendorLine(d) + " plugin";
  if (d.plugin != nullptr && !d.plugin->version.empty()) body += " " + d.plugin->version;
  body += ". Click selects it, drag moves it; ";
  PluginEditors* pe = ctx.pluginEditors();
  if (pe != nullptr && pe->hasEditor(d.id)) {
    switch (ctx.store().view().editorMode(d.id.value)) {
      case doc::PluginEditorMode::Node: body += "its editor is shown in the node (click into it to use it)."; break;
      case doc::PluginEditorMode::Window: body += "double-click brings its editor window to the front."; break;
      case doc::PluginEditorMode::Off:
        body += pe->windowOnly(d.id) ? "double-click opens its editor in a window." : "double-click opens its editor in the node.";
        break;
    }
    body += " Right-click → Editor: Off / Window / In Node.";
  } else {
    body += pe == nullptr ? "no plugin editors here." : "it has no editor (or it is not loaded).";
  }
}

std::unique_ptr<Face> makePluginFace(ProjectPatchView& view, doc::DeviceId device, Vec2 block, std::unique_ptr<panel::PanelTarget> target) {
  return std::make_unique<PluginFace>(view, device, block, std::move(target));
}

}  // namespace pq::views::project_patch
