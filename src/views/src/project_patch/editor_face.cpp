// VP.6: a plugin device's NODE EDITOR (docs/plans/VP.md "Editors (VP.6)"): the block of a plugin device in Node mode is
// drawn as this face — a title strip (the device's name, a button that pops the editor out into its window, one that
// closes it) over the editor's picture (the hidden editor window's newest captured frame, a texture the editor host
// keeps on the GPU, drawn as one textured quad at any zoom: mip-mapped, so a zoomed-out editor stays smooth). Pointer
// events over the picture and the wheel while the face holds the canvas's key focus (it was clicked into: Q?-VP-l) go
// to the editor through the host (pq/views/plugin_editors.h), in the editor's own world units; a drag keeps its target
// until the button is released wherever the pointer goes. KB.2 (user 2026-12-05: clicking a plugin lost the keyboard):
// clicked into, the app keeps the keys (the computer MIDI keyboard, shortcuts) and the editor gets the ones nothing in
// the app used (onLeftoverKey); the strip's keys button gives the editor every key and typed text (a preset name) until
// it is pressed again, Esc, or a press elsewhere. The bottom-right corner resizes a resizable
// editor. Shown ↔ hidden is the capture session's life (setShown); a settled zoom asks the editor to draw at it
// (prepare → zoomSettled). Idle: nothing runs; a new frame from the capture wakes the face (faceNeedsUpdate).
// PB.5: the node's editor area is its OWN size in world units (Device::editorW / H, else the editor's own size): it
// scales with the zoom like any block and nothing else changes it. The picture is scaled to fit it; pointer points
// are mapped through it to the editor's own units. The bottom-right grip resizes it (any editor: a resizable one is
// asked for the size, the others keep their aspect and are scaled), one SetEditorSize at the release (one undo step);
// a double-click on the grip gives the editor its own size back.
// PB.7 (docs/plans/PB.md PB.7; user: "a list of every enabled/configured control should appear below the vst as a
// slider, that way the cables that modulate will connect to there"): under the picture the PARAMETER STRIP — one row
// per strip param (doc::pluginStripParams: the configured ones in order, then the automated, wired and mapped ones):
// its name, a horizontal slider (drag sideways anywhere on the row, Shift: fine, double-click: the default; one undo
// step per drag), its value; a Depth cable's range bands (depth_arcs.h), a wire dropped on a row drives that param
// (paramAt) and a wire into it ends on the slider's handle (controlAnchor). Right-click a row: the block's menu with
// Remove from Strip. The strip's rows grow the node (the layout's pluginStripHeight). The title's Configure toggle
// (left of the keys button): while it is on, a param touched in the plugin joins the strip (ViewContext::
// pluginParamTouched).

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

#include "internal.h"
#include "pq/document/commands.h"
#include "pq/document/model.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/depth_arcs.h"
#include "pq/views/panel/element.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/theme.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/view_context.h"

namespace pq::views::project_patch {

namespace {

using ui::Rect;
using ui::Vec2;

constexpr float kTitle = metrics::kEditorTitleH;
constexpr float kButton = 16.0f;  // the strip's square buttons (world units)
constexpr float kGrip = 12.0f;    // the resize corner

enum Part : int32_t { kEditor = 1, kPopOut = 2, kClose = 3, kResize = 4, kKeys = 5, kConfigure = 6, kRow0 = 100 };
namespace m = metrics;
constexpr float kRowDragPx = 200.0f;  // a strip slider's whole travel (logical px, at least: the groove's width wins)

class EditorFace final : public Face {
public:
  EditorFace(ProjectPatchView& view, doc::DeviceId device, Vec2 editor, Vec2 block, std::unique_ptr<panel::PanelTarget> target)
      : view_(view), device_(device), editor_(editor), block_({std::max(block.x, editor.x), std::max(block.y, editor.y + kTitle)}),
        target_(std::move(target)) {}
  ~EditorFace() override {
    if (PluginEditors* pe = editors()) {
      pe->setFrameListener(device_, this, {});
      if (shown_) pe->setShown(device_, false);
      if (typing_) pe->focus(device_, false);
    }
  }

  Vec2 worldSize() const noexcept override { return block_; }
  // PB.5: the block as it is drawn now (the resize preview while the grip is dragged)
  Vec2 blockNow() const noexcept {
    if (!resizing_) return block_;
    const float sh = pluginStripHeight(strip_.size());
    return {std::max(preview_.x, strip_.empty() ? 0.0f : m::kStripMinW), preview_.y + kTitle + sh};
  }
  FaceShape shape() const noexcept override {
    FaceShape s;
    s.radius = 4.0f;
    return s;
  }

