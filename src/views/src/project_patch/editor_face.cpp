// VP.6: a plugin device's NODE EDITOR (docs/plans/VP.md "Editors (VP.6)"): the block of a plugin device in Node mode is
// drawn as this face — a title strip (the device's name, a button that pops the editor out into its window, one that
// closes it) over the editor's picture (the hidden editor window's newest captured frame, a texture the editor host
// keeps on the GPU, drawn as one textured quad at any zoom: mip-mapped, so a zoomed-out editor stays smooth). Pointer
// events over the picture and the wheel while the face holds the canvas's key focus (it was clicked into: Q?-VP-l) go
// to the editor through the host (pq/views/plugin_editors.h), in the editor's own world units; a drag keeps its target
// until the button is released wherever the pointer goes. KB.2 (user 2026-12-05: clicking a plugin lost the keyboard):
// clicked into, the app keeps the keys (the computer MIDI keyboard, shortcuts) and the editor gets the ones nothing in
// the app used (onLeftoverKey); the strip's keys button gives the editor every key and typed text (a preset name) until
// it is pressed again, Esc, or a press elsewhere. Shown ↔ hidden is the capture session's life (setShown); a settled
// zoom asks the editor to draw at it (prepare → zoomSettled). Idle: nothing runs; a new frame from the capture wakes the
// face (faceNeedsUpdate).
// PB.5: the node's editor area is its OWN size in world units (Device::editorW / H, else the editor's own size): it
// scales with the zoom like any block and nothing else changes it. The picture is scaled to fit it; pointer points
// are mapped through it to the editor's own units. The grip resizes it (any editor: a resizable one is asked for the
// size, the others keep their aspect and are scaled), one SetEditorSize at the release (one undo step); a double-click
// on the grip gives the editor its own size back.
// PB.7 (docs/plans/PB.md PB.7; user: "a list of every enabled/configured control should appear below the vst as a
// slider, that way the cables that modulate will connect to there"): under the picture the PARAMETER STRIP — one row
// per strip param (doc::pluginStripParams: the configured ones in order, then the automated, wired and mapped ones):
// its name, a horizontal slider, its value; a Depth cable's range bands (depth_arcs.h), a wire dropped on a row drives
// that param (paramAt) and a wire into it ends on the slider's handle (controlAnchor). The strip's rows grow the node
// (the layout's pluginStripHeight). The title's Configure toggle (left of the keys button): while it is on, a param
// touched in the plugin joins the strip (ViewContext::pluginParamTouched).
//
// BR.S (the audit of the PB.3 – PB.7 / KB.2 work):
//   identity  ONE face per device while it is a node editor, whatever its sizes (the scene's path is the prefix alone;
//             the sizes are read from the laid-out node at every attach: refreshSize). A size change used to make a new
//             face — in the middle of a press when Configure added a strip row for the knob just grabbed, or the
//             plugin resized itself: the canvas lost the press's face, the release never reached the editor and the
//             knob followed the pointer for good (audit finding 2), the session restarted, the keys were dropped.
//   plate     before the editor's first picture the block is its plate at the size it will have: "Loading <name>…"
//             while the plugin itself is being created (PluginEditors::loading), "Opening editor…" after; the last
//             picture of an editor closed and opened again (Window <-> Node) is shown dimmed until the new one.
//   grip      in a FOOT under the picture and the strip (metrics::kEditorFootH), not over the picture's bottom-right
//             corner: that is where plugins put their own resize handle, which could not be reached (finding 5).
//   focus     clicked into, the picture has a ring (the accent; the selection colour while it has every key);
//             Ctrl+wheel always zooms the canvas, whatever the editor holds (finding 11).
//   strip     the value text is the plugin's own ("-12.0 dB", "Saw": PluginEditors::paramText; finding 12) and the
//             names follow the plugin when it renames them (paramName / paramInfoSerial; finding 19); a row is dragged
//             only on its groove and handle — its name and value are the block's (grab the node there) — and a
//             configured row shows a × on hover that takes it off the strip (finding 15); names are cut to their
//             measured width, not an assumed 5.6 px a character (finding 22); what the rows show (names, bindings,
//             texts) is kept between paints (finding 21).
//   keys      the first printable key that reaches the editor without its keys button says so in the status line.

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
#include "pq/ui/fine_drag.h"
#include "pq/ui/theme.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/view_context.h"

