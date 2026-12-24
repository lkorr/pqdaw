// GU.6 (docs/plans/GU.md "Panels and the panel window" Nesting, "Phases" 6): an EMBEDDED CHILD PANEL — the element a child
// group left whole on its parent's panel is (kind doc::kEmbedKind, slot 0 a Panel binding naming the child). It holds
// the child's panel as a GroupPanelFace of its own, live: the child's elements, bound to the same controls through the
// parent's target (every binding inside the child is inside the parent), drawn fitted into the element's rect
// (doc::embedFit), its pointer events, keys, text, popups, voices and static tiles forwarded at that fit. The child's
// panel nests again (an embed inside it is the same element): any depth. Break apart (ops::breakApartPanelElements)
// replaces it with copies of the child's elements at the same places.
//
// CPU: the child panel is rebuilt only when its document panel changes (a persistent document: pointer compare per
// paint); its static layers come from the shared element tile cache at the embed's scale (prepare), as the parent's.

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "elements_internal.h"
#include "pq/document/modules_instruments.h"
#include "pq/views/panel/forwarding_target.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/view_context.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Vec2;

namespace {

// The parent's target, shared by the child panel (not owned: the parent face outlives its elements).
class ForwardTarget final : public ForwardingTarget {
public:
  ForwardTarget(PanelTarget& t, uint32_t embed) : ForwardingTarget(t), embed_(embed) {}
  // DS.1: the child's folds are the PARENT's view state under doc::embedFoldId(embed element, fold): saved with the
  // parent group, shared by every child the embed shows, and what the circuit's model sizes the parent's block by.
  std::optional<bool> foldOpen(uint32_t id) const override { return in_.foldOpen(doc::embedFoldId(embed_, id)); }
  void setFoldOpen(uint32_t id, bool open) override { in_.setFoldOpen(doc::embedFoldId(embed_, id), open); }
  // (Kept here: the parent's per-binding cache also holds the parent's own elements; a child rebuild only adds entries
  // for its new bindings.)
  void bindingsChanged() override {}

private:
  uint32_t embed_ = 0;
};

constexpr std::string_view kPanelSlot[] = {"panel"};

class EmbedElement final : public Element {
public:
  using Element::Element;

  void bind(PanelTarget& t, FaceHost* host) override {
    host_ = host;
    if (face_ == nullptr || parent_ != &t) {
      parent_ = &t;
      make(picked());
    }
    face_->attach(host);
  }