  void paintLive(ui::FacePainter& p, const FaceEnv& env) override {
    if (env.theme == nullptr) return;
    const ui::Theme& th = *env.theme;
    (void)sync();
    const Vec2 block = blockNow();
    p.roundedRect({0.0f, 0.0f, block.x, block.y}, 4.0f, th.face.body);
    // The title strip: the device's name, keys, pop-out and close.
    p.roundedRect({0.0f, 0.0f, block.x, kTitle}, 4.0f, focused_ ? th.face.track : th.face.frame);
    const std::string name = title();
    p.textAligned({6.0f, kTitle * 0.5f}, name, 11.0f, th.face.ink, 0.0f);
    button(p, configureRect(), kConfigure, th);
    button(p, keysRect(), kKeys, th);
    button(p, popOutRect(), kPopOut, th);
    button(p, closeRect(), kClose, th);
    {  // keys glyph: a small keyboard (lit while the editor has every key)
      const Rect k = keysRect();
      if (typing_) p.roundedRect(k, 3.0f, th.circuit.selected);
      const ui::Rgba ink = typing_ ? th.face.body : th.face.ink;
      const Rect b{k.x0 + 2.5f, k.y0 + 4.5f, k.x1 - 2.5f, k.y1 - 4.5f};
      p.line({b.x0, b.y0}, {b.x1, b.y0}, 1.0f, ink);
      p.line({b.x1, b.y0}, {b.x1, b.y1}, 1.0f, ink);
      p.line({b.x1, b.y1}, {b.x0, b.y1}, 1.0f, ink);
      p.line({b.x0, b.y1}, {b.x0, b.y0}, 1.0f, ink);
      for (int i = 1; i <= 3; ++i) {  // a row of keys, then the space bar
        const float x = b.x0 + (b.x1 - b.x0) * static_cast<float>(i) / 4.0f;
        p.line({x - 0.6f, b.y0 + 2.2f}, {x + 0.6f, b.y0 + 2.2f}, 1.2f, ink);
      }
      p.line({b.x0 + 3.0f, b.y1 - 2.0f}, {b.x1 - 3.0f, b.y1 - 2.0f}, 1.0f, ink);
    }
    {  // PB.7: the Configure glyph — three sliders (lit while a param touched in the plugin joins the strip)
      const Rect k = configureRect();
      const bool on = configuring();
      if (on) p.roundedRect(k, 3.0f, th.circuit.selected);
      const ui::Rgba ink = on ? th.face.body : th.face.ink;
      for (int i = 0; i < 3; ++i) {
        const float y = k.y0 + 4.5f + 3.5f * static_cast<float>(i);
        p.line({k.x0 + 3.0f, y}, {k.x1 - 3.0f, y}, 1.0f, ink);
        const float x = k.x0 + 5.0f + 3.0f * static_cast<float>((i * 2) % 3);
        p.disc({x, y}, 1.6f, ink);
      }
    }
    {  // pop-out glyph: a small box with an arrow; close: ×
      const Rect r = popOutRect();
      p.line({r.x0 + 4, r.y0 + 6}, {r.x0 + 4, r.y1 - 4}, 1.2f, th.face.ink);
      p.line({r.x0 + 4, r.y1 - 4}, {r.x1 - 6, r.y1 - 4}, 1.2f, th.face.ink);
      p.line({r.x0 + 8, r.y1 - 8}, {r.x1 - 4, r.y0 + 4}, 1.2f, th.face.ink);
      p.line({r.x1 - 9, r.y0 + 4}, {r.x1 - 4, r.y0 + 4}, 1.2f, th.face.ink);
      p.line({r.x1 - 4, r.y0 + 4}, {r.x1 - 4, r.y0 + 9}, 1.2f, th.face.ink);
      const Rect c = closeRect();
      p.line({c.x0 + 4, c.y0 + 4}, {c.x1 - 4, c.y1 - 4}, 1.4f, th.face.ink);
      p.line({c.x1 - 4, c.y0 + 4}, {c.x0 + 4, c.y1 - 4}, 1.4f, th.face.ink);
    }
    // The editor's picture (one textured quad), or its plate until the first frame.
    const Rect area = editorRect();
    const ui::FaceTransform& t = p.transform();
    const Vec2 a = t.map({area.x0, area.y0}), b = t.map({area.x1, area.y1});
    const Rect dev{a.x, a.y, b.x, b.y};
    PluginEditors* pe = editors();
    drawnAt_ = dev;  // VP.13b (L23): only remembered here; the host learns it in update() / onPointer (no side effect)
    bool drawn = false;
    if (pe != nullptr && p.images() != nullptr)
      if (const std::optional<PluginEditors::Picture> pic = pe->picture(device_, *p.images())) {
        p.drawList().addImage(pic->texture, dev, {0.0f, 0.0f}, pic->uv1);
        drawn = true;
      }
    if (!drawn) {
      p.roundedRect(area, 0.0f, th.face.track);
      p.textAligned({area.x0 + (area.x1 - area.x0) * 0.5f, area.y0 + (area.y1 - area.y0) * 0.5f},
                    pe != nullptr && pe->hasEditor(device_) ? "Opening editor…" : "No editor", 12.0f, th.face.ink, 0.5f);
    }
    paintStrip(p, env, th, block);
    {  // the grip (PB.5: every node editor): three short diagonals in the picture's corner, over it
      const float x1 = area.x1 - 2.0f, y1 = area.y1 - 2.0f;
      const ui::Rgba gc = hovered_ == kResize || resizing_ ? th.face.ink : th.face.frame;
      for (int i = 1; i <= 3; ++i)
        p.line({x1 - 3.0f * static_cast<float>(i), y1}, {x1, y1 - 3.0f * static_cast<float>(i)}, 1.2f, gc);
    }
    if (env.selected || (env.hovered && hovered_ == kFrame) || resizing_) {
      const ui::Rgba c = env.selected || resizing_ ? th.circuit.selected : th.circuit.hover;
      p.line({0, 0}, {block.x, 0}, 1.5f, c);
      p.line({block.x, 0}, {block.x, block.y}, 1.5f, c);
      p.line({block.x, block.y}, {0, block.y}, 1.5f, c);
      p.line({0, block.y}, {0, 0}, 1.5f, c);
    }
  }
  void liveRects(std::vector<Rect>& out) const override {
    const Vec2 b = blockNow();
    out.push_back({0.0f, 0.0f, std::max(b.x, block_.x), std::max(b.y, block_.y)});
  }

