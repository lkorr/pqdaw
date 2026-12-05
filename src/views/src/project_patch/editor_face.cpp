// VP.6: a plugin device's NODE EDITOR (docs/plans/VP.md "Editors (VP.6)"): the block of a plugin device in Node mode is
// drawn as this face — a title strip (the device's name, a button that pops the editor out into its window, one that
// closes it) over the editor's picture (the hidden editor window's newest captured frame, a texture the editor host
// keeps on the GPU, drawn as one textured quad at any zoom: mip-mapped, so a zoomed-out editor stays smooth). Pointer
// events over the picture, the wheel and the keys while the face holds the canvas's key focus (it was clicked into:
// Q?-VP-l) go to the editor through the host (pq/views/plugin_editors.h), in the editor's own world units; a drag keeps
// its target until the button is released wherever the pointer goes. The bottom-right corner resizes a resizable
// editor. Shown ↔ hidden is the capture session's life (setShown); a settled zoom asks the editor to draw at it
// (prepare → zoomSettled). Idle: nothing runs; a new frame from the capture wakes the face (faceNeedsUpdate).

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

#include "internal.h"
#include "pq/document/model.h"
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

enum Part : int32_t { kEditor = 1, kPopOut = 2, kClose = 3, kResize = 4 };

class EditorFace final : public Face {
public:
  EditorFace(ProjectPatchView& view, doc::DeviceId device, Vec2 editor, Vec2 block)
      : view_(view), device_(device), editor_(editor), block_({std::max(block.x, editor.x), std::max(block.y, editor.y + kTitle)}) {}
  ~EditorFace() override {
    if (PluginEditors* pe = editors()) {
      pe->setFrameListener(device_, this, {});
      if (shown_) pe->setShown(device_, false);
      if (focused_) pe->focus(device_, false);
    }
  }

  Vec2 worldSize() const noexcept override { return block_; }
  FaceShape shape() const noexcept override {
    FaceShape s;
    s.radius = 4.0f;
    return s;
  }

