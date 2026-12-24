#pragma once

// GL.2: a band block drawn as a FACE that hosts a ui::UiTree of its own when opened — factored out of BR.tuning-block's
// TuningFace so the tuning block and the groove block (both hitched outside a band's left edge) share it.
//
//   closed   the subclass paints a plate (paintClosed): vector primitives, no tree, no clock.
//   opened   a panel widget tree (emplacePanel) laid out at the canvas's device scale with the theme's fonts resolved at
//            that scale, so it zooms with the canvas and its text stays crisp at every settled zoom. The tree paints into
//            a recorded draw list once per change; the list is replayed into the canvas's each frame, scaled while a zoom
//            settles (prepare lays it out again at the new scale). The canvas routes presses on the panel's controls to
//            the tree in panel px; the widgets the subclass names (frameWidget) are the block's (a double-click there
//            closes it). Keys and text go to the tree while one of its fields holds the focus. Frames run only while the
//            face is opened AND on screen: a face whose last two repaints were not painted parks its tree until it is
//            painted again.
//
// UI thread only.

#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "internal.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/widget.h"
#include "pq/views/meta/meta_face.h"

namespace pq::views::project_patch {

class TreeFace : public Face, protected ui::TreeHost {
public:
  static constexpr float kMinScale = 0.5f;  // device px per world unit: below it the recording is drawn shrunk
  static constexpr float kMaxScale = 16.0f;  // above it, stretched (BR22.B: was 8; its glyphs there: ~2 atlas pages)
  static constexpr float kCorner = 4.0f;

  TreeFace(ViewContext& ctx, doc::TrackId track, bool open, ui::Vec2 size) : ctx_(ctx), track_(track), open_(open), size_(size) {}
  ~TreeFace() override { tree_.setHost(nullptr); }

  float layoutScale() const noexcept { return layScale_; }
  bool opened() const noexcept { return open_; }
  // A widget's rect in world units from the block's top-left (none: closed, not laid out yet).
  std::optional<ui::Rect> worldRectOf(const ui::Widget& w) const noexcept;

  // ---- Face ----
  ui::Vec2 worldSize() const noexcept override { return size_; }
  FaceShape shape() const noexcept override { return {false, {0.0f, 0.0f}, kCorner}; }
  float jackInset() const noexcept override { return 0.0f; }
  void paintJacks(ui::FacePainter& p, const FaceEnv& env) const override;
  void paintLive(ui::FacePainter& p, const FaceEnv& env) override;
  void liveRects(std::vector<ui::Rect>& out) const override { out.push_back({0.0f, 0.0f, size_.x, size_.y}); }
  // SW.P5: what the tree damaged since its last paint (in world units): a moving playhead hand repaints its widget on
  // the canvas, not the whole block. False (the whole block) when closed, not laid out or the tree is damaged whole.
  bool movedRects(std::vector<ui::Rect>& out) override;
  int32_t hitTest(ui::Vec2 local, float pxPerUnit) const noexcept override;
  bool onPointer(const FacePointer& e) override;
  bool dragging() const noexcept override { return pressed_ && tree_.captured() != nullptr; }
  bool holdsMoves() const noexcept override { return pressed_ && tree_.captured() != nullptr && tree_.captured()->holdsMoves(); }
  bool onKey(const ui::KeyEvent& e) override;
  bool onText(const ui::TextEvent& e) override { return open_ && tree_.dispatchText(e); }
  bool wantsText() const noexcept override { return open_ && tree_.focus() != nullptr && tree_.focus()->acceptsTextInput(); }
  void focusLost() override {
    if (tree_.focus() != nullptr) tree_.setFocus(nullptr);
  }
  void cancelDrag() override {
    if (pressed_) tree_.cancelInteraction();
    pressed_ = false;
  }
  ui::Cursor cursor(int32_t part) const noexcept override;
  void describe(int32_t part, std::string& title, std::string& body) const override;
  bool setHoveredPart(int32_t part) noexcept override;
  void attach(FaceHost* host) override;
  bool update(double now) override;
  double nextWake() const noexcept override;
  bool needsPrepare(float pxPerUnit) const noexcept override;
  bool prepare(float pxPerUnit) override { return open_ && layoutAt(pxPerUnit); }

protected:
  // The opened panel (the tree's root).
  template <class P, class... A>
  P& emplacePanel(A&&... args) {
    P& p = tree_.emplaceRoot<P>(std::forward<A>(args)...);
    panel_ = &p;
    tree_.setHost(this);
    return p;
  }
  // The closed plate (face-local world units).
  virtual void paintClosed(ui::FacePainter& p, const ui::Theme& th) = 0;
  // Widgets of the opened panel that are the block's, not controls (their empty strips: a double-click closes the block).
  virtual bool frameWidget(const ui::Widget& w) const = 0;
  // The block's own title / description (the opened panel's hovered widget's info wins when it has one).
  virtual void describeBlock(std::string& title, std::string& body) const = 0;
  // A wheel at panel px `pos` goes to the tree (else the canvas pans / zooms).
  virtual bool wheelToTree(ui::Vec2 /*pos*/) const { return false; }
  // The panel is laid out and the face has a host: its clocks may start (frame requests outside a tree are dropped).
  virtual void startClocks() {}