namespace pq::views::project_patch {

namespace {

using ui::Rect;
using ui::Vec2;

constexpr float kTitle = metrics::kEditorTitleH;
constexpr float kFoot = metrics::kEditorFootH;
constexpr float kButton = 16.0f;  // the strip's square buttons (world units)
constexpr float kGripW = 16.0f;   // the resize grip: the foot's right end

enum Part : int32_t { kEditor = 1, kPopOut = 2, kClose = 3, kResize = 4, kKeys = 5, kConfigure = 6, kRow0 = 100, kRowX0 = 100000 };
namespace m = metrics;
constexpr float kRowDragPx = 200.0f;  // a strip slider's whole travel (logical px, at least: the groove's width wins)
constexpr float kRowXW = 14.0f;       // the room a removable row keeps at its right end for its ×

class EditorFace final : public Face {
public:
  EditorFace(ProjectPatchView& view, doc::DeviceId device, std::unique_ptr<panel::PanelTarget> target)
      : view_(view), device_(device), target_(std::move(target)) {
    refreshSize();
  }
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
    const float sh = pluginStripHeight(rows_.size());
    return {std::max(preview_.x, rows_.empty() ? 0.0f : m::kStripMinW), preview_.y + kTitle + sh + kFoot};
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
    paintPluginTitle(p, title_, th);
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
    paintConfigureGlyph(p, configureRect(), configuring(), th);  // PB.7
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
    const Vec2 mid{area.x0 + (area.x1 - area.x0) * 0.5f, area.y0 + (area.y1 - area.y0) * 0.5f};
    bool drawn = false;
    if (pe != nullptr && p.images() != nullptr)
      if (const std::optional<PluginEditors::Picture> pic = pe->picture(device_, *p.images())) {
        p.drawList().addImage(pic->texture, dev, {0.0f, 0.0f}, pic->uv1);
        drawn = true;
        if (pic->stale) {  // BR.S: the picture of before it was closed, under a veil, until the new one
          p.roundedRect(area, 0.0f, ui::setAlpha(th.face.body, 0.55f));
          p.textAligned(mid, "Opening editor\xE2\x80\xA6", 12.0f, th.face.ink, 0.5f);
        }
      }
    if (!drawn) {
      p.roundedRect(area, 0.0f, th.face.track);
      // BR.S: what it is waiting for — the plugin itself (it was just added: this plate is painted first, then it
      // loads), or its editor.
      std::string text = "No editor";
      if (pe != nullptr && pe->plateOnly()) text = title_;
      else if (pe != nullptr && pe->loading(device_)) text = "Loading " + title_ + "\xE2\x80\xA6";
      else if (pe != nullptr && pe->nodeSize(device_)) text = "Opening editor\xE2\x80\xA6";
      p.textAligned(mid, text, 12.0f, th.face.ink, 0.5f);
    }
    if (focused_) {  // BR.S (audit finding 11): clicked into: a ring round the picture (it takes the wheel and keys)
      const ui::Rgba rc = typing_ ? th.circuit.selected : th.face.value;
      const Rect r{area.x0 + 1.0f, area.y0 + 1.0f, area.x1 - 1.0f, area.y1 - 1.0f};
      p.line({r.x0, r.y0}, {r.x1, r.y0}, 2.0f, rc);
      p.line({r.x1, r.y0}, {r.x1, r.y1}, 2.0f, rc);
      p.line({r.x1, r.y1}, {r.x0, r.y1}, 2.0f, rc);
      p.line({r.x0, r.y1}, {r.x0, r.y0}, 2.0f, rc);
    }
    paintStrip(p, env, th, block);
    {  // the foot and its grip (BR.S: under the picture, never over it): three short diagonals in the block's corner
      const Rect g = gripRect();
      p.line({0.0f, g.y0}, {block.x, g.y0}, 1.0f, th.face.frame);
      const float x1 = g.x1 - 2.5f, y1 = g.y1 - 2.0f;
      const ui::Rgba gc = hovered_ == kResize || resizing_ ? th.face.ink : th.face.tick;
      for (int i = 1; i <= 3; ++i)
        p.line({x1 - 2.5f * static_cast<float>(i), y1}, {x1, y1 - 2.5f * static_cast<float>(i)}, 1.2f, gc);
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
    if (host != nullptr) refreshSize();  // BR.S: a new scene keeps this face: its node's sizes may be new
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
  // Under this an editor is a smudge: it is not opened for that (up to a second of this thread each) nor captured.
  float leastShownPx() const noexcept override { return 64.0f; }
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
    if (inside(gripRect(), l)) return kResize;  // PB.5: every node editor (BR.S: in the foot)
    if (inside(editorRect(), l)) return kEditor;
    // PB.7: a strip row — BR.S: its × (a configured row), its groove and handle (the slider); the rest is the block's.
    const float top = stripTop(), w = blockNow().x;
    for (size_t i = 0; i < rows_.size(); ++i) {
      if (!inside(pluginStripRow(i, top, w), l)) continue;
      if (rows_[i].removable && inside(removeRect(i), l)) return kRowX0 + static_cast<int32_t>(i);
      if (inside(grooveZone(i), l)) return kRow0 + static_cast<int32_t>(i);
      break;
    }
    return kFrame;
  }