  void attach(FaceHost* host) override {
    host_ = host;
    if (PluginEditors* pe = editors()) {
      if (host != nullptr)
        pe->setFrameListener(device_, this, [this] {
          if (host_ != nullptr) host_->faceNeedsUpdate(*this);
        });
      else
        pe->setFrameListener(device_, this, {});
    }
  }
  bool update(double /*now*/) override {
    PluginEditors* pe = editors();
    if (pe != nullptr) place(*pe, drawnAt_);
    return pe != nullptr && pe->framePending(device_);
  }
  double nextWake() const noexcept override { return std::numeric_limits<double>::infinity(); }
  void setShown(bool shown) override {
    if (shown == shown_) return;
    shown_ = shown;
    if (PluginEditors* pe = editors()) pe->setShown(device_, shown);
  }
  bool needsPrepare(float pxPerUnit) const noexcept override { return pxPerUnit != preparedAt_; }
  bool prepare(float pxPerUnit) override {
    preparedAt_ = pxPerUnit;
    if (PluginEditors* pe = editors()) pe->zoomSettled(device_, pxPerUnit);
    return false;
  }

  int32_t hitTest(Vec2 l, float /*pxPerUnit*/) const noexcept override {
    if (l.x < 0.0f || l.y < 0.0f || l.x > block_.x || l.y > block_.y) return kNone;
    sync();
    if (inside(configureRect(), l)) return kConfigure;
    if (inside(keysRect(), l)) return kKeys;
    if (inside(popOutRect(), l)) return kPopOut;
    if (inside(closeRect(), l)) return kClose;
    const Rect ea = editorRect();
    if (l.x >= ea.x1 - kGrip && l.x <= ea.x1 && l.y >= ea.y1 - kGrip && l.y <= ea.y1) return kResize;  // PB.5: every node editor
    if (inside(ea, l)) return kEditor;
    if (const int32_t r = rowAt(l); r >= 0) return kRow0 + r;  // PB.7: a strip row
    return kFrame;
  }