  // ---- painting ----
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    follow();
    if (face_ == nullptr || env.theme == nullptr) return;
    (void)face_->sync();
    if (!env.hovered && hover_ != Face::kNone) {
      hover_ = Face::kNone;
      (void)face_->setHoveredPart(Face::kNone);
    }
    ui::FacePainter q = childPainter(p);
    FaceEnv fe;
    fe.theme = env.theme;
    fe.uiScale = env.uiScale;
    face_->paintLive(q, fe);
  }
  void setShown(bool shown) override {  // AQ.9: the child's displays let go with the panel's
    onScreen_ = shown ? 1 : 0;
    if (face_ != nullptr) face_->setShown(shown);
  }
  void stillShown() override {  // (all of it: a part scrolled out of an embedded panel polls on with the rest)
    if (face_ == nullptr) return;
    const Vec2 ws = face_->worldSize();
    face_->setShownPart({0.0f, 0.0f, ws.x, ws.y});
  }
  // bug-mod-ghost: the child panel paints its own elements' ghosts (its paintLive), so the embed has none of its own.
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  // AQ.6: … and knows which of them moved.
  bool modulatedRects(std::vector<Rect>& out) override {
    if (face_ == nullptr) return true;
    childRects_.clear();
    if (picked() != shown_ || face_->sync() || !face_->changedRects(childRects_, GroupPanelFace::Change::Live)) return false;
    const doc::EmbedFit f = fit();
    for (const Rect& r : childRects_) out.push_back({f.x + r.x0 * f.k, f.y + r.y0 * f.k, f.x + r.x1 * f.k, f.y + r.y1 * f.k});
    return true;
  }
  bool needsPrepare(float px) const noexcept override { return face_ != nullptr && face_->needsPrepare(px * fit().k); }
  bool prepare(float px) override { return face_ != nullptr && face_->prepare(px * fit().k); }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  // (MD.4: and the child's range rings, which it draws, hits and drags itself)
  bool hit(Vec2 local) const noexcept override {
    return face_ != nullptr && (face_->ringAt(toChild(local), 0.0f) >= 0 || face_->elementAt(toChild(local)) >= 0);
  }
  bool altPress(Vec2 local, const PanelTarget& /*t*/, float pxPerUnit = 0.0f) const override {
    return face_ != nullptr && face_->altPress(toChild(local), pxPerUnit * fit().k);
  }
  std::optional<DepthTrack> depthTrackFor(const doc::Binding& /*b*/, const Rect& /*r*/) const override { return std::nullopt; }
  bool onPointer(const FacePointer& e, PanelTarget& /*t*/) override {
    follow();
    if (face_ == nullptr) return false;
    FacePointer x = e;
    x.local = toChild(e.local);
    x.pxPerUnit = e.pxPerUnit * fit().k;
    bool changed = false;
    if (e.kind == FacePointer::Kind::Move && !face_->dragging()) {
      const int32_t part = face_->hitTest(x.local, x.pxPerUnit);
      hover_ = part;
      changed = face_->setHoveredPart(part);
    }
    if (e.kind == FacePointer::Kind::Down) hover_ = face_->hitTest(x.local, x.pxPerUnit);
    return face_->onPointer(x) || changed;
  }
  bool dragging() const noexcept override { return face_ != nullptr && face_->dragging(); }
  bool holdsMoves() const noexcept override { return face_ != nullptr && face_->holdsMoves(); }
  // BR.AF: the embedded panel's sample slot (the Drum Sampler's selected pad: its Sampler's well).
  doc::DeviceId sampleTargetAt(Vec2 local, const PanelTarget& /*t*/) const override {
    return face_ != nullptr ? face_->sampleTargetAt(toChild(local)) : doc::DeviceId{};
  }
  void cancelDrag(PanelTarget& /*t*/) override {
    if (face_ != nullptr) face_->cancelDrag();
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& /*t*/) override { return face_ != nullptr && face_->onKey(e); }
  // SW.U4: Tab walks into the child panel's controls (and out past its last: its face does not wrap).
  bool enterFocus(bool backwards, PanelTarget& /*t*/) override { return face_ != nullptr && face_->focusControl(backwards, false); }
  bool drawsOwnFocus() const noexcept override { return true; }
  bool onText(const ui::TextEvent& e, PanelTarget& /*t*/) override { return face_ != nullptr && face_->onText(e); }
  bool wantsText() const noexcept override { return face_ != nullptr && face_->wantsText(); }
  void focusLost(PanelTarget& /*t*/) override {
    if (face_ != nullptr) face_->focusLost();
  }
  ui::Cursor cursor() const noexcept override { return face_ != nullptr ? face_->cursor(hover_) : ui::Cursor::Inherit; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    if (face_ != nullptr && hover_ >= 0) {
      face_->describe(hover_, title, body);
      return;
    }
    const doc::Binding* b = binding();
    title = b != nullptr ? t.info(*b).label : std::string();
    if (title.empty()) title = "Embedded panel";
    body = "A child group's panel, embedded: its controls are the child's. In the panel window's edit mode, Break Apart "
           "(Ctrl+Shift+G) puts copies of its elements here instead, each movable on its own.";
  }
  const doc::Binding* controlAt(Vec2 local) const override {
    if (face_ == nullptr) return nullptr;
    const Vec2 c = toChild(local);
    const int32_t i = face_->elementAt(c);
    if (i < 0) return nullptr;
    const Element& e = face_->element(static_cast<size_t>(i));
    return e.controlAt({c.x - e.rect().x0, c.y - e.rect().y0});
  }
  void visitControls(const ControlVisitor& fn) const override {
    if (face_ == nullptr) return;
    const doc::EmbedFit f = fit();
    face_->visitControls([&](const doc::Binding& b, const Rect& r) {
      fn(b, {f.x + r.x0 * f.k, f.y + r.y0 * f.k, f.x + r.x1 * f.k, f.y + r.y1 * f.k});
    });
  }
  void tellShown(PanelTarget& /*t*/, const Rect& part) const override {  // CP.13a
    if (face_ == nullptr) return;
    const Vec2 a = toChild({part.x0, part.y0}), z = toChild({part.x1, part.y1});
    face_->tellShown({a.x, a.y, z.x, z.y});
  }
  void endWheel(PanelTarget& /*t*/) override {
    if (face_ != nullptr) face_->endWheel();
  }
  std::optional<ControlAnchor> anchorFor(const doc::Binding& want, bool shownOnly) const override {
    if (face_ == nullptr) return std::nullopt;
    std::optional<ControlAnchor> a = face_->bindingAnchor(want, shownOnly);
    if (!a) return std::nullopt;
    const doc::EmbedFit f = fit();
    a->at = {f.x + a->at.x * f.k, f.y + a->at.y * f.k};
    a->radius *= f.k;
    a->clear *= f.k;
    return a;
  }