  bool altPress(Vec2 l, float /*pxPerUnit*/ = 0.0f) const override { return bandAt(l).has_value(); }
  // BR23.A (ticket 2026-12-22_19-53-01): plugins use Alt+click and Alt+drag themselves (the plugin reads the key from
  // Windows; the editors live on this thread). The title, the strip and the foot keep the circuit's pan.
  bool ownsAlt(Vec2 l) const override { return hitTest(l, 1.0f) == kEditor; }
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
        const Vec2 want{resizeFrom_.x + (e.device.x - pressDevice_.x) / e.pxPerUnit, resizeFrom_.y + (e.device.y - pressDevice_.y) / e.pxPerUnit};
        if (e.kind == K::Up) {
          resizing_ = false;
          // The release asks for the size WANTED (a resizable editor: PluginEditors::resize with `done` always asks;
          // the steps before it may have been held back, so the preview is not it); others: the scaled size.
          commitSize(*pe, pe->canResize(device_) ? clampSize(want) : resizeTo(*pe, want));  // (the node is laid out again: refreshSize)
        } else {
          preview_ = resizeTo(*pe, want);
          if (host_ != nullptr) host_->faceNeedsUpdate(*this);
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
          togglePluginConfiguring(view_.context(), device_);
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
        // and zooms over it as over any block. BR.S (audit finding 11): Ctrl+wheel is always the canvas's zoom — a
        // clicked-into editor used to swallow it whether or not the plugin did anything with it.
        if (!focused_ || part != kEditor || (e.mods & ui::mod::kCtrl) != 0) return false;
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
    if (pe == nullptr || !focused_ || typing_) return false;
    const bool sent = pe->key(device_, e);
    // BR.S (audit finding 22): such a key reaches the editor as a key press only, no character: typing into a text box
    // of the plugin does nothing, silently. The first printable one of the session says where the keys button is.
    static bool hinted = false;  // (once a session)
    if (sent && !hinted && e.down && !e.repeat && e.key >= 0x20 && e.key < 0x7F && (e.mods & (ui::mod::kCtrl | ui::mod::kAlt)) == 0) {
      hinted = true;
      view_.context().setStatus("To type text into the plugin, turn on the keyboard button in its title bar (Esc gives the keys back)");
    }
    return sent;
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
    if (part == kKeys || part == kPopOut || part == kClose || part == kConfigure || part >= kRowX0) return ui::Cursor::Pointer;
    if (part >= kRow0) return ui::Cursor::ResizeEW;
    return Face::cursor(part);
  }
  void describe(int32_t part, std::string& title, std::string& body) const override {
    (void)sync();
    title = title_;
    if (part >= kRowX0) {  // BR.S: a strip row's ×
      const size_t i = static_cast<size_t>(part - kRowX0);
      if (i >= rows_.size()) return;
      title += ": " + rows_[i].name;
      body = "Take this parameter off the strip (the plugin keeps its value; undo brings the row back).";
      return;
    }
    if (part >= kRow0) {  // PB.7: a strip row's slider
      const size_t i = static_cast<size_t>(part - kRow0);
      if (i >= rows_.size()) return;
      title += ": " + rows_[i].name;
      body = target_ != nullptr ? valueText(i, std::clamp(target_->position(rows_[i].binding), 0.0, 1.0)) + ". " : std::string();
      body += "Drag the slider sideways to change it (Shift: fine), double-click for its default; a wire dropped on the row "
              "drives it. ";
      body += rows_[i].removable ? "The \xC3\x97 at its right end (or right-click \xE2\x86\x92 Remove from Strip) takes it off the strip."
                                 : "It shows here because it is automated, wired or mapped.";
      if (target_ != nullptr)
        if (const std::string help = depthArcsHelp(target_->depthArcs(rows_[i].binding), *target_); !help.empty()) body = help + body;
      return;
    }
    switch (part) {
      case kConfigure: body = pluginConfigureHelp(configuring()); break;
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
        body = "The plugin's editor. Click into it: the wheel turns its controls (Ctrl+wheel still zooms the patch) and it "
               "gets the keys the app does not use; the keys button in the title gives it every key.";
    }
  }