  bool altPress(Vec2 l, float /*pxPerUnit*/ = 0.0f) const override { return bandAt(l).has_value(); }
  bool onPointer(const FacePointer& e) override {
    if (stripPointer(e)) return true;  // PB.7: the strip's sliders and range bands
    PluginEditors* pe = editors();
    if (pe == nullptr) return false;
    {  // VP.13b (L23): where the editor area is now, from the event (device px = origin + local · pxPerUnit)
      const Vec2 o{e.device.x - e.local.x * e.pxPerUnit, e.device.y - e.local.y * e.pxPerUnit};
      const Rect a = editorRect();
      place(*pe, {o.x + a.x0 * e.pxPerUnit, o.y + a.y0 * e.pxPerUnit, o.x + a.x1 * e.pxPerUnit, o.y + a.y1 * e.pxPerUnit});
    }
    const Vec2 at = toEditor(*pe, e.local);
    using K = FacePointer::Kind;
    if (resizing_) {
      if (e.kind == K::Move || e.kind == K::Up) {
        preview_ = resizeTo(*pe, {resizeFrom_.x + (e.device.x - pressDevice_.x) / e.pxPerUnit,
                                  resizeFrom_.y + (e.device.y - pressDevice_.y) / e.pxPerUnit});
        if (e.kind == K::Up) {
          resizing_ = false;
          commitSize(*pe, preview_);  // (this face is replaced by one of the new size)
        } else if (host_ != nullptr) {
          host_->faceNeedsUpdate(*this);
        }
      }
      return true;
    }
    if (dragging_) {
      if (e.kind == K::Move || e.kind == K::Up) {
        PluginEditors::Pointer q;
        q.kind = e.kind == K::Move ? PluginEditors::Pointer::Kind::Move : PluginEditors::Pointer::Kind::Up;
        q.at = at;
        q.button = e.kind == K::Up ? e.button : dragButton_;
        q.mods = e.mods;
        (void)pe->pointer(device_, q);
        if (e.kind == K::Up && e.button == dragButton_) dragging_ = false;
      }
      return true;
    }
    const int32_t part = hitTest(e.local, e.pxPerUnit);
    switch (e.kind) {
      case K::Down:
        if (part == kConfigure) {  // PB.7
          if (e.button != ui::PointerButton::Left) return false;
          const bool on = !configuring();
          view_.context().setPluginConfiguring(device_, on);
          view_.context().setStatus(on ? "Configure on: a parameter you touch in the plugin joins the strip under it"
                                       : "Configure off");
          if (host_ != nullptr) host_->faceNeedsUpdate(*this);
          return true;
        }
        if (part == kKeys) {  // KB.2: every key to the editor (typing into it), or back to app-first
          if (e.button != ui::PointerButton::Left) return false;
          focused_ = true;
          setTyping(*pe, !typing_);
          return true;
        }
        if (part == kPopOut || part == kClose) {
          if (e.button != ui::PointerButton::Left) return false;
          pe->setMode(device_, part == kPopOut ? doc::PluginEditorMode::Window : doc::PluginEditorMode::Off);
          return true;
        }
        if (part == kResize && e.button == ui::PointerButton::Left) {
          if (e.clicks >= 2) {  // PB.5: the editor's own size again
            (void)view_.context().store().dispatch(doc::SetEditorSize{device_, 0.0f, 0.0f});
            return true;
          }
          resizing_ = true;
          resizeFrom_ = editor_;
          preview_ = editor_;
          pressDevice_ = e.device;
          return true;
        }
        if (part != kEditor) return false;
        {
          if (!focused_) {
            focused_ = true;
            if (host_ != nullptr) host_->faceNeedsUpdate(*this);
          }
          PluginEditors::Pointer q;
          q.kind = PluginEditors::Pointer::Kind::Down;
          q.at = at;
          q.button = e.button;
          q.clicks = e.clicks;
          q.mods = e.mods;
          dragging_ = pe->pointer(device_, q);
          dragButton_ = e.button;
          return true;  // a right press too: the editor's own menu, not the node's
        }
      case K::Move: {
        if (part != kEditor) {
          if (hoverInside_) {
            hoverInside_ = false;
            PluginEditors::Pointer q;
            q.kind = PluginEditors::Pointer::Kind::Leave;
            (void)pe->pointer(device_, q);
          }
          return false;
        }
        hoverInside_ = true;
        PluginEditors::Pointer q;
        q.kind = PluginEditors::Pointer::Kind::Move;
        q.at = at;
        q.mods = e.mods;
        (void)pe->pointer(device_, q);
        return false;  // the picture repaints when the editor draws (a new frame)
      }
      case K::Wheel: {
        // The wheel turns the editor's controls only while it holds the keys (clicked into); otherwise the canvas pans
        // and zooms over it as over any block.
        if (!focused_ || part != kEditor) return false;
        PluginEditors::Pointer q;
        q.kind = PluginEditors::Pointer::Kind::Wheel;
        q.at = at;
        q.wheel = e.wheel;
        q.mods = e.mods;
        return pe->pointer(device_, q);
      }
      case K::Leave: {
        if (hoverInside_) {
          hoverInside_ = false;
          PluginEditors::Pointer q;
          q.kind = PluginEditors::Pointer::Kind::Leave;
          (void)pe->pointer(device_, q);
        }
        return false;
      }
      case K::Up: return false;
    }
    return false;
  }
  bool dragging() const noexcept override { return dragging_ || resizing_ || rowDrag_ || depth_.active(); }
  bool onKey(const ui::KeyEvent& e) override {
    PluginEditors* pe = editors();
    if (pe == nullptr || !typing_) return false;  // KB.2: app first (onLeftoverKey)
    if (e.key == ui::key::kEscape) {  // Q?-VP-l: Esc gives the keys back to the app
      if (e.down) setTyping(*pe, false);
      return true;
    }
    return pe->key(device_, e);
  }
  bool onLeftoverKey(const ui::KeyEvent& e) override {
    PluginEditors* pe = editors();
    return pe != nullptr && focused_ && !typing_ && pe->key(device_, e);
  }
  bool onText(const ui::TextEvent& e) override {
    PluginEditors* pe = editors();
    return pe != nullptr && typing_ && pe->text(device_, e.text());
  }
  bool wantsText() const noexcept override { return typing_; }
  void focusLost() override {
    if (!focused_) return;
    focused_ = false;
    if (PluginEditors* pe = editors(); pe != nullptr && typing_) setTyping(*pe, false);
    if (host_ != nullptr) host_->faceNeedsUpdate(*this);
  }
  void cancelDrag() override {
    if (dragging_)
      if (PluginEditors* pe = editors()) {
        PluginEditors::Pointer q;
        q.kind = PluginEditors::Pointer::Kind::Up;
        q.button = dragButton_;
        (void)pe->pointer(device_, q);
      }
    dragging_ = false;
    if (rowDrag_ && target_ != nullptr) target_->cancel();  // PB.7
    rowDrag_ = false;
    if (target_ != nullptr) depth_.cancel(*target_);
    if (resizing_)  // PB.5: back to the node's size (a resizable editor followed the drag)
      if (PluginEditors* pe = editors(); pe != nullptr && pe->canResize(device_)) (void)pe->resize(device_, editor_, true);
    resizing_ = false;
    if (host_ != nullptr) host_->faceNeedsUpdate(*this);
  }
  ui::Cursor cursor(int32_t part) const noexcept override {
    if (part == kEditor) {
      PluginEditors* pe = editors();
      return pe != nullptr ? pe->cursor(device_) : ui::Cursor::Arrow;
    }
    if (part == kResize) return ui::Cursor::ResizeNWSE;
    if (part == kKeys || part == kPopOut || part == kClose || part == kConfigure) return ui::Cursor::Pointer;
    if (part >= kRow0) return ui::Cursor::ResizeEW;
    return Face::cursor(part);
  }
  void describe(int32_t part, std::string& title, std::string& body) const override {
    title = this->title();
    if (part >= kRow0) {  // PB.7: a strip row
      (void)sync();
      const size_t i = static_cast<size_t>(part - kRow0);
      if (i >= strip_.size()) return;
      title += ": " + names_[i];
      const doc::Binding b = binding(i);
      body = target_ != nullptr ? target_->format(b, target_->position(b)) + ". " : std::string();
      body += "Drag sideways to change it (Shift: fine), double-click for its default; a wire dropped here drives it. "
              "Right-click → Remove from Strip.";
      if (target_ != nullptr)
        if (const std::string help = depthArcsHelp(target_->depthArcs(b), *target_); !help.empty()) body = help + body;
      return;
    }
    switch (part) {
      case kConfigure:
        body = configuring() ? "Configure is on: a parameter you touch in the plugin's editor joins the strip under it. "
                               "Click to turn it off."
                             : "Configure: while on, a parameter you touch in the plugin's editor joins the strip under it "
                               "(a slider cables can drive). Automated, wired and mapped parameters show there anyway.";
        break;
      case kKeys:
        body = typing_ ? "The editor has every key (typing into it). Click, Esc or a click elsewhere: the app has them again."
                       : "Give the editor every key, to type into it (a preset name). Otherwise the app keeps the keys "
                         "(the computer keyboard, shortcuts) and the editor gets the ones the app does not use.";
        break;
      case kPopOut: body = "Open the editor in its own window."; break;
      case kClose: body = "Close the editor (Editor: Off)."; break;
      case kResize:
        body = "Drag to resize the node (one undo step): a plugin that resizes is asked for the size, any other is "
               "scaled. Double-click: the editor's own size.";
        break;
      case kFrame: {  // PB.4: the title strip and the frame: what the block is
        const doc::Snapshot& s = view_.context().doc();
        if (const doc::Device* d = s != nullptr ? doc::findDevice(*s, device_).device : nullptr) pluginBlockInfo(view_.context(), *d, title, body);
        break;
      }
      default:
        body = "The plugin's editor. Click into it: the wheel turns its controls and it gets the keys the app does "
               "not use; the keys button in the title gives it every key.";
    }
  }