  // ---- what the child's panel brings (GU.5b's outline, popups and voices) ----
  std::optional<FaceShape> outline() const noexcept override {
    if (face_ == nullptr) return std::nullopt;
    FaceShape s = face_->shape();
    if (!s.round) return std::nullopt;
    const doc::EmbedFit f = fit();
    s.centre = {f.x + s.centre.x * f.k, f.y + s.centre.y * f.k};
    s.radius *= f.k;
    s.ry *= f.k;
    return s;
  }
  std::optional<Rect> popupRect() const noexcept override {
    if (face_ == nullptr) return std::nullopt;
    const std::optional<Rect> r = face_->popupRect();
    if (!r) return std::nullopt;
    const doc::EmbedFit f = fit();
    return Rect{f.x + r->x0 * f.k, f.y + r->y0 * f.k, f.x + r->x1 * f.k, f.y + r->y1 * f.k};
  }
  void paintPopup(ui::FacePainter& p, const ElementEnv& env) override {
    if (face_ == nullptr || env.theme == nullptr) return;
    ui::FacePainter q = childPainter(p);
    FaceEnv fe;
    fe.theme = env.theme;
    fe.uiScale = env.uiScale;
    face_->paintPopup(q, fe);
  }
  void setPopupOverFace(bool on) override {
    if (face_ != nullptr) face_->setPopupOverFace(on);
  }
  // AQ.13: the child's own clock (a caret that blinks, an analyser between the readout polls) and which of it moved.
  bool update(double now) override { return face_ != nullptr && face_->update(now); }
  double nextWake() const noexcept override { return face_ != nullptr ? face_->nextWake() : std::numeric_limits<double>::infinity(); }
  void liveRects(std::vector<Rect>& out) const override {
    std::vector<Rect> child;
    if (face_ == nullptr || !face_->movedRects(child)) return Element::liveRects(out);
    const doc::EmbedFit f = fit();
    for (const Rect& r : child) out.push_back({f.x + r.x0 * f.k, f.y + r.y0 * f.k, f.x + r.x1 * f.k, f.y + r.y1 * f.k});
  }
  bool pollVoices(PanelTarget& /*t*/) override { return face_ != nullptr && face_->pollVoices(); }
  bool animating() const noexcept override { return face_ != nullptr && face_->animating(); }
  bool frameTick(PanelTarget& /*t*/) override { return face_ != nullptr && face_->frameTick(); }
  bool ticking() const noexcept override { return face_ != nullptr && face_->ticking(); }
  VoiceTapReader* voiceReader(PanelTarget& /*t*/) const override { return face_ != nullptr ? face_->voices() : nullptr; }

private:
  // DR.1 (doc::kEmbedPickField): an embed with SEVERAL Panel bindings shows one of them — the one the view value
  // "pick" of the element its "pick" field names says (the Drum Sampler's pad grid: the selected pad's Sampler).
  size_t picked() const {
    const size_t n = desc_.bindings.size();
    const auto src = static_cast<uint32_t>(num(doc::kEmbedPickField, 0.0));
    if (n <= 1 || src == 0 || parent_ == nullptr) return 0;
    const double v = parent_->viewValue(src, doc::kEmbedPickField, 0.0);
    return static_cast<size_t>(std::clamp<long>(std::lround(v), 0, static_cast<long>(n) - 1));
  }
  void make(size_t slot) {
    shown_ = slot;
    const doc::Binding b = binding(slot) != nullptr ? *binding(slot) : doc::Binding{};
    PanelTarget* pt = parent_;
    face_ = std::make_unique<GroupPanelFace>([pt, b]() -> doc::PanelPtr { return b.bound() ? pt->childPanel(b) : nullptr; },
                                             std::make_unique<ForwardTarget>(*parent_, desc_.id));
    face_->setOwner(b.device);
    if (onScreen_ >= 0) face_->setShown(onScreen_ == 1);
  }
  // The pick moved: the other child's panel (a new face: nothing of the old one's hover or drag carries over).
  void follow() {
    if (face_ == nullptr || parent_ == nullptr || picked() == shown_) return;
    make(picked());
    face_->attach(host_);
    hover_ = Face::kNone;
  }
  doc::EmbedFit fit() const noexcept {
    // DS.1: a growing embed shows its child at scale 1 from its top-left (the panel's layout gave it the room).
    if (txt(doc::kEmbedGrowField, "") == "on") return {};
    const Vec2 ws = face_ != nullptr ? face_->worldSize() : Vec2{desc_.w, desc_.h};
    return doc::embedFit(desc_.w, desc_.h, ws.x, ws.y);
  }
  Vec2 toChild(Vec2 l) const noexcept {
    const doc::EmbedFit f = fit();
    return {(l.x - f.x) / f.k, (l.y - f.y) / f.k};
  }
  ui::FacePainter childPainter(ui::FacePainter& p) const {
    const doc::EmbedFit f = fit();
    const float sc = p.transform().scale;
    const Vec2 o = p.transform().origin;
    return p.at({{o.x + f.x * sc, o.y + f.y * sc}, sc * f.k});
  }

  std::unique_ptr<GroupPanelFace> face_;
  std::vector<Rect> childRects_;
  PanelTarget* parent_ = nullptr;
  FaceHost* host_ = nullptr;
  size_t shown_ = 0;  // the binding slot face_ shows
  int8_t onScreen_ = -1;  // AQ.9: what setShown said last (−1: nothing)
  int32_t hover_ = Face::kNone;
};

std::unique_ptr<Element> makeEmbed(const doc::PanelElement& d) { return std::make_unique<EmbedElement>(d); }

}  // namespace

void registerEmbedElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                      float, float, ElementFactory)) {
  static constexpr StyleSpec kStyle[] = {
      {doc::kEmbedGrowField, StyleSpec::Type::Text, 0, ""},   // DS.1: "on": it takes its child's shown size
      {doc::kEmbedPickField, StyleSpec::Type::Number, 0.0},   // DR.1: the element whose view value "pick" chooses the slot
  };
  reg(doc::kEmbedKind, "Embedded Panel", kStyle, kPanelSlot, 120, 60, &makeEmbed);
}

}  // namespace pq::views::panel
