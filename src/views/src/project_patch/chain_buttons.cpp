// SV.2: a rack's chain in the circuit (pq/document/racks.h: a chain is a group that holds a chain mixer). Its block has the
// two buttons a track's mixer has, M (lit while the chain is on) and S (solo), left of its Bypass button — on a closed one
// without a panel, whose name is there (far out in a pill), under its miniature — and the same two in its menu and in its
// Mixer group's. A chain whose Gate is closed (switched off, another chain soloed, its volume at −∞) is veiled, as a bypassed block
// is. All of it reads ProjectPatch::chains (model.cpp markChains) and edits through ops::setChainActive / setChainSolo.

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "internal.h"
#include "pq/document/edit_devices.h"
#include "pq/document/panel.h"
#include "pq/document/racks.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/theme.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Vec2;

namespace {
constexpr float kW = 16.0f, kH = 12.0f, kGap = 3.0f;  // a button (world units at the block's scale)
constexpr float kInset = 12.0f, kFoot = 2.0f;         // on a closed group: from its right end, over its strip
constexpr float kMinPx = 8.0f;                        // too small to hit (as the Bypass button)

bool among(const std::vector<doc::DeviceId>& v, doc::DeviceId d) { return std::find(v.begin(), v.end(), d) != v.end(); }
}  // namespace

bool ProjectPatchView::chainButton(const Node& n, bool solo, LaneRect& out) const noexcept {
  LaneRect b;
  if (!n.chainGate.valid() || !bypassButton(n, b)) return false;
  if (n.labelK > 0.0f) {  // IS.8: an island's stand right of its name
    const float ls = labelScale(n), at = b.x1 + (solo ? kW + 2.0f * kGap : kGap) * ls;
    out = {at, n.labelY - 0.5f * kH * ls, at + kW * ls, n.labelY + 0.5f * kH * ls};
    return true;
  }
  const float k = n.groupOpen || !(n.scale > 0.0f) ? 1.0f : n.scale;
  const bool plain = !n.groupOpen && !n.groupPanel;
  const float x1 = (plain ? n.x + n.w - kInset * k : b.x0 - kGap * k) - (solo ? 0.0f : (kW + kGap) * k);
  const float foot = n.strip != kNone ? doc::kStripH : 0.0f;
  const float y0 = plain ? n.y + n.h - (foot + kFoot + kH) * k : 0.5f * (b.y0 + b.y1 - kH * k);
  out = {x1 - kW * k, y0, x1, y0 + kH * k};
  return true;
}

bool ProjectPatchView::chainPress(doc::DeviceId chain, bool solo, bool add) {
  const std::vector<doc::DeviceId> sel = selectedDevices();
  const bool all = among(sel, chain);
  std::vector<doc::DeviceId> chains;
  std::optional<bool> want;
  for (const uint32_t i : patch_.chains) {
    const Node& n = patch_.nodes[i];
    if (n.device == chain) want = solo ? !n.chainSolo : !n.chainOn;
    else if (!all || !among(sel, n.device)) continue;
    chains.push_back(n.device);
  }
  if (!want) return false;
  Composer k(ctx_.doc(), ctx_.store().ids());
  auto each = [&](auto&& edit) { return std::all_of(chains.begin(), chains.end(), [&](doc::DeviceId c) { return k.add(edit(c)); }); };
  bool ok = true;
  if (!solo) {
    ok = each([&](doc::DeviceId c) { return doc::ops::setChainActive(k.doc(), c, *want); });
  } else {
    // S without Ctrl silences the others of its rack: each alone first, then (several selected) beside each other.
    if (*want && !add) ok = each([&](doc::DeviceId c) { return doc::ops::setChainSolo(k.doc(), c, true); });
    ok = ok && each([&](doc::DeviceId c) { return doc::ops::setChainSolo(k.doc(), c, *want, false); });
  }
  if (!ok) {
    ctx_.setStatus("Chain: " + k.why);
    return false;
  }
  return dispatchSteps(solo ? (*want ? "Solo Chain" : "Unsolo Chain") : (*want ? "Activate Chain" : "Deactivate Chain"), std::move(k.steps));
}

void ProjectPatchView::appendChainItems(std::vector<ui::MenuItem>& items, uint32_t node) {
  const Node* n = &patch_.nodes[node];
  if (!n->chainGate.valid() && n->capsule != kNone)
    if (const doc::Device* d = ctx_.findDevice(n->device).device; d != nullptr && doc::rackRole(*d) == doc::RackRole::Mixer) n = &patch_.nodes[n->capsule];
  if (!n->chainGate.valid()) return;
  for (const bool solo : {false, true}) {
    items.push_back(ui::MenuItem::item(solo ? "Solo Chain" : "Chain On", [this, chain = n->device, solo] { (void)chainPress(chain, solo, false); }));
    items.back().checked = solo ? n->chainSolo : n->chainOn;
  }
}

// ---- the canvas -----------------------------------------------------------------------------------------------------

bool ProjectCanvas::chainButtonShown(uint32_t node, bool solo, LaneRect& out) const {
  const Node& n = view_.patch().nodes[node];
  if (n.folded || n.rootHost || !view_.chainButton(n, solo, out)) return false;
  if (n.labelK > 0.0f) return labelButtons(node);                                   // IS.8
  if (n.groupOpen && deviceScale() * metrics::kCapsuleTitle < 12.0f) return false;  // its strip too thin (bypassShown)
  return (out.x1 - out.x0) * deviceScale() >= kMinPx;
}