  // PB.7: the strip rows' params (a wire dropped on a row drives it; a wire into one ends on its handle).
  std::string paramAt(Vec2 local) const override {
    (void)sync();
    const int32_t r = rowAt(local);
    return r >= 0 ? doc::pluginParamName(strip_[static_cast<size_t>(r)]) : std::string();
  }
  std::optional<ControlAnchor> controlAnchor(std::string_view param) const override {
    (void)sync();
    const std::optional<uint32_t> id = doc::pluginParamId(param);
    for (size_t i = 0; id && i < strip_.size(); ++i)
      if (strip_[i] == *id) {
        const Rect g = pluginStripGroove(i, stripTop(), blockNow().x);
        const float t = target_ != nullptr ? static_cast<float>(std::clamp(target_->position(binding(i)), 0.0, 1.0)) : 0.0f;
        ControlAnchor a;
        a.at = {g.x0 + (g.x1 - g.x0) * t, (g.y0 + g.y1) * 0.5f};
        a.radius = 4.0f;
        return a;
      }
    return std::nullopt;
  }

private:
  PluginEditors* editors() const noexcept { return view_.context().pluginEditors(); }
  bool configuring() const noexcept { return view_.context().pluginConfiguring(device_); }
  // PB.7: the strip's params and their names, again when the document changed.
  void sync() const {
    const doc::Snapshot& s = view_.context().doc();
    if (s == synced_) return;
    synced_ = s;
    strip_.clear();
    names_.clear();
    const doc::DeviceLoc loc = s != nullptr ? doc::findDevice(*s, device_) : doc::DeviceLoc{};
    if (loc.device == nullptr) return;
    strip_ = doc::pluginStripParams(*s, *loc.track, *loc.device);
    for (const uint32_t id : strip_) {
      const doc::PluginParamRef* r = loc.device->plugin != nullptr ? loc.device->plugin->param(id) : nullptr;
      names_.push_back(r != nullptr && !r->name.empty() ? r->name : doc::pluginParamName(id));
    }
  }
  doc::Binding binding(size_t i) const { return doc::controlBinding(device_, doc::pluginParamName(strip_[i])); }
  float stripTop() const noexcept { return editorRect().y1; }
  int32_t rowAt(Vec2 l) const noexcept {
    const float top = stripTop();
    for (size_t i = 0; i < strip_.size(); ++i)
      if (inside(pluginStripRow(i, top, blockNow().x), l)) return static_cast<int32_t>(i);
    return -1;
  }
  DepthTrack bandTrack(size_t i) const {
    const Rect g = pluginStripGroove(i, stripTop(), blockNow().x);
    const float cy = (g.y0 + g.y1) * 0.5f;
    return DepthTrack::linear({g.x0, cy}, {g.x1, cy}, {0.0f, 1.0f}, 4.0f, kRowDragPx);
  }
  // The range band (row, arc) under `l`.
  std::optional<std::pair<size_t, size_t>> bandAt(Vec2 l) const {
    if (target_ == nullptr) return std::nullopt;
    (void)sync();
    for (size_t i = 0; i < strip_.size(); ++i) {
      const size_t n = target_->depthArcs(binding(i)).size();
      if (n == 0) continue;
      if (const std::optional<size_t> k = depthArcAt(bandTrack(i), l, n)) return std::make_pair(i, *k);
    }
    return std::nullopt;
  }
  void paintStrip(ui::FacePainter& p, const FaceEnv& env, const ui::Theme& th, Vec2 block) const {
    if (strip_.empty()) return;
    const float top = stripTop();
    p.line({0.0f, top}, {block.x, top}, 1.0f, th.face.frame);
    for (size_t i = 0; i < strip_.size(); ++i) {
      const Rect row = pluginStripRow(i, top, block.x);
      const Rect g = pluginStripGroove(i, top, block.x);
      const doc::Binding b = binding(i);
      const bool hot = hovered_ == kRow0 + static_cast<int32_t>(i) || (rowDrag_ && drag_ == i);
      if (hot) p.roundedRect({row.x0 + 2.0f, row.y0, row.x1 - 2.0f, row.y1}, 3.0f, th.face.hover);
      const float cy = (row.y0 + row.y1) * 0.5f;
      std::string name = names_[i];
      const float nameW = g.x0 - 10.0f;
      if (name.size() > 2 && static_cast<float>(name.size()) * 5.6f > nameW) {
        const size_t keep = std::max<size_t>(1, static_cast<size_t>(nameW / 5.6f) - 1);
        if (keep < name.size()) name = name.substr(0, keep) + "\xE2\x80\xA6";
      }
      p.textAligned({6.0f, cy}, name, 10.0f, th.face.ink, 0.0f);
      const double pos = target_ != nullptr ? std::clamp(target_->position(b), 0.0, 1.0) : 0.0;
      p.roundedRect(g, 2.0f, th.face.track);
      const float hx = g.x0 + (g.x1 - g.x0) * static_cast<float>(pos);
      if (pos > 0.0) p.roundedRect({g.x0, g.y0, hx, g.y1}, 2.0f, th.face.value);
      p.disc({hx, cy}, 4.0f, hot ? th.face.handle : th.face.hub);
      p.textAligned({block.x - 6.0f, cy}, target_ != nullptr ? target_->format(b, pos) : std::string(), 9.5f, th.face.tick, 1.0f);
      if (target_ != nullptr && !env.ghost) {
        const std::span<const DepthArc> arcs = target_->depthArcs(b);
        if (!arcs.empty()) paintDepthArcs(p, bandTrack(i), arcs, th.face.body, hot || (depth_.active() && drag_ == i));
      }
    }
  }
  // A press, drag and release on the strip (true: taken).
  bool stripPointer(const FacePointer& e) {
    using K = FacePointer::Kind;
    if (target_ == nullptr) return false;
    if (depth_.pointer(e, *target_)) return true;
    if (rowDrag_) {
      if (e.kind == K::Move || e.kind == K::Up) {
        const float scale = (e.mods & ui::mod::kShift) != 0 ? 0.1f : 1.0f;
        const Rect g = pluginStripGroove(drag_, stripTop(), blockNow().x);
        const float travel = std::max((g.x1 - g.x0) * e.pxPerUnit, kRowDragPx * 0.5f * e.uiScale);
        const double pos = std::clamp(from_ + static_cast<double>((e.device.x - press_.x) / travel) * scale, 0.0, 1.0);
        if (drag_ < strip_.size()) target_->setPosition(binding(drag_), pos);
        if (e.kind == K::Up) {
          rowDrag_ = false;
          target_->end();
        }
        if (host_ != nullptr) host_->faceNeedsUpdate(*this);
      }
      return true;
    }
    if (e.kind != K::Down || e.button != ui::PointerButton::Left) return false;
    (void)sync();
    if (const std::optional<std::pair<size_t, size_t>> r = bandAt(e.local)) {
      const std::span<const DepthArc> arcs = target_->depthArcs(binding(r->first));
      if (r->second < arcs.size()) {
        drag_ = r->first;
        depth_.press(e, bandTrack(r->first), arcs[r->second], *target_);
        return true;
      }
    }
    const int32_t row = rowAt(e.local);
    if (row < 0) return false;
    const size_t i = static_cast<size_t>(row);
    const doc::Binding b = binding(i);
    if (e.clicks >= 2) {
      target_->reset(b);
      return true;
    }
    drag_ = i;
    from_ = std::clamp(target_->position(b), 0.0, 1.0);
    press_ = e.device;
    target_->begin(b, "Change Plugin Param");
    rowDrag_ = true;
    return true;
  }
  // KB.2: the editor has every key (and may hold the Win32 focus: native text entry), or the app keeps them.
  void setTyping(PluginEditors& pe, bool on) {
    if (on == typing_) return;
    typing_ = on;
    pe.focus(device_, on);
    if (host_ != nullptr) host_->faceNeedsUpdate(*this);
  }
  void place(PluginEditors& pe, const Rect& r) {
    if (r.x1 <= r.x0 || (r.x0 == placed_.x0 && r.y0 == placed_.y0 && r.x1 == placed_.x1 && r.y1 == placed_.y1)) return;
    placed_ = r;
    pe.setPlacement(device_, r);
  }
  std::string title() const {
    const doc::Snapshot& s = view_.context().doc();
    const doc::Device* d = s != nullptr ? doc::findDevice(*s, device_).device : nullptr;
    if (d == nullptr) return "Plugin";
    if (!d->name.empty()) return d->name;
    return d->plugin != nullptr ? d->plugin->name : std::string("Plugin");
  }
  // PB.5: a face-local point → the editor's own world units (the picture is the editor scaled to editor_).
  Vec2 toEditor(PluginEditors& pe, Vec2 local) const {
    const Vec2 own = pe.nodeSize(device_).value_or(editor_);
    return {local.x * (editor_.x > 0.0f ? own.x / editor_.x : 1.0f), (local.y - kTitle) * (editor_.y > 0.0f ? own.y / editor_.y : 1.0f)};
  }
  // PB.5: the size a grip drag to `want` gives the node: within the document's bounds; an editor that cannot resize
  // keeps its aspect (its picture is scaled), a resizable one follows the drag (its constraints win).
  Vec2 resizeTo(PluginEditors& pe, Vec2 want) const {
    const auto clampSize = [](Vec2 v) {
      return Vec2{std::clamp(v.x, doc::kMinEditorSize, doc::kMaxEditorSize), std::clamp(v.y, doc::kMinEditorSize, doc::kMaxEditorSize)};
    };
    if (pe.canResize(device_)) return clampSize(pe.resize(device_, clampSize(want), false));
    const Vec2 own = pe.nodeSize(device_).value_or(editor_);
    if (own.x <= 0.0f || own.y <= 0.0f) return clampSize(want);
    float s = std::max(want.x / own.x, want.y / own.y);
    s = std::clamp(s, std::max(doc::kMinEditorSize / own.x, doc::kMinEditorSize / own.y),
                   std::min(doc::kMaxEditorSize / own.x, doc::kMaxEditorSize / own.y));
    return {own.x * s, own.y * s};
  }
  void commitSize(PluginEditors& pe, Vec2 size) {
    if (pe.canResize(device_)) size = pe.resize(device_, size, true);
    size = {std::clamp(std::round(size.x), doc::kMinEditorSize, doc::kMaxEditorSize),
            std::clamp(std::round(size.y), doc::kMinEditorSize, doc::kMaxEditorSize)};
    if (std::fabs(size.x - editor_.x) < 0.5f && std::fabs(size.y - editor_.y) < 0.5f) return;  // (a click: no step)
    (void)view_.context().store().dispatch(doc::SetEditorSize{device_, size.x, size.y});
  }
  Rect editorRect() const noexcept {
    const Vec2 sz = resizing_ ? preview_ : editor_;
    return {0.0f, kTitle, sz.x, kTitle + sz.y};
  }
  Rect closeRect() const noexcept {
    const float x = blockNow().x;
    return {x - kButton - 2.0f, 2.0f, x - 2.0f, 2.0f + kButton};
  }
  Rect popOutRect() const noexcept {
    const Rect c = closeRect();
    return {c.x0 - kButton - 2.0f, c.y0, c.x0 - 2.0f, c.y1};
  }
  Rect keysRect() const noexcept {
    const Rect o = popOutRect();
    return {o.x0 - kButton - 2.0f, o.y0, o.x0 - 2.0f, o.y1};
  }
  Rect configureRect() const noexcept {  // PB.7: left of the keys button
    const Rect k = keysRect();
    return {k.x0 - kButton - 2.0f, k.y0, k.x0 - 2.0f, k.y1};
  }
  static bool inside(const Rect& r, Vec2 p) noexcept { return p.x >= r.x0 && p.x < r.x1 && p.y >= r.y0 && p.y < r.y1; }
  void button(ui::FacePainter& p, const Rect& r, int32_t part, const ui::Theme& th) const {
    if (hovered_ == part) p.roundedRect(r, 3.0f, th.face.hover);
  }