  // PB.7: the strip rows' params (a wire dropped on a row drives it; a wire into one ends on its handle).
  std::string paramAt(Vec2 local) const override {
    (void)sync();
    const int32_t r = rowAt(local);
    return r >= 0 ? doc::pluginParamName(rows_[static_cast<size_t>(r)].id) : std::string();
  }
  std::optional<ControlAnchor> controlAnchor(std::string_view param) const override {
    (void)sync();
    const std::optional<uint32_t> id = doc::pluginParamId(param);
    for (size_t i = 0; id && i < rows_.size(); ++i)
      if (rows_[i].id == *id) {
        const Rect g = pluginStripGroove(i, stripTop(), blockNow().x);
        const float t = target_ != nullptr ? static_cast<float>(std::clamp(target_->position(rows_[i].binding), 0.0, 1.0)) : 0.0f;
        ControlAnchor a;
        a.at = {g.x0 + (g.x1 - g.x0) * t, (g.y0 + g.y1) * 0.5f};
        a.radius = 4.0f;
        return a;
      }
    return std::nullopt;
  }

private:
  // PB.7 / BR.S: a strip row, as it is shown (kept between paints: audit finding 21)
  struct Row {
    uint32_t id = 0;
    std::string name;        // the plugin's name for it now, else the document's
    doc::Binding binding;
    bool removable = false;  // configured (the × takes it off); else it shows because it is automated, wired or mapped
    // the name cut to the room it had when last painted (device px size, width)
    std::string cut;
    float cutW = -1.0f;
    uint32_t cutPx = 0;
    // the value text for the position it was last asked for
    double textPos = -1.0;
    std::string text;
  };