  // A rounded rect's outline over the block (the painter fills rounded rects only).
  void outline(ui::FacePainter& p, ui::Rgba col, float t) const;
  // The closed plate's common look: body, sheen, outline, the track's colour on its cap, `word` stacked down it in the
  // UI's semibold face over a soft glow (kTop … with kPitch), a rule under it; returns the y under the rule.
  float paintPlate(ui::FacePainter& p, const ui::Theme& th, std::string_view word) const;
  const ui::PaintResources* hostResources() const noexcept;
  double hostNow() const noexcept;
  ui::Vec2 toPanel(ui::Vec2 local) const noexcept { return {local.x * layScale_, local.y * layScale_}; }

  ViewContext& ctx_;
  doc::TrackId track_;
  bool open_ = false;
  ui::Vec2 size_{0.0f, 0.0f};
  FaceHost* host_ = nullptr;
  ui::UiTree tree_;
  ui::Widget* panel_ = nullptr;

private:
  // ui::TreeHost
  ui::Widget* hostWidget() const noexcept override { return host_ != nullptr ? host_->hostWidget() : nullptr; }
  ui::IRect toHost(const ui::IRect& r) const noexcept override;
  void treeNeedsUpdate() noexcept override {
    if (!quiet_ && !parked_ && host_ != nullptr) host_->faceNeedsUpdate(*this);
  }

  static float clampScale(float s) noexcept { return std::clamp(s, kMinScale, kMaxScale); }
  bool layoutAt(float s);
  void record();
  void paintOpen(ui::FacePainter& p, const FaceEnv& env);

  ui::PaintResources res_{};   // what the tree paints with (the host's, fonts at layScale_)
  ui::PaintResources from_{};  // the host's resources it was built from
  ui::ThemeFonts fonts_{};
  float layScale_ = 0.0f;               // the tree's scale (0: never laid out)
  ui::Vec2 lastOrigin_{0.0f, 0.0f};     // where the last paint put the block (host device px)
  float lastScale_ = 1.0f;              // ... at this many host device px per world unit
  ui::DrawList rec_;                    // the tree's last paint, in panel px
  bool recValid_ = false;
  bool recTiles_ = false;
  uint64_t recEvictions_ = 0;
  uint64_t recFrame_ = 0;               // SW.P6: the host paint (FaceEnv::frame) it was recorded in
  bool quiet_ = false;                  // inside our own update / paint: the tree's notifications are ours
  bool pressed_ = false;                // a press went to the tree and it holds the pointer
  ui::Vec2 downPanel_{0.0f, 0.0f}, downDevice_{0.0f, 0.0f};
  float downK_ = 1.0f;
  uint32_t awaiting_ = 0;               // repaints asked for (update) since the last paint
  bool parked_ = false;                 // off screen: no updates, no frames, until painted again
};

}  // namespace pq::views::project_patch