  ProjectPatchView& view_;
  doc::DeviceId device_;
  Vec2 editor_, block_;
  FaceHost* host_ = nullptr;
  bool shown_ = false, focused_ = false, typing_ = false, dragging_ = false, resizing_ = false, hoverInside_ = false;
  ui::PointerButton dragButton_ = ui::PointerButton::Left;
  Vec2 resizeFrom_{0.0f, 0.0f}, pressDevice_{0.0f, 0.0f}, preview_{0.0f, 0.0f};
  Rect drawnAt_{0.0f, 0.0f, 0.0f, 0.0f}, placed_{0.0f, 0.0f, 0.0f, 0.0f};  // VP.13b: the last painted / told placement
  float preparedAt_ = 0.0f;
  // PB.7: the strip
  std::unique_ptr<panel::PanelTarget> target_;
  mutable doc::Snapshot synced_;
  mutable std::vector<uint32_t> strip_;
  mutable std::vector<std::string> names_;
  bool rowDrag_ = false;
  size_t drag_ = 0;
  double from_ = 0.0;
  Vec2 press_{0.0f, 0.0f};
  DepthArcDrag depth_;
};

}  // namespace

std::unique_ptr<Face> makeEditorFace(ProjectPatchView& view, doc::DeviceId device, Vec2 editor, Vec2 block,
                                     std::unique_ptr<panel::PanelTarget> target) {
  return std::make_unique<EditorFace>(view, device, editor, block, std::move(target));
}

// PB.7: the strip geometry (project_patch.h)

float pluginStripHeight(size_t rows) noexcept { return rows == 0 ? 0.0f : 2.0f * m::kStripPad + m::kStripRowH * static_cast<float>(rows); }

ui::Rect pluginStripRow(size_t i, float top, float blockW) noexcept {
  const float y0 = top + m::kStripPad + m::kStripRowH * static_cast<float>(i);
  return {0.0f, y0, blockW, y0 + m::kStripRowH};
}

ui::Rect pluginStripGroove(size_t i, float top, float blockW) noexcept {
  const ui::Rect r = pluginStripRow(i, top, blockW);
  const float x0 = 8.0f + (blockW - 16.0f) * m::kStripNameW, x1 = blockW - 8.0f - m::kStripValueW;
  const float cy = (r.y0 + r.y1) * 0.5f;
  return {x0, cy - 2.0f, std::max(x0 + 8.0f, x1), cy + 2.0f};
}



}  // namespace pq::views::project_patch