  void paintLive(ui::FacePainter& p, const FaceEnv& env) override {
    if (env.theme == nullptr) return;
    const ui::Theme& th = *env.theme;
    p.roundedRect({0.0f, 0.0f, block_.x, block_.y}, 4.0f, th.face.body);
    // The title strip: the device's name, pop-out and close.
    p.roundedRect({0.0f, 0.0f, block_.x, kTitle}, 4.0f, focused_ ? th.face.track : th.face.frame);
    const std::string name = title();
    p.textAligned({6.0f, kTitle * 0.5f}, name, 11.0f, th.face.ink, 0.0f);
    button(p, popOutRect(), kPopOut, th);
    button(p, closeRect(), kClose, th);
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
    if (resizable()) {  // the grip: three short diagonals in the corner
      const float x1 = block_.x - 2.0f, y1 = block_.y - 2.0f;
      for (int i = 1; i <= 3; ++i)
        p.line({x1 - 3.0f * static_cast<float>(i), y1}, {x1, y1 - 3.0f * static_cast<float>(i)}, 1.0f, th.face.frame);
    }
    if (env.selected || (env.hovered && hovered_ == kFrame)) {
      const ui::Rgba c = env.selected ? th.circuit.selected : th.circuit.hover;
      p.line({0, 0}, {block_.x, 0}, 1.5f, c);
      p.line({block_.x, 0}, {block_.x, block_.y}, 1.5f, c);
      p.line({block_.x, block_.y}, {0, block_.y}, 1.5f, c);
      p.line({0, block_.y}, {0, 0}, 1.5f, c);
    }
  }
  void liveRects(std::vector<Rect>& out) const override { out.push_back({0.0f, 0.0f, block_.x, block_.y}); }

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
    if (inside(popOutRect(), l)) return kPopOut;
    if (inside(closeRect(), l)) return kClose;
    if (resizable() && l.x >= block_.x - kGrip && l.y >= block_.y - kGrip) return kResize;
    if (inside(editorRect(), l)) return kEditor;
    return kFrame;
  }

  bool onPointer(const FacePointer& e) override {
    PluginEditors* pe = editors();
    if (pe == nullptr) return false;
    {  // VP.13b (L23): where the editor area is now, from the event (device px = origin + local · pxPerUnit)
      const Vec2 o{e.device.x - e.local.x * e.pxPerUnit, e.device.y - e.local.y * e.pxPerUnit};
      const Rect a = editorRect();
      place(*pe, {o.x + a.x0 * e.pxPerUnit, o.y + a.y0 * e.pxPerUnit, o.x + a.x1 * e.pxPerUnit, o.y + a.y1 * e.pxPerUnit});
    }
    const Vec2 at{e.local.x, e.local.y - kTitle};
    using K = FacePointer::Kind;
    if (resizing_) {
      if (e.kind == K::Move || e.kind == K::Up) {
        const Vec2 want{std::max(32.0f, resizeFrom_.x + (e.device.x - pressDevice_.x) / e.pxPerUnit),
                        std::max(32.0f, resizeFrom_.y + (e.device.y - pressDevice_.y) / e.pxPerUnit)};
        if (e.kind == K::Up) resizing_ = false;
        (void)pe->resize(device_, want, e.kind == K::Up);  // (Up: this face is replaced by one of the new size)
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
        if (part == kPopOut || part == kClose) {
          if (e.button != ui::PointerButton::Left) return false;
          pe->setMode(device_, part == kPopOut ? doc::PluginEditorMode::Window : doc::PluginEditorMode::Off);
          return true;
        }
        if (part == kResize && e.button == ui::PointerButton::Left) {
          resizing_ = true;
          resizeFrom_ = editor_;
          pressDevice_ = e.device;
          return true;
        }
        if (part != kEditor) return false;
        {
          if (!focused_) {
            focused_ = true;
            pe->focus(device_, true);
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
  bool dragging() const noexcept override { return dragging_ || resizing_; }
  bool onKey(const ui::KeyEvent& e) override {
    PluginEditors* pe = editors();
    if (pe == nullptr || !focused_) return false;
    if (e.key == ui::key::kEscape) {  // Q?-VP-l: Esc gives the keys back to the app
      if (e.down) focusLost();
      return true;
    }
    return pe->key(device_, e);
  }
  bool onText(const ui::TextEvent& e) override {
    PluginEditors* pe = editors();
    return pe != nullptr && focused_ && pe->text(device_, e.text());
  }
  bool wantsText() const noexcept override { return focused_; }
  void focusLost() override {
    if (!focused_) return;
    focused_ = false;
    if (PluginEditors* pe = editors()) pe->focus(device_, false);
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
    if (resizing_)
      if (PluginEditors* pe = editors()) (void)pe->resize(device_, pe->nodeSize(device_).value_or(editor_), true);
    resizing_ = false;
  }
  ui::Cursor cursor(int32_t part) const noexcept override {
    if (part == kEditor) {
      PluginEditors* pe = editors();
      return pe != nullptr ? pe->cursor(device_) : ui::Cursor::Arrow;
    }
    if (part == kResize) return ui::Cursor::ResizeNWSE;
    if (part == kPopOut || part == kClose) return ui::Cursor::Pointer;
    return Face::cursor(part);
  }
  void describe(int32_t part, std::string& title, std::string& body) const override {
    title = this->title();
    switch (part) {
      case kPopOut: body = "Open the editor in its own window."; break;
      case kClose: body = "Close the editor (Editor: Off)."; break;
      case kResize: body = "Drag to resize the editor."; break;
      case kFrame: {  // PB.4: the title strip and the frame: what the block is
        const doc::Snapshot& s = view_.context().doc();
        if (const doc::Device* d = s != nullptr ? doc::findDevice(*s, device_).device : nullptr) pluginBlockInfo(view_.context(), *d, title, body);
        break;
      }
      default:
        body = "The plugin's editor. Click into it to give it the keys (Esc gives them back); the wheel turns its "
               "controls while it has them.";
    }
  }

private:
  PluginEditors* editors() const noexcept { return view_.context().pluginEditors(); }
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
  bool resizable() const {
    PluginEditors* pe = editors();
    return pe != nullptr && pe->canResize(device_);
  }
  Rect editorRect() const noexcept { return {0.0f, kTitle, editor_.x, kTitle + editor_.y}; }
  Rect closeRect() const noexcept { return {block_.x - kButton - 2.0f, 2.0f, block_.x - 2.0f, 2.0f + kButton}; }
  Rect popOutRect() const noexcept {
    const Rect c = closeRect();
    return {c.x0 - kButton - 2.0f, c.y0, c.x0 - 2.0f, c.y1};
  }
  static bool inside(const Rect& r, Vec2 p) noexcept { return p.x >= r.x0 && p.x < r.x1 && p.y >= r.y0 && p.y < r.y1; }
  void button(ui::FacePainter& p, const Rect& r, int32_t part, const ui::Theme& th) const {
    if (hovered_ == part) p.roundedRect(r, 3.0f, th.face.hover);
  }

  ProjectPatchView& view_;
  doc::DeviceId device_;
  Vec2 editor_, block_;
  FaceHost* host_ = nullptr;
  bool shown_ = false, focused_ = false, dragging_ = false, resizing_ = false, hoverInside_ = false;
  ui::PointerButton dragButton_ = ui::PointerButton::Left;
  Vec2 resizeFrom_{0.0f, 0.0f}, pressDevice_{0.0f, 0.0f};
  Rect drawnAt_{0.0f, 0.0f, 0.0f, 0.0f}, placed_{0.0f, 0.0f, 0.0f, 0.0f};  // VP.13b: the last painted / told placement
  float preparedAt_ = 0.0f;
};

}  // namespace

std::unique_ptr<Face> makeEditorFace(ProjectPatchView& view, doc::DeviceId device, Vec2 editor, Vec2 block) {
  return std::make_unique<EditorFace>(view, device, editor, block);
}

}  // namespace pq::views::project_patch