ProjectCanvas::ChainButton ProjectCanvas::chainButtonAt(Vec2 pos) const {
  const ProjectPatch& pp = view_.patch();
  if (pp.chains.empty() || !scene() || lod() == Lod::Far || !rect().contains(pos) || pinAt(pos).valid()) return {};
  const uint32_t node = nodeAt(pos);
  if (node == kNone || node >= pp.nodes.size() || !pp.nodes[node].chainGate.valid()) return {};
  const graph::Point2 w = toWorld(pos);
  for (const bool solo : {false, true})
    if (LaneRect b; chainButtonShown(node, solo, b) && w.x >= b.x0 && w.x <= b.x1 && w.y >= b.y0 && w.y <= b.y1) return {node, solo};
  return {};
}

bool ProjectCanvas::chainPointer(const ui::PointerEvent& e) {
  if (e.type != ui::PointerType::Down || e.button != ui::PointerButton::Left || (e.mods & ui::mod::kAlt)) return false;
  const ChainButton b = chainButtonAt(e.pos);
  if (b.node == kNone) return false;
  if (tree()) tree()->setFocus(this);
  (void)view_.chainPress(view_.patch().nodes[b.node].device, b.solo, (e.mods & ui::mod::kCtrl) != 0);
  swallowUp_ = true;
  markDirty();
  return true;
}

ui::InfoText ProjectCanvas::chainButtonInfo() const {
  const ChainButton b = drag_ == Drag::None ? chainButtonAt(pointer_) : ChainButton{};
  if (b.node == kNone) return {};
  const Node& n = view_.patch().nodes[b.node];
  if (b.solo)
    return {std::string("Solo Chain (") + (n.chainSolo ? "on)" : "off)"),
            "Click: of its rack's chains only this one plays, or all again. Ctrl+click: beside those that are soloed. On a "
            "selected chain: every selected one. One undo step."};
  return {std::string("Chain Activator (") + (n.chainOn ? "on)" : "off)"),
          "Click: switches the chain off (silent; Bypass, the square, lets its input through instead) or on again. On a selected "
          "chain: every selected one. One undo step. A dimmed chain is silent: off, another one soloed, or its volume all the way down."};
}

void ProjectCanvas::paintChains(ui::PaintContext& ctx) {
  const ProjectPatch& pp = view_.patch();
  if (pp.chains.empty()) return;
  const ui::Theme& th = *ctx.res.theme;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const float s = deviceScale();
  const uint8_t layer = paintLayer();
  auto drawn = [&](uint32_t i) { return !pp.nodes[i].folded && !pp.nodes[i].rootHost && liftLayerOf(i) == layer; };
  for (const uint32_t i : pp.chains) {  // the silent ones' veils (a bypassed one has its own; VS.53: so has one with a render in its place)
    const Node& n = pp.nodes[i];
    if (!drawn(i) || !n.active || n.frozen) continue;
    const doc::Device* gate = view_.context().findDevice(n.chainGate).device;
    const doc::DeviceValue* v = gate != nullptr ? gate->param(doc::kValueParam) : nullptr;
    if (v == nullptr || v->value >= 0.5) continue;
    const WorldRect f = frameNow(i);
    const Rect r = snapRect(deviceRect(f.x0, f.y0, f.x1 - f.x0, f.y1 - f.y0));
    if (!overlaps(r, clip)) continue;
    const float rad = n.groupOpen && th.style.frame == ui::Theme::FrameStyle::Rounded ? std::min(std::round(28.0f * s), (r.y1 - r.y0) * 0.5f) : 0.0f;
    ctx.dl.addRoundedRectFilled(r, rad, ui::mulAlpha(th.circuit.background, 0.55f));
  }
  for (const uint32_t i : pp.chains) {  // the buttons, over every veil
    const Node& n = pp.nodes[i];
    if (!drawn(i)) continue;
    const WorldRect f = frameNow(i);  // (TX.drag-grow: at the grown frame's top right, as the Bypass button)
    for (const bool solo : {false, true}) {
      LaneRect b;
      if (!chainButtonShown(i, solo, b)) continue;
      const Rect r = snapRect(deviceRect(b.x0 + f.x1 - (n.x + n.w), b.y0 + f.y0 - n.y, b.x1 - b.x0, b.y1 - b.y0));
      if (!overlaps(r, clip)) continue;
      const bool lit = solo ? n.chainSolo : n.chainOn;
      ui::FacePainter p(ctx.dl, ui::FaceTransform{{r.x0, r.y0}, (r.x1 - r.x0) / kW});
      p.setText(ctx.res.text);
      p.roundedRect({0.0f, 0.0f, kW, kH}, 3.0f, !lit ? th.face.track : solo ? th.mixer.soloOn : th.mixer.activatorOn);
      p.text({0.5f * kW, 0.5f * kH}, solo ? "S" : "M", 8.5f, lit ? th.mixer.activatorText : th.face.ink);
    }
  }
}

}  // namespace pq::views::project_patch