  PluginEditors* editors() const noexcept { return view_.context().pluginEditors(); }
  bool configuring() const noexcept { return view_.context().pluginConfiguring(device_); }
  // BR.S: the sizes of this device's node as the view laid it out (the editor's area, the block: unscaled world units).
  void refreshSize() {
    const ProjectPatch& pp = view_.patch();
    const uint32_t n = pp.nodeOf(device_);
    if (n == project_patch::kNone || n >= pp.nodes.size() || !pp.nodes[n].editor) return;
    const Node& nd = pp.nodes[n];
    const float s = nd.scale > 0.0f ? nd.scale : 1.0f;
    editor_ = {nd.editorW, nd.editorH};
    block_ = {std::max(nd.w / s, editor_.x), std::max(nd.h / s, editor_.y + kTitle + kFoot)};
  }
  // PB.7: the strip's rows and the title, again when the document changed or the plugin renamed its params.
  void sync() const {
    const doc::Snapshot& s = view_.context().doc();
    PluginEditors* pe = editors();
    const uint32_t serial = pe != nullptr ? pe->paramInfoSerial(device_) : 0u;
    if (s == synced_ && serial == infoSerial_) return;
    synced_ = s;
    infoSerial_ = serial;
    rows_.clear();
    title_ = "Plugin";
    const doc::DeviceLoc loc = s != nullptr ? doc::findDevice(*s, device_) : doc::DeviceLoc{};
    if (loc.device == nullptr) return;
    const doc::Device& d = *loc.device;
    title_ = !d.name.empty() ? d.name : d.plugin != nullptr ? d.plugin->name : std::string("Plugin");
    for (const uint32_t id : doc::pluginStripParams(*s, *loc.track, d)) {
      Row r;
      r.id = id;
      if (pe != nullptr) r.name = pe->paramName(device_, id);  // (audit finding 19: the plugin's own, now)
      if (r.name.empty()) {
        const doc::PluginParamRef* ref = d.plugin != nullptr ? d.plugin->param(id) : nullptr;
        r.name = ref != nullptr && !ref->name.empty() ? ref->name : doc::pluginParamName(id);
      }
      r.binding = doc::controlBinding(device_, doc::pluginParamName(id));
      r.removable = std::find(d.configured.begin(), d.configured.end(), id) != d.configured.end();
      rows_.push_back(std::move(r));
    }
  }
  // BR.S (audit finding 12): the plugin's own text for the value ("-12.0 dB", "Saw"), else the generic number; asked
  // again only when the position moved.
  const std::string& valueText(size_t i, double pos) const {
    Row& r = rows_[i];
    if (r.textPos != pos) {
      r.textPos = pos;
      PluginEditors* pe = editors();
      r.text = pe != nullptr ? pe->paramText(device_, r.id, pos) : std::string();
      if (r.text.empty() && target_ != nullptr) r.text = target_->format(r.binding, pos);
    }
    return r.text;
  }
  float stripTop() const noexcept { return editorRect().y1; }
  int32_t rowAt(Vec2 l) const noexcept {
    const float top = stripTop();
    for (size_t i = 0; i < rows_.size(); ++i)
      if (inside(pluginStripRow(i, top, blockNow().x), l)) return static_cast<int32_t>(i);
    return -1;
  }
  // BR.S: where a press drags row i's slider: its groove, the handle's reach either side, the row's height.
  Rect grooveZone(size_t i) const noexcept {
    const float top = stripTop(), w = blockNow().x;
    const Rect g = pluginStripGroove(i, top, w), row = pluginStripRow(i, top, w);
    return {g.x0 - 6.0f, row.y0, g.x1 + 6.0f, row.y1};
  }
  Rect removeRect(size_t i) const noexcept {
    const Rect row = pluginStripRow(i, stripTop(), blockNow().x);
    const float cy = (row.y0 + row.y1) * 0.5f;
    return {row.x1 - 4.0f - 12.0f, cy - 6.0f, row.x1 - 4.0f, cy + 6.0f};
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
    for (size_t i = 0; i < rows_.size(); ++i) {
      const size_t n = target_->depthArcs(rows_[i].binding).size();
      if (n == 0) continue;
      if (const std::optional<size_t> k = depthArcAt(bandTrack(i), l, n)) return std::make_pair(i, *k);
    }
    return std::nullopt;
  }
  // The longest start of `s` that fits `w` world units at size `px` with an ellipsis (whole UTF-8 characters).
  static std::string cutToWidth(ui::FacePainter& p, const std::string& s, float px, float w) {
    if (p.textWidth(s, px) <= w) return s;
    size_t lo = 0, hi = s.size();  // the longest prefix [0, lo) that fits with "…"
    while (lo + 1 < hi) {
      size_t mid = (lo + hi) / 2;
      while (mid > lo && (static_cast<unsigned char>(s[mid]) & 0xC0) == 0x80) --mid;  // not inside a character
      if (mid == lo) break;
      if (p.textWidth(s.substr(0, mid) + "\xE2\x80\xA6", px) <= w) lo = mid;
      else hi = mid;
    }
    return lo == 0 ? std::string("\xE2\x80\xA6") : s.substr(0, lo) + "\xE2\x80\xA6";
  }
  void paintStrip(ui::FacePainter& p, const FaceEnv& env, const ui::Theme& th, Vec2 block) const {
    if (rows_.empty()) return;
    const float top = stripTop();
    p.line({0.0f, top}, {block.x, top}, 1.0f, th.face.frame);
    for (size_t i = 0; i < rows_.size(); ++i) {
      Row& r = rows_[i];
      const Rect row = pluginStripRow(i, top, block.x);
      const Rect g = pluginStripGroove(i, top, block.x);
      const int32_t ii = static_cast<int32_t>(i);
      const bool hot = hovered_ == kRow0 + ii || hovered_ == kRowX0 + ii || (rowDrag_ && drag_ == i);
      if (hot) p.roundedRect({row.x0 + 2.0f, row.y0, row.x1 - 2.0f, row.y1}, 3.0f, th.face.hover);
      const float cy = (row.y0 + row.y1) * 0.5f;
      // BR.S (audit finding 22): cut to its MEASURED width (it was 5.6 px a character, assumed), once per size.
      const float nameW = g.x0 - 6.0f - 12.0f;
      if (const uint32_t px = p.textPixels(10.0f); r.cutW != nameW || r.cutPx != px) {
        r.cutW = nameW;
        r.cutPx = px;
        r.cut = cutToWidth(p, r.name, 10.0f, nameW);
      }
      p.textAligned({6.0f, cy}, r.cut, 10.0f, th.face.ink, 0.0f);
      const double pos = target_ != nullptr ? std::clamp(target_->position(r.binding), 0.0, 1.0) : 0.0;
      p.roundedRect(g, 2.0f, th.face.track);
      const float hx = g.x0 + (g.x1 - g.x0) * static_cast<float>(pos);
      if (pos > 0.0) p.roundedRect({g.x0, g.y0, hx, g.y1}, 2.0f, th.face.value);
      p.disc({hx, cy}, 4.0f, hot ? th.face.handle : th.face.hub);
      const float textRight = block.x - 6.0f - (r.removable ? kRowXW : 0.0f);
      p.textAligned({textRight, cy}, valueText(i, pos), 9.5f, th.face.tick, 1.0f);
      if (r.removable && hot) {  // BR.S (audit finding 15): the × that takes the row off the strip
        const Rect x = removeRect(i);
        const bool on = hovered_ == kRowX0 + ii;
        if (on) p.roundedRect(x, 3.0f, th.face.track);
        const ui::Rgba xc = on ? th.face.ink : th.face.tick;
        p.line({x.x0 + 3.5f, x.y0 + 3.5f}, {x.x1 - 3.5f, x.y1 - 3.5f}, 1.2f, xc);
        p.line({x.x1 - 3.5f, x.y0 + 3.5f}, {x.x0 + 3.5f, x.y1 - 3.5f}, 1.2f, xc);
      }
      if (target_ != nullptr && !env.ghost) {
        const std::span<const DepthArc> arcs = target_->depthArcs(r.binding);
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
        (void)sync();
        // (by its param: the rows may have changed under the drag — Configure added one)
        size_t at = rows_.size();
        for (size_t i = 0; i < rows_.size(); ++i)
          if (rows_[i].id == dragId_) at = i;
        if (at < rows_.size()) {
          drag_ = at;
          const Rect g = pluginStripGroove(at, stripTop(), blockNow().x);
          const float travel = std::max((g.x1 - g.x0) * e.pxPerUnit, kRowDragPx * 0.5f * e.uiScale);
          const double pos = value_.move(e.device, e.mods, 1.0 / travel, 0.0, 0.0, 1.0);
          target_->setPosition(rows_[at].binding, pos);
        }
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
      const std::span<const DepthArc> arcs = target_->depthArcs(rows_[r->first].binding);
      if (r->second < arcs.size()) {
        drag_ = r->first;
        depth_.press(e, bandTrack(r->first), arcs[r->second], *target_);
        return true;
      }
    }
    const int32_t part = hitTest(e.local, e.pxPerUnit);
    if (part >= kRowX0) {  // BR.S: the ×: off the strip (one undo step)
      const size_t i = static_cast<size_t>(part - kRowX0);
      if (i < rows_.size()) (void)view_.context().store().dispatch(doc::SetPluginParamConfigured{device_, rows_[i].id, false});
      return true;
    }
    // BR.S (audit finding 15): only the groove and the handle drag the slider; the row's name and value are the block's
    // (grabbing the node there used to change the param).
    if (part < kRow0) return false;
    const size_t i = static_cast<size_t>(part - kRow0);
    if (i >= rows_.size()) return false;
    const doc::Binding& b = rows_[i].binding;
    if (e.clicks >= 2) {
      target_->reset(b);
      return true;
    }
    drag_ = i;
    dragId_ = rows_[i].id;
    value_.press(e.device, std::clamp(target_->position(b), 0.0, 1.0));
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
  // PB.5: a face-local point → the editor's own world units (the picture is the editor scaled to editor_).
  Vec2 toEditor(PluginEditors& pe, Vec2 local) const {
    const Vec2 own = pe.nodeSize(device_).value_or(editor_);
    return {local.x * (editor_.x > 0.0f ? own.x / editor_.x : 1.0f), (local.y - kTitle) * (editor_.y > 0.0f ? own.y / editor_.y : 1.0f)};
  }
  // PB.5: the size a grip drag to `want` gives the node: within the document's bounds; an editor that cannot resize
  // keeps its aspect (its picture is scaled), a resizable one follows the drag (its constraints win).
  static Vec2 clampSize(Vec2 v) noexcept {
    return Vec2{std::clamp(v.x, doc::kMinEditorSize, doc::kMaxEditorSize), std::clamp(v.y, doc::kMinEditorSize, doc::kMaxEditorSize)};
  }
  Vec2 resizeTo(PluginEditors& pe, Vec2 want) const {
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
  // BR.S (audit finding 5): the grip: the right end of the foot under the picture and the strip.
  Rect gripRect() const noexcept {
    const Vec2 b = blockNow();
    return {b.x - kGripW, b.y - kFoot, b.x, b.y};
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
  Vec2 editor_{480.0f, 320.0f}, block_{480.0f, 320.0f + kTitle + kFoot};
  FaceHost* host_ = nullptr;
  bool shown_ = false, focused_ = false, typing_ = false, dragging_ = false, resizing_ = false, hoverInside_ = false;
  ui::PointerButton dragButton_ = ui::PointerButton::Left;
  Vec2 resizeFrom_{0.0f, 0.0f}, pressDevice_{0.0f, 0.0f}, preview_{0.0f, 0.0f};
  Rect drawnAt_{0.0f, 0.0f, 0.0f, 0.0f}, placed_{0.0f, 0.0f, 0.0f, 0.0f};  // VP.13b: the last painted / told placement
  float preparedAt_ = 0.0f;
  // PB.7: the strip
  std::unique_ptr<panel::PanelTarget> target_;
  mutable doc::Snapshot synced_;
  mutable uint32_t infoSerial_ = 0;
  mutable std::vector<Row> rows_;
  mutable std::string title_ = "Plugin";
  bool rowDrag_ = false;
  size_t drag_ = 0;
  uint32_t dragId_ = 0;  // the dragged row's param (the rows may change under the drag)
  ui::FineValue value_;
  DepthArcDrag depth_;
};

}  // namespace

std::unique_ptr<Face> makeEditorFace(ProjectPatchView& view, doc::DeviceId device, std::unique_ptr<panel::PanelTarget> target) {
  return std::make_unique<EditorFace>(view, device, std::move(target));
}

// In the brightest face ink: on the strip (face.frame) face.ink is 1.9 : 1 to 2.1 : 1 and face.text 4.2 : 1 to 4.6 : 1 over
// the nine themes, this 6.0 : 1 to 6.5 : 1 (on a focused editor's face.track 11 : 1 and more).
void paintPluginTitle(ui::FacePainter& p, std::string_view title, const ui::Theme& th) {
  p.textAligned({6.0f, metrics::kEditorTitleH * 0.5f}, title, 11.0f, th.face.handle, 0.0f);
}

// PB.7: the Configure toggle's glyph — three sliders (lit while a param touched in the plugin joins the strip) — and its
// texts, shared by the node editor's title and (BR.S, audit finding 18) the plugin face's.
void paintConfigureGlyph(ui::FacePainter& p, const ui::Rect& k, bool on, const ui::Theme& th) {
  if (on) p.roundedRect(k, 3.0f, th.circuit.selected);
  const ui::Rgba ink = on ? th.face.body : th.face.ink;
  for (int i = 0; i < 3; ++i) {
    const float y = k.y0 + 4.5f + 3.5f * static_cast<float>(i);
    p.line({k.x0 + 3.0f, y}, {k.x1 - 3.0f, y}, 1.0f, ink);
    const float x = k.x0 + 5.0f + 3.0f * static_cast<float>((i * 2) % 3);
    p.disc({x, y}, 1.6f, ink);
  }
}

std::string pluginConfigureHelp(bool on) {
  return on ? "Configure is on: a parameter you touch in the plugin's editor joins the strip under it. Click to turn it off."
            : "Configure: while on, a parameter you touch in the plugin's editor joins the strip under it (a slider cables "
              "can drive). Automated, wired and mapped parameters show there anyway.";
}

void togglePluginConfiguring(ViewContext& ctx, doc::DeviceId device) {
  const bool on = !ctx.pluginConfiguring(device);
  ctx.setPluginConfiguring(device, on);
  ctx.setStatus(on ? "Configure on: a parameter you touch in the plugin joins the strip under it" : "Configure off");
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
