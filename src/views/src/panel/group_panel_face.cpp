// GU.3: a group's panel as a face, its element tile cache, the group inspector's panel and the PanelHost widget
// (pq/views/panel/group_panel_face.h).

#include "pq/views/panel/group_panel_face.h"

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <optional>
#include <span>
#include <cmath>
#include <numbers>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>

#include "pq/document/edit_panels.h"
#include "pq/document/model.h"
#include "pq/document/note_devices.h"
#include "pq/meta/registry.h"
#include "pq/ui/atlas.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/forwarding_target.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/view_context.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

// ---- the element tile cache ---------------------------------------------------------------------------------------
// One coverage tile per (an element's staticKey: kind + style + size, layer, scale, atlas): shared by every element
// alike on every panel. UI thread only. Entries not drawn for a while go once the map has grown.
struct TileEntry {
  ui::LayerTile tile;
  uint32_t used = 0;
};
struct ElementTiles {
  std::unordered_map<uint64_t, TileEntry> map;
  ui::DrawList scratch;
  uint32_t epoch = 1;
  static uint64_t key(uint64_t staticKey, uint32_t layer, float scale, const ui::TileAtlas* atlas) noexcept {
    uint64_t h = staticKey * 0x9E3779B97F4A7C15ull;
    h ^= (static_cast<uint64_t>(layer) + 1) * 0xC2B2AE3D27D4EB4Full;
    h ^= static_cast<uint64_t>(std::bit_cast<uint32_t>(scale)) * 0x165667B19E3779F9ull;
    h ^= atlas->serial() * 0xD6E8FEB86659FD93ull;  // (never the address: a later atlas may reuse it)
    return h;
  }
  void prune() {
    if (map.size() <= 512) return;
    std::erase_if(map, [&](const auto& kv) { return kv.second.used + 64 < epoch; });
  }
};
ElementTiles& elementTiles() {
  static ElementTiles t;
  return t;
}

// ---- bug-mod-ghost: the ghost pass's target --------------------------------------------------------------------------
// What an element's ghost is painted with: each control at its ghost position (the stored one where it has none), its
// responses held at the ghost positions (GroupResponses::usePositions), everything else the panel's; it edits nothing.
class GhostTarget final : public ForwardingTarget {
public:
  explicit GhostTarget(PanelTarget& in) : ForwardingTarget(in) {}
  ~GhostTarget() override {
    if (used_ != nullptr) used_->releasePositions(this);
  }
  double position(const doc::Binding& b) const override {
    if (b.kind == doc::BindingKind::Control)
      if (const std::optional<double> g = in_.ghostPosition(b)) return *g;
    return in_.position(b);
  }
  bool ghostPass() const noexcept override { return true; }
  GroupResponses* responses() override {
    GroupResponses* r = in_.responses();  // (the panel's target sets its own positions: ours after it)
    if (r != nullptr) r->usePositions(this, true);
    used_ = r;
    return r;
  }
  // No rings, lane ticks or arcs of its own: the panel's pass under it drew them.
  bool driven(const doc::Binding&) const override { return false; }
  const ui::ModulationRing* modulation(const doc::Binding&) const override { return nullptr; }
  uint32_t laneTicks(const doc::Binding&, LaneTick*, uint32_t) const override { return 0; }
  std::optional<SpreadBand> spreadBand(const doc::Binding&) const override { return std::nullopt; }
  bool spreadTool(const doc::Binding&) const override { return false; }
  std::span<const DepthArc> depthArcs(const doc::Binding&) const override { return {}; }
  // It edits nothing.
  void begin(const doc::Binding&, const char*) override {}
  void setPosition(const doc::Binding&, double) override {}
  void setCurve(const doc::Binding&, const dsp::Curve&) override {}
  void end() override {}
  void cancel() override {}
  void setOnce(const doc::Binding&, double, const char*) override {}
  void reset(const doc::Binding&) override {}
  void notice(std::string_view) override {}
  void setTextDraft(doc::DeviceId, TextDraft) override {}
  void bindingsChanged() override {}
  ui::Widget* menuHost() const noexcept override { return nullptr; }
  bool connect(const doc::Binding&, const doc::Binding&) override { return false; }
  bool resetState(const doc::Binding&) override { return false; }
  bool auditionKey(doc::DeviceId, int32_t, float, float) override { return false; }
  void releaseAuditions() override {}
  bool setModulation(const doc::Binding&, const ui::ModulationRing&) override { return false; }
  bool showPosition(const doc::Binding&, std::optional<double>) override { return false; }
  uint64_t modulationSerial() override { return 0; }
  bool run(const EditBuilder&) override { return false; }
  void setFoldOpen(uint32_t, bool) override {}
  bool pickSample(ui::Vec2, std::string, SampleEditBuilder) override { return false; }
  void setNotePreview(bool) override {}
  void setSpread(const doc::Binding&, double, double) override {}
  void beginDepth(doc::WireId) override {}
  void setDepth(doc::WireId, double) override {}
  void endDepth() override {}
  void cancelDepth() override {}
  void togglePolarity(doc::WireId) override {}
  void resetDepth(doc::WireId) override {}

private:
  GroupResponses* used_ = nullptr;
};

// What a tile's marks are painted with (paintTile): no analysis feed — a display that found one took it for the one
// colour it averages to: a thread, its analysers and a history of 2 to 4 MB, for every compressor and dynamic band of the
// project — and, where the host shows very many faces, no analytic responses.
class TileTarget final : public ForwardingTarget {
public:
  TileTarget(PanelTarget& in, bool sparse) : ForwardingTarget(in), sparse_(sparse) {}
  devices::SpectrumFeed* signalFeed(const doc::Binding&) override { return nullptr; }
  devices::SpectrumFeed* traceFeed(const doc::PanelElement&) override { return nullptr; }
  GroupResponses* responses() override { return sparse_ ? nullptr : in_.responses(); }

private:
  bool sparse_;
};

}  // namespace

// ---- GroupPanelFace -------------------------------------------------------------------------------------------------

GroupPanelFace::GroupPanelFace(Source source, std::unique_ptr<PanelTarget> target)
    : source_(std::move(source)), target_(std::move(target)) {
  (void)sync();
}

GroupPanelFace::~GroupPanelFace() = default;

bool GroupPanelFace::sync() {
  if (lettingGo_) return false;  // (letGo: the sync that asked for it goes on after it)
  doc::PanelPtr p = source_ ? source_() : nullptr;
  const bool fresh = p != whole_;
  if (fresh) {
    whole_ = std::move(p);
    strip_.strip = whole_ ? doc::itemStrip(*whole_) : doc::ItemStrip{};
  }
  bool rebuilt = false;
  if (doc::PanelPtr now = strip_.strip.any() ? shownPanel(fresh) : whole_; now != panel_) {
    const std::vector<int32_t> went = kept(now, !fresh);
    letGo(went, !fresh);
    rebuild(now, !fresh, went);
    rebuilt = true;
    if ((source_ ? source_() : nullptr) != whole_) {  // (a drag that was taken back had changed the panel itself)
      (void)sync();
      return true;
    }
  }
  if (strip_.strip.any()) settleRow();
  return syncFolds() || rebuilt;
}

// ---- VS.45: the strip of items ----------------------------------------------------------------------------------------

doc::PanelPtr GroupPanelFace::shownPanel(bool fresh) {
  const doc::PanelElement& f = whole_->elements[static_cast<size_t>(strip_.strip.fold)];
  const bool open = showWhole_ || target_->foldOpen(f.id).value_or(doc::foldOpenByDefault(f));
  if (showWhole_) strip_.strip.widest = 0.0f;
  if (!strip_.settle(open, target_->selectedGroup(), fresh)) return panel_;
  if (strip_.width >= strip_.strip.w) return whole_;
  return std::make_shared<const doc::Panel>(doc::itemsPanel(*whole_, strip_.strip, strip_.width, strip_.from));
}

// Which elements stay when the face shows `p` instead: per element its place in `p`, -1: it goes. Another window of the same panel keeps
// what both list, in one order; another panel nothing.
std::vector<int32_t> GroupPanelFace::kept(const doc::PanelPtr& p, bool window) const {
  std::vector<int32_t> went(elements_.size(), -1);
  if (!window || !p || !panel_) return went;
  for (size_t i = 0, k = 0; i < p->elements.size() && k < elements_.size(); ++i) {
    size_t j = k;
    while (j < elements_.size() && panel_->elements[j].id != p->elements[i].id) ++j;
    if (j == elements_.size()) continue;
    k = j + 1;
    if (panel_->elements[j] == p->elements[i]) went[j] = static_cast<int32_t>(i);
  }
  return went;
}

// What goes ends what it has under way while every element is still in its place: a drag is taken back, a wheel run is its undo step
// (left open, the store's gesture would take in every later edit), what was typed is entered. The store tells its listeners at once
// and they sync this face: not now.
void GroupPanelFace::letGo(const std::vector<int32_t>& went, bool window) {
  const auto goes = [&](int32_t i) { return i >= 0 && static_cast<size_t>(i) < went.size() && went[static_cast<size_t>(i)] < 0; };
  lettingGo_ = true;
  if (goes(capture_)) elements_[static_cast<size_t>(capture_)]->cancelDrag(*target_);
  if (window) {
    for (size_t i = 0; i < went.size(); ++i)
      if (went[i] < 0) elements_[i]->endWheel(*target_);
    if (goes(focus_)) elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
  }
  lettingGo_ = false;
}

void GroupPanelFace::showWhole(bool on) {
  if (on == showWhole_) return;
  showWhole_ = on;
  whole_ = nullptr;  // (read again: the most the strip shows)
  (void)sync();
}

void GroupPanelFace::settleRow() {
  std::vector<int8_t>& memo = freshMemo();
  uint32_t r = 0;
  while (r < rowProbe_.size() && (rowProbe_[r] < 0 || !conditionHolds(static_cast<size_t>(rowProbe_[r]), memo))) ++r;
  strip_.row = r;
}

// Where a cable into a control of a column that is not shown ends: at what stands for the column's item on the face (the band's
// node on the response display), else at its mark on the bar; the columns of a row that is not on show, only when asked for a place
// at all (`shownOnly` false): at the fold.
std::optional<ControlAnchor> GroupPanelFace::columnAnchor(const doc::Binding& want, bool shownOnly) const {
  if (!whole_ || panel_ == whole_ || !strip_.strip.any()) return std::nullopt;
  const auto has = [&](const doc::PanelElement& e) { return std::find(e.bindings.begin(), e.bindings.end(), want) != e.bindings.end(); };
  const auto e = std::find_if(whole_->elements.begin(), whole_->elements.end(), has);
  if (e == whole_->elements.end() ||
      e->number(doc::kFoldSectionField, 0.0) != static_cast<double>(whole_->elements[static_cast<size_t>(strip_.strip.fold)].id))
    return std::nullopt;
  const double id = e->number(doc::kItemField, 0.0);
  for (const doc::ItemStrip::Item& i : strip_.strip.items) {
    if (static_cast<double>(i.item) != id) continue;
    if (strip_.inWindow(i) || (shownOnly && i.row != strip_.row)) return std::nullopt;
    for (const auto& [part, k] : stripParts_)
      if (std::optional<ControlAnchor> a = part->itemAnchor(i.group)) {
        const Rect r = elements_[k]->rect();
        a->at = {a->at.x + r.x0, a->at.y + r.y0};
        return a;
      }
    return std::nullopt;
  }
  return std::nullopt;
}

bool GroupPanelFace::syncFolds() {
  if (!panel_) return false;
  std::vector<uint8_t>& now = foldScratch_;
  now.clear();
  // SM.11: a fold's visibility condition joins its state (a mode change re-lays the panel out); evaluated with no
  // section folded (a source inside a folded section still selects).
  std::vector<uint8_t> keepHidden;
  keepHidden.swap(folds_.hidden);
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < panel_->elements.size(); ++i) {
    const doc::PanelElement& e = panel_->elements[i];
    if (e.kind != doc::kFoldKind) continue;
    const bool open = target_->foldOpen(e.id).value_or(doc::foldOpenByDefault(e));
    const bool cond = !e.when || i >= elements_.size() || shownNow(i, memo);
    now.push_back(static_cast<uint8_t>((open ? 1 : 0) | (cond ? 2 : 0)));
  }
  folds_.hidden.swap(keepHidden);
  // DS.1: a growing embed's size follows its children's folds (kept here under doc::embedFoldId) and their settings (a
  // mode row): those states and the document's revision join the key (only on a panel with such an embed).
  const doc::Project* project = growing_ ? target_->project() : nullptr;
  const std::vector<doc::DevicePtr>* list = nullptr;
  if (project != nullptr) {
    for (const doc::PanelElement& e : panel_->elements) {
      if (e.kind != doc::kEmbedKind || e.text(doc::kEmbedGrowField, "") != "on") continue;
      const doc::Binding* b = e.binding();
      if (b == nullptr) continue;
      if (list == nullptr)
        if (const doc::Track* t = doc::findDevice(*project, b->device).track) list = &t->devices;
      if (const doc::PanelPtr child = target_->childPanel(*b))
        for (const doc::PanelElement& c : child->elements)
          if (c.kind == doc::kFoldKind) {
            const std::optional<bool> o = target_->foldOpen(doc::embedFoldId(e.id, c.id));
            now.push_back(static_cast<uint8_t>(o ? (*o ? 5 : 4) : 8));
          }
    }
    const uint64_t rev = target_->revision();
    for (int k = 0; k < 8; ++k) now.push_back(static_cast<uint8_t>(rev >> (8 * k)));
  }
  if (foldsLaid_ && now == foldOpen_) return false;
  const bool first = !foldsLaid_;
  foldsLaid_ = true;
  foldOpen_ = now;
  ++layoutGen_;  // SW.P3: the tile's marks follow
  const auto place = [&] {  // the elements where the layout shows them (a growing embed at its grown width)
    if (!folds_.folds) return;
    for (size_t i = 0; i < elements_.size() && i < folds_.y.size(); ++i) {
      float w = panel_->elements[i].w;
      for (const EmbedGrowth& g : grown_)
        if (g.element == i) w = g.w;
      elements_[i]->setPlacement(folds_.y[i], folds_.h[i], w);
    }
  };
  const FoldState fold = [&](uint32_t id) { return target_->foldOpen(id); };
  bool hasFolds = false;
  for (const doc::PanelElement& e : panel_->elements) hasFolds = hasFolds || e.kind == doc::kFoldKind;
  if (!hasFolds) {  // no folds: as the document has it (DS.1: but for a growing embed)
    folds_ = {};
    folds_.width = panel_->width;
    folds_.height = panel_->height;
    for (size_t i = 0; i < elements_.size(); ++i) {  // (an embed that grew before: its own size again)
      const doc::PanelElement& d = panel_->elements[i];
      elements_[i]->setPlacement(d.y, d.h, d.w);
    }
    if (growEmbeds(*panel_, folds_, fold, list, &grown_)) {
      place();
      updateShape();
      liveKeys_.clear();
      return !first;
    }
    grown_.clear();
    return false;
  }
  folds_ = doc::foldLayout(
      *panel_, [&](const doc::PanelElement& e) { return target_->foldOpen(e.id).value_or(doc::foldOpenByDefault(e)); },
      [&](const doc::PanelElement& e) {  // (the condition as `now` read it: bit 2, folds in panel order)
        for (size_t i = 0, k = 0; i < panel_->elements.size(); ++i)
          if (panel_->elements[i].kind == doc::kFoldKind) {
            if (panel_->elements[i].id == e.id) return (now[k] & 2) != 0;
            ++k;
          }
        return true;
      });
  folds_.width += folds_.cut;  // VS.45: what is not shown of a strip of items is not on this panel to begin with
  folds_.cut = 0.0f;
  (void)growEmbeds(*panel_, folds_, fold, list, &grown_);
  place();
  updateShape();
  liveKeys_.clear();  // repaint the whole panel
  return !first;
}

bool GroupPanelFace::changedRects(std::vector<Rect>& out, Change what) {
  std::vector<int8_t>& memo = freshMemo();
  const bool known = liveKeys_.size() == elements_.size();
  liveKeys_.resize(elements_.size(), 0);
  ringReach_.resize(elements_.size(), 0);
  for (size_t i = 0; i < elements_.size(); ++i) {
    uint64_t key = shownNow(i, memo) ? elements_[i]->liveKey(*target_) | 1u : 0u;
    // MD.4: the rings the panel draws for the element (a control its bindings do not name: an EQ node's, a step's)
    ringScratch_.clear();
    if (key != 0u && key != Element::kAnyChange) {
      addRings(i, ringScratch_);
      for (const Ring& g : ringScratch_)
        for (const DepthArc& a : target_->depthArcs(g.b))
          key = (key * 0x9E3779B97F4A7C15ull) ^ a.wire.value ^ (static_cast<uint64_t>(std::bit_cast<uint32_t>(a.lo)) << 20) ^
                (static_cast<uint64_t>(std::bit_cast<uint32_t>(a.hi)) << 40) ^ std::bit_cast<uint32_t>(a.end) ^ (a.focused ? 1u : 0u) ^
                (a.bipolar ? 2u : 0u) ^ (g.b == ringHot_ ? 4u : 0u);
      if (greyed(i)) key ^= 0xA5A5A5A5A5A5A5A4ull;  // BR21.E
      key |= 1u;
    }
    uint32_t own = 0;  // MD.4: the most depth rings one of its own controls draws
    if (key != 0u)
      for (const doc::Binding& b : elements_[i]->desc().bindings)
        if (b.bound() && b.kind == doc::BindingKind::Control) own = std::max<uint32_t>(own, static_cast<uint32_t>(target_->depthArcs(b).size()));
    bool changed = known && key != liveKeys_[i];
    if (known && !changed && key == Element::kAnyChange) {
      changed = what == Change::Any;
      if (what == Change::Live) {
        movedScratch_.clear();
        changed = !elements_[i]->modulatedRects(movedScratch_);
        if (!changed) addLocal(i, out);
      }
    }
    if (changed) {
      const Rect r = elements_[i]->rect();
      // A driven ring reaches a unit past a knob's rect; MD.4: its own depth rings (a knob's, a slider's) one step each
      // further, the outermost's handle past that — as many as it has now or had at the last damage.
      const uint32_t reach = std::max<uint32_t>(own, ringReach_[i]);
      const float kOut = 3.0f + (reach > 0 ? kDepthStep * static_cast<float>(reach) + kDepthHandle : 0.0f);
      out.push_back({r.x0 - kOut, r.y0 - kOut, r.x1 + kOut, r.y1 + kOut});
      for (const Ring& g : drawn_)  // (where its rings were drawn, and where they go now)
        if (g.element == static_cast<int32_t>(i)) out.push_back(g.track.bounds(g.arcs));
      if (key == Element::kAnyChange) addRings(i, ringScratch_);
      for (const Ring& g : ringScratch_) out.push_back(g.track.bounds(g.arcs));
    }
    liveKeys_[i] = key;
    ringReach_[i] = static_cast<uint8_t>(std::min<uint32_t>(own, 255));
  }
  // AQ.6: the live range on a ring the panel draws (over an element that may not have moved).
  if (what == Change::Live)
    for (const Ring& g : drawn_)
      if (const DepthLive now = liveOf(g.b); now.lo != g.live.lo || now.hi != g.live.hi) out.push_back(g.track.bounds(g.arcs));
  return known;
}

DepthLive GroupPanelFace::liveOf(const doc::Binding& b) const {
  const ui::ModulationRing* m = target_->modulation(b);
  return m != nullptr && m->active ? DepthLive{m->liveLo, m->liveHi} : DepthLive{};
}

void GroupPanelFace::rebuild(const doc::PanelPtr& p, bool window, const std::vector<int32_t>& went) {
  liveKeys_.clear();
  recs_.clear();  // SW.P7 (and layoutGen_ moves below)
  layerSeen_.clear();
  untiled_.clear();
  dirty_.clear();
  ++layoutGen_;  // SW.P3
  // Unbound tabs keep their selection (by element id) across the rebuild.
  std::vector<std::pair<uint32_t, double>> keep;
  for (const std::unique_ptr<Element>& e : elements_)
    if (e->binding() == nullptr)
      if (const std::optional<double> s = e->selection(*target_)) keep.emplace_back(e->id(), *s);
  // VS.45: the elements that stay (both panels list what they share in one order), and where they are now.
  std::vector<std::unique_ptr<Element>> stay(window && p ? p->elements.size() : size_t{0});
  for (size_t j = 0; j < went.size(); ++j)
    if (went[j] >= 0) stay[static_cast<size_t>(went[j])] = std::move(elements_[j]);
  const auto now = [&](int32_t i) { return i >= 0 && static_cast<size_t>(i) < went.size() ? went[static_cast<size_t>(i)] : -1; };
  capture_ = now(capture_);
  focus_ = now(focus_);
  cable_ = now(cable_);
  cableTarget_ = now(cableTarget_);
  if (hovered_ >= 0) hovered_ = now(hovered_);
  if (!window) hovered_ = kNone;
  panel_ = p;
  elements_.clear();
  whenSource_.clear();
  whenFirst_.clear();
  greySource_.clear();
  target_->bindingsChanged();
  if (!p) return;
  elements_.reserve(p->elements.size());
  for (const doc::PanelElement& d : p->elements) {
    if (elements_.size() < stay.size() && stay[elements_.size()]) {
      elements_.push_back(std::move(stay[elements_.size()]));
      continue;
    }
    elements_.push_back(makeElement(d));
    elements_.back()->bind(*target_, host_);  // GU.6: an embedded panel reads its child through the target
    if (shown_ >= 0) elements_.back()->setShown(shown_ == 1);  // SM.10
    for (const auto& [id, v] : keep)
      if (id == d.id) elements_.back()->setLocalSelection(v);
  }
  for (const doc::PanelElement& d : p->elements) {  // AP.6: a condition's every term
    whenFirst_.push_back(static_cast<uint32_t>(whenSource_.size()));
    if (d.when)
      for (size_t t = 0; t < d.when->terms(); ++t) whenSource_.push_back(indexOf(d.when->termElement(t)));
  }
  whenFirst_.push_back(static_cast<uint32_t>(whenSource_.size()));
  for (const doc::PanelElement& d : p->elements) {  // BR21.E
    const double by = d.number(doc::kGreyByField, 0.0);
    greySource_.push_back(by >= 1.0 ? indexOf(static_cast<uint32_t>(by)) : -1);
  }
  for (const std::unique_ptr<Element>& e : elements_) e->linkPeers(elements_);  // PU.1
  stripParts_.clear();  // VS.45
  rowProbe_.clear();
  if (strip_.strip.any()) {
    for (const bool button : {false, true})  // (the fold last: only where nothing else stands for an item)
      for (size_t i = 0; i < elements_.size(); ++i)
        if ((p->elements[i].kind == doc::kItemsKind) == button)
          if (auto* part = dynamic_cast<StripPart*>(elements_[i].get())) {
            part->setStrip(&strip_);
            stripParts_.emplace_back(part, static_cast<uint32_t>(i));
          }
    rowProbe_.assign(strip_.strip.rows(), -1);
    for (size_t i = elements_.size(); i-- > 0;)
      if (const double r = p->elements[i].number(doc::kItemRowField, 0.0); p->elements[i].number(doc::kItemField, 0.0) >= 1.0 && r >= 0.0 && r < static_cast<double>(rowProbe_.size()))
        rowProbe_[static_cast<size_t>(r)] = static_cast<int32_t>(i);
  }
  foldsLaid_ = false;
  foldOpen_.clear();
  grown_.clear();
  growing_ = false;  // DS.1
  for (const doc::PanelElement& d : p->elements) growing_ = growing_ || (d.kind == doc::kEmbedKind && d.text(doc::kEmbedGrowField, "") == "on");
  updateShape();
}

void GroupPanelFace::updateShape() {
  round_ = false;
  corner_ = kCorner;
  if (!elements_.empty())
    if (const std::optional<FaceShape> o = elements_.front()->outline(); o && !o->round) {
      corner_ = o->radius;  // GU.7: a plate shape: the panel keeps its rectangle with that corner
    } else if (o) {
      const Rect r = elements_.front()->rect();
      // SM.10: a round plate shapes a panel with folds only while no open section shows below it (the Sampler's
      // settings under its oval: the panel is its rectangle again, so the section's controls take presses).
      if (folds_.folds && worldSize().y > r.y1 + 0.5f) return;
      round_ = true;
      roundShape_ = *o;
      roundShape_.centre = {roundShape_.centre.x + r.x0, roundShape_.centre.y + r.y0};
    }
}

FaceShape GroupPanelFace::shape() const noexcept {
  if (round_) return roundShape_;
  return {false, {0.0f, 0.0f}, corner_};
}

doc::FoldLayout viewFoldLayout(const doc::Panel& panel, const doc::PanelWindowView* v, const std::vector<doc::DevicePtr>* list) {
  return foldLayoutOf(panel, [v](uint32_t id) { return v != nullptr ? v->foldOpen(id) : std::nullopt; }, list);
}

doc::FoldLayout foldLayoutOf(const doc::Panel& panel, const FoldState& fold, const std::vector<doc::DevicePtr>* list,
                             std::vector<EmbedGrowth>* grown) {
  doc::FoldLayout f = settledFoldLayout(panel, fold, list);
  growEmbeds(panel, f, fold, list, grown);
  return f;
}

doc::FoldLayout settledFoldLayout(const doc::Panel& panel, const FoldState& fold, const std::vector<doc::DevicePtr>* list) {
  const auto open = [&](const doc::PanelElement& e) { return fold(e.id).value_or(doc::foldOpenByDefault(e)); };
  // SM.11: a term's source bound to a setting reads it; anything else holds.
  const auto settingOf = [&](uint32_t element) -> std::optional<double> {
    const doc::PanelElement* src = panel.find(element);
    const doc::Binding* b = src != nullptr ? src->binding() : nullptr;
    if (b == nullptr || b->kind != doc::BindingKind::Setting || list == nullptr) return std::nullopt;
    for (const doc::DevicePtr& d : *list) {
      if (d->id != b->device) continue;
      if (b->name == doc::kActiveSetting) return d->active ? 1.0 : 0.0;
      // AR.4: a note device's setting (the arpeggiator's lane switches: a lane that is off is taken out), its default
      // where it was never set.
      if (const doc::NoteDeviceType* nt = b->meta.empty() ? doc::noteDeviceTypeOf(*d) : nullptr)
        if (const doc::NoteParamSpec* ns = nt->param(b->name); ns != nullptr && !ns->runtime) return doc::noteDeviceValue(*d, *ns);
      if (const doc::DeviceValue* x = b->meta.empty() ? d->setting(b->name) : nullptr) return x->value;
      if (const doc::MetaInstance* m = !b->meta.empty() ? d->metaAt(b->meta) : nullptr)
        if (const doc::DeviceValue* x = m->setting(b->name)) return x->value;
      if (const doc::SettingSpec* gs = doc::isGroupDevice(*d) && b->meta.empty() ? doc::groupSetting(b->name) : nullptr) return gs->def;
      if (const meta::Type* t = meta::findType(b->meta.empty() ? doc::metaDeviceType(*d) : std::string_view{}))
        if (const int32_t k = t->settingIndex(b->name); k >= 0) return t->settings[static_cast<size_t>(k)].def;
      return std::nullopt;
    }
    return std::nullopt;
  };
  const auto shown = [&](const doc::PanelElement& e) {
    if (!e.when) return true;
    bool on = e.when->all;
    for (size_t t = 0; t < e.when->terms(); ++t) {
      const std::optional<double> x = settingOf(e.when->termElement(t));
      bool term = !x.has_value();
      for (const double want : e.when->termValues(t)) term = term || (x && std::fabs(*x - want) < 1e-6);
      on = e.when->all ? on && term : on || term;
    }
    return on;
  };
  return doc::foldLayout(panel, open, shown);
}

// DS.1 (doc::kEmbedGrowField): see the header.
bool growEmbeds(const doc::Panel& panel, doc::FoldLayout& f, const FoldState& fold, const std::vector<doc::DevicePtr>* list,
                std::vector<EmbedGrowth>* grown) {
  if (grown != nullptr) grown->clear();
  if (list == nullptr) return false;
  bool any = false;
  for (size_t i = 0; i < panel.elements.size(); ++i) {
    const doc::PanelElement& e = panel.elements[i];
    if (e.kind != doc::kEmbedKind || e.text(doc::kEmbedGrowField, "") != "on") continue;
    if (f.folds && i < f.hidden.size() && f.hidden[i] != 0) continue;
    // The largest shown size of its children (each laid out with the folds the parent keeps for this embed).
    Vec2 size{0.0f, 0.0f};
    for (const doc::Binding& b : e.bindings) {
      if (!b.bound() || b.kind != doc::BindingKind::Panel) continue;
      const doc::Panel* child = nullptr;
      for (const doc::DevicePtr& d : *list)
        if (d->id == b.device && d->panel) child = d->panel.get();
      if (child == nullptr) continue;
      const doc::FoldLayout c = settledFoldLayout(*child, [&](uint32_t id) { return fold(doc::embedFoldId(e.id, id)); }, list);
      size.x = std::max(size.x, c.width);
      size.y = std::max(size.y, c.height);
    }
    const float y0 = f.folds ? f.y[i] : e.y, h0 = f.folds ? f.h[i] : e.h;
    if (size.x <= e.w + 0.01f && size.y <= h0 + 0.01f) continue;
    if (!f.folds) {  // (a panel without folds: its own places, now laid out)
      f.folds = true;
      f.y.clear();
      f.h.clear();
      for (const doc::PanelElement& x : panel.elements) {
        f.y.push_back(x.y);
        f.h.push_back(x.h);
      }
      f.hidden.assign(panel.elements.size(), 0);
    }
    const float w = std::max(e.w, size.x), h = std::max(h0, size.y), dy = h - h0, bottom = y0 + h0;
    if (dy > 0.0f) {
      for (size_t j = 0; j < panel.elements.size(); ++j) {
        if (j == i) continue;
        if (f.y[j] >= bottom - 0.5f) f.y[j] += dy;                                   // below it: down
        else if (f.y[j] <= y0 && f.y[j] + f.h[j] >= bottom - 0.5f) f.h[j] += dy;    // spanning it: longer
      }
      f.height += dy;
    }
    f.h[i] = h;
    f.width = std::max(f.width, e.x + w);
    if (grown != nullptr) grown->push_back({i, w, h});
    any = true;
  }
  return any;
}

std::optional<FaceShape> panelShape(const doc::Panel& panel, const std::vector<doc::DevicePtr>* list, const doc::FoldLayout* folds) {
  if (panel.elements.empty()) return std::nullopt;
  doc::PanelElement placed;
  if (folds != nullptr && folds->folds && !folds->y.empty()) {
    placed = panel.elements.front();  // SM.9: as the fold layout places it
    placed.y = folds->y[0];
    placed.h = folds->h[0];
  }
  const doc::PanelElement& bottom = placed.kind.empty() ? panel.elements.front() : placed;
  if (const doc::DeviceId child = doc::embeddedGroup(bottom); child.valid()) {  // GU.6: the embedded child's outline
    if (list == nullptr) return std::nullopt;
    for (const doc::DevicePtr& d : *list)
      if (d->id == child && d->hasPanel()) {
        std::optional<FaceShape> o = panelShape(*d->panel, list);  // (groups nest as a tree: this ends)
        if (!o) return o;
        const doc::EmbedFit f = doc::embedFit(bottom.w, bottom.h, std::max(1.0f, doc::shownWidth(*d->panel)), std::max(1.0f, d->panel->height));
        o->centre = {bottom.x + f.x + o->centre.x * f.k, bottom.y + f.y + o->centre.y * f.k};
        o->radius *= f.k;
        o->ry *= f.k;
        return o;
      }
    return std::nullopt;
  }
  const std::unique_ptr<Element> e = makeElement(bottom);
  std::optional<FaceShape> o = e->outline();
  // SM.10: a round plate with an open fold section shown below it does not shape the panel.
  if (o && o->round && folds != nullptr && folds->folds && folds->height > bottom.y + bottom.h + 0.5f) return std::nullopt;
  if (o) o->centre = {o->centre.x + e->desc().x, o->centre.y + e->desc().y};
  return o;
}

int32_t GroupPanelFace::popupAt(Vec2 l) const {
  for (size_t k = elements_.size(); k-- > 0;)
    if (const std::optional<Rect> pr = elements_[k]->popupRect()) {
      const Rect r = elements_[k]->rect();
      if (l.x >= r.x0 + pr->x0 && l.x <= r.x0 + pr->x1 && l.y >= r.y0 + pr->y0 && l.y <= r.y0 + pr->y1) return static_cast<int32_t>(k);
    }
  return -1;
}

std::optional<Rect> GroupPanelFace::popupRect() const noexcept {
  for (const std::unique_ptr<Element>& e : elements_)
    if (const std::optional<Rect> pr = e->popupRect()) {
      const Rect r = e->rect();
      return Rect{r.x0 + pr->x0, r.y0 + pr->y0, r.x0 + pr->x1, r.y0 + pr->y1};
    }
  return std::nullopt;
}

void GroupPanelFace::paintPopup(ui::FacePainter& p, const FaceEnv& env) {
  if (env.theme == nullptr) return;
  ElementEnv ee;
  ee.theme = env.theme;
  ee.target = target_.get();
  ee.uiScale = env.uiScale;
  const float sc = p.transform().scale;
  const Vec2 o0 = p.transform().origin;
  for (size_t i = 0; i < elements_.size(); ++i) {
    Element& e = *elements_[i];
    if (!e.popupRect()) continue;
    const Rect r = e.rect();
    ui::FacePainter q = p.at({{o0.x + r.x0 * sc, o0.y + r.y0 * sc}, sc});
    ee.hovered = hovered_ == static_cast<int32_t>(i);
    ee.focused = focus_ == static_cast<int32_t>(i);
    e.paintPopup(q, ee);
  }
}

void GroupPanelFace::setPopupOverFace(bool on) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  for (const std::unique_ptr<Element>& e : elements_) e->setPopupOverFace(on);
}

// GU.7: the host polls the panel while ANY element's reader is live (several displays and voice faces on one panel).
uint32_t GroupPanelFace::AnyReader::read(std::span<FaceVoice>) { return 0; }
uint64_t GroupPanelFace::AnyReader::serial() const noexcept { return 0; }
bool GroupPanelFace::AnyReader::live() const noexcept {
  for (const std::unique_ptr<Element>& e : face->elements_)
    if (VoiceTapReader* r = e->voiceReader(*face->target_); r != nullptr && r->live()) return true;
  return false;
}

void GroupPanelFace::setShown(bool shown) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  shown_ = shown ? 1 : 0;
  for (const std::unique_ptr<Element>& e : elements_) e->setShown(shown);
}

void GroupPanelFace::saveLocal(std::vector<std::pair<uint32_t, double>>& out) const {
  for (const std::unique_ptr<Element>& e : elements_)
    if (e->binding() == nullptr)
      if (const std::optional<double> s = e->selection(*target_)) out.emplace_back(e->id(), *s);
}

void GroupPanelFace::restoreLocal(std::span<const std::pair<uint32_t, double>> from) {
  for (const auto& [id, v] : from)
    for (const std::unique_ptr<Element>& e : elements_)
      if (e->id() == id) e->setLocalSelection(v);
}

VoiceTapReader* GroupPanelFace::voices() const noexcept {
  if (tiled_) return nullptr;  // BIGSET-2: (asking a display for its reader makes its tap and feed)
  VoiceTapReader* one = nullptr;
  size_t n = 0;
  for (const std::unique_ptr<Element>& e : elements_)
    if (VoiceTapReader* r = e->voiceReader(*target_)) {
      one = r;
      ++n;
    }
  if (n <= 1) return one;
  any_.face = this;
  return &any_;
}

bool GroupPanelFace::pollVoices() {
  bool changed = false, due = false;
  // AQ.9: a display on screen that stands still is not painted: it hears that it is there, so that only one that is not (in
  // a folded section, scrolled out, on a panel drawn as a tile) takes itself for hidden and lets its feed go.
  const Rect part = std::exchange(part_, Rect{});
  std::vector<int8_t>* memo = part.x1 > part.x0 && part.y1 > part.y0 && !tiled_ ? &freshMemo() : nullptr;
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (memo != nullptr && elements_[i]->voiceReader(*target_) != nullptr) {
      const Rect r = elements_[i]->rect();
      if (r.x0 < part.x1 && r.x1 > part.x0 && r.y0 < part.y1 && r.y1 > part.y0 && shownNow(i, *memo)) elements_[i]->stillShown();
    }
    if (elements_[i]->pollVoices(*target_)) {
      markMoved(i);
      changed = true;
    }
    // MX.16: an element that wants its frame tick now (the Math plot following a cabled value at display rate).
    due = due || elements_[i]->nextWake() <= 0.0;
  }
  if (due && host_ != nullptr) host_->wakePoll();  // (AQ.9: not faceNeedsUpdate: a panel host repaints all of the panel for that)
  return changed;
}

bool GroupPanelFace::frameTick() { return !tiled_ && tickElements(); }  // SW.P3: a tile shows no values

bool GroupPanelFace::update(double now) {
  bool changed = false;
  for (size_t i = 0; i < elements_.size(); ++i)
    if (elements_[i]->update(now)) {
      markMoved(i);
      changed = true;
    }
  return changed;
}

double GroupPanelFace::nextWake() const noexcept {
  double due = std::numeric_limits<double>::infinity();
  for (const std::unique_ptr<Element>& e : elements_) due = std::min(due, e->nextWake());
  return due;
}

bool GroupPanelFace::ticking() const noexcept {
  if (tiled_) return false;  // SW.P3
  for (const std::unique_ptr<Element>& e : elements_)
    if (e->ticking()) return true;
  return false;
}

// ---- bug-mod-ghost --------------------------------------------------------------------------------------------------

bool GroupPanelFace::modulatedControls() const {
  const uint64_t rev = target_->revision();
  if (rev == modulatedRev_ && panel_ == modulatedPanel_) return modulated_ || displayGhost_;
  modulatedRev_ = rev;
  modulatedPanel_ = panel_;
  bool any = false;
  for (const std::unique_ptr<Element>& e : elements_) {
    for (const doc::Binding& b : e->desc().bindings)
      any = any || (b.bound() && b.kind == doc::BindingKind::Control && target_->driven(b));
    if (!any) e->visitControls([&](const doc::Binding& b, const Rect&) { any = any || target_->driven(b); });
    if (any) break;
  }
  modulated_ = any;
  return modulated_ || displayGhost_;
}

bool GroupPanelFace::ghostsLive() const { return !tiled_ && modulatedControls() && target_->modulationLive(); }

void GroupPanelFace::tellShown(const Rect& part) {
  if (tiled_) return;
  const double now = MetaFace::clockNow();
  if (now >= toldAt_ && now - toldAt_ < kTellSeconds) return;
  toldAt_ = now;
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (!shownNow(i, memo)) continue;
    const Rect e = elements_[i]->rect();
    const Rect in{std::max(part.x0, e.x0) - e.x0, std::max(part.y0, e.y0) - e.y0, std::min(part.x1, e.x1) - e.x0, std::min(part.y1, e.y1) - e.y0};
    if (in.x1 > in.x0 && in.y1 > in.y0) elements_[i]->tellShown(*target_, in);
  }
}

bool GroupPanelFace::pollGhosts() {
  if (tiled_) return false;  // SW.P3
  if (!modulatedControls()) return false;
  const uint64_t s = target_->modulationSerial();
  if (s == ghostSerial_) return false;
  ghostSerial_ = s;
  return true;
}

bool GroupPanelFace::ghostRects(std::vector<Rect>& out) {
  if (popupRect() || (source_ && source_() != whole_)) return false;
  const size_t first = out.size();
  if (changedRects(out, Change::Live)) return true;
  out.resize(first);
  return false;
}

bool GroupPanelFace::tickElements() {
  bool changed = false;
  for (size_t i = 0; i < elements_.size(); ++i)
    if (elements_[i]->frameTick(*target_)) {
      markMoved(i);
      changed = true;
    }
  return changed;
}

void GroupPanelFace::markMoved(size_t i) {
  if (moved_.size() != elements_.size()) moved_.assign(elements_.size(), 0);
  moved_[i] = 1;
  if (dirty_.size() != elements_.size()) dirty_.assign(elements_.size(), 1);
  dirty_[i] = 1;  // SW.P7: re-recorded at its next paint
}

bool GroupPanelFace::movedRects(std::vector<Rect>& out) {
  if (moved_.size() != elements_.size() || popupRect()) {
    moved_.clear();
    return false;
  }
  // A face shown by several sections answers only the first poll of a frame: every section showing it moved.
  for (size_t i = 0; i < elements_.size(); ++i)
    if (moved_[i] == 1)
      if (const void* src = elements_[i]->liveSource())
        for (size_t j = 0; j < elements_.size(); ++j)
          if (moved_[j] == 0 && elements_[j]->liveSource() == src) moved_[j] = 2;
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (moved_[i] == 0 || !shownNow(i, memo)) continue;
    movedScratch_.clear();
    elements_[i]->liveRects(movedScratch_);
    addLocal(i, out);
  }
  std::fill(moved_.begin(), moved_.end(), uint8_t{0});
  return true;
}

void GroupPanelFace::addLocal(size_t i, std::vector<Rect>& out) const {
  constexpr float kOut = 2.0f;  // anti-aliasing past the rect
  const Rect r = elements_[i]->rect();
  for (const Rect& l : movedScratch_) {
    const Rect d{std::max(r.x0 + l.x0, r.x0) - kOut, std::max(r.y0 + l.y0, r.y0) - kOut, std::min(r.x0 + l.x1, r.x1) + kOut,
                 std::min(r.y0 + l.y1, r.y1) + kOut};
    if (d.x1 > d.x0 && d.y1 > d.y0) out.push_back(d);
  }
}

bool GroupPanelFace::animating() const noexcept {
  for (const std::unique_ptr<Element>& e : elements_)
    if (e->animating()) return true;
  return false;
}

Vec2 GroupPanelFace::worldSize() const noexcept {
  if (!panel_) return {120.0f, 60.0f};
  return {std::max(1.0f, folds_.folds ? folds_.width : panel_->width), std::max(1.0f, folds_.folds ? folds_.height : panel_->height)};
}

int32_t GroupPanelFace::indexOf(uint32_t id) const noexcept {
  for (size_t i = 0; i < elements_.size(); ++i)
    if (elements_[i]->id() == id) return static_cast<int32_t>(i);
  return -1;
}

// memo: per element 0 unknown, 1 its condition holds, 2 it does not (a condition's source is evaluated once per pass;
// chains of conditions follow their sources; a cycle reads as hidden). SM.13: a condition reads its source's value
// even while the source sits in a FOLDED section (folding is view state: it never changes which controls apply — the
// Sampler's closed face picks its mini knobs by the mode row, which only the expanded panel shows); a source hidden by
// its own condition is hidden to it (EQ.3, kWhenHidden).
bool GroupPanelFace::shownNow(size_t i, std::vector<int8_t>& memo) const {
  if (i < folds_.hidden.size() && folds_.hidden[i] != 0) return false;  // SM.9: in a folded section
  return conditionHolds(i, memo);
}

bool GroupPanelFace::greyed(size_t i) const {
  const int32_t s = i < greySource_.size() ? greySource_[i] : -1;
  return s >= 0 && std::fabs(elements_[static_cast<size_t>(s)]->selection(*target_).value_or(0.0)) > 1e-6;
}

bool GroupPanelFace::conditionHolds(size_t i, std::vector<int8_t>& memo) const {
  if (memo[i] != 0) return memo[i] == 1;
  const std::optional<doc::Visibility>& when = elements_[i]->desc().when;
  if (!when) return (memo[i] = 1) == 1;
  memo[i] = 2;  // (while it is evaluated: a cycle is hidden)
  // AP.6: each term (a source and its values); the condition holds when any (all: every) term holds.
  bool on = when->all;
  for (size_t t = 0; t < when->terms(); ++t) {
    const int32_t src = whenSource_[whenFirst_[i] + t];
    bool term = false;
    if (src >= 0) {
      const std::vector<double>& values = when->termValues(t);
      if (!conditionHolds(static_cast<size_t>(src), memo)) {  // EQ.3 (panel.h kWhenHidden): shown while its source is hidden
        for (const double want : values) term = term || want == doc::kWhenHidden;
      } else if (const std::optional<double> v = elements_[static_cast<size_t>(src)]->selection(*target_)) {
        for (const double want : values) term = term || std::fabs(*v - want) < 1e-6;
      }
    }
    on = when->all ? on && term : on || term;
  }
  memo[i] = on ? 1 : 2;
  return on;
}

std::vector<int8_t>& GroupPanelFace::freshMemo() const {
  memo_.assign(elements_.size(), 0);
  return memo_;
}

bool GroupPanelFace::shown(size_t i) const {
  std::vector<int8_t>& memo = freshMemo();
  return i < elements_.size() && shownNow(i, memo);
}

int32_t GroupPanelFace::triggerFoldAt(Vec2 l, int32_t* element) const {
  if (!panel_) return -1;
  for (size_t k = 0; k < elements_.size(); ++k) {
    const doc::PanelElement& f = elements_[k]->desc();
    if (f.kind != doc::kFoldKind) continue;
    const double id = f.number("toggle", 0.0);
    if (!(id >= 1.0)) continue;
    const int32_t i = indexOf(static_cast<uint32_t>(id));
    if (i < 0 || !shown(static_cast<size_t>(i))) continue;
    const Rect r = elements_[static_cast<size_t>(i)]->rect();
    if (l.x >= r.x0 && l.x <= r.x1 && l.y >= r.y0 && l.y <= r.y1) {
      if (element != nullptr) *element = i;
      return static_cast<int32_t>(k);
    }
  }
  return -1;
}

int32_t GroupPanelFace::elementAt(Vec2 l) const {
  if (const int32_t pop = popupAt(l); pop >= 0) return pop;  // GU.5b: an open popup is on top of everything
  std::vector<int8_t>& memo = freshMemo();
  for (size_t k = elements_.size(); k-- > 0;) {
    const Element& e = *elements_[k];
    if (!e.interactive() || !shownNow(k, memo)) continue;
    const Rect r = e.rect();
    if (e.hit({l.x - r.x0, l.y - r.y0})) return static_cast<int32_t>(k);
  }
  return -1;
}

ui::TileAtlas* GroupPanelFace::atlas() const noexcept {
  ui::Widget* w = host_ != nullptr ? host_->hostWidget() : nullptr;
  ui::UiTree* t = w != nullptr ? w->tree() : nullptr;
  return t != nullptr && t->resources() != nullptr ? t->resources()->tiles : nullptr;
}

// SW.P3: element `e` as painted (its static layers in their colours, then its live layer) at one px per unit, averaged
// over its rect: each triangle's area times its mean vertex colour, summed (coverage clamped to 1). Once per tile
// layout, not per frame. (Clips are not looked at: an engine section's face leaves out what its section does not show,
// AQ.6; every section used to get the mean of the whole face.)
ui::Rgba GroupPanelFace::meanColour(Element& e, const ElementEnv& env) {
  if (!markList_) markList_ = std::make_unique<ui::DrawList>();
  ui::DrawList& dl = *markList_;
  dl.reset(4096, 4096);
  const Rect rr = e.rect();
  ui::FacePainter q(dl, {{0.0f, 0.0f}, 1.0f});
  for (uint32_t layer = 0; layer < e.staticLayerCount(); ++layer) {
    const Rgba col = e.staticLayerColour(*env.theme, layer);
    if (ui::alphaOf(col) == 0) continue;
    q.setTint(col);
    e.paintStatic(q, layer);
  }
  ui::FacePainter live(dl, {{0.0f, 0.0f}, 1.0f});  // (IS.4: a painter without a tint; one of white would paint all of it white)
  e.paintLive(live, env);  // (its value now: the mark keeps it while the panel is a tile)
  const std::span<const ui::Vertex> v = dl.vertices();
  const std::span<const uint32_t> ix = dl.indices();
  double r = 0.0, g = 0.0, b = 0.0, a = 0.0;
  for (size_t k = 0; k + 2 < ix.size(); k += 3) {
    const ui::Vertex& p0 = v[ix[k]];
    const ui::Vertex& p1 = v[ix[k + 1]];
    const ui::Vertex& p2 = v[ix[k + 2]];
    const double area = 0.5 * std::fabs(static_cast<double>(p1.pos.x - p0.pos.x) * (p2.pos.y - p0.pos.y) -
                                        static_cast<double>(p2.pos.x - p0.pos.x) * (p1.pos.y - p0.pos.y));
    for (const ui::Vertex* q3 : {&p0, &p1, &p2}) {
      const double w = area / 3.0 * ui::alphaOf(q3->col) / 255.0;
      r += w * ui::redOf(q3->col), g += w * ui::greenOf(q3->col), b += w * ui::blueOf(q3->col), a += w;
    }
  }
  const double cell = std::max(1e-6, static_cast<double>(rr.x1 - rr.x0) * (rr.y1 - rr.y0));
  if (!(a > 0.0)) return 0;
  const auto ch = [&](double c) { return static_cast<uint32_t>(std::clamp(std::lround(c / a), 0l, 255l)); };
  return ui::rgba(ch(r), ch(g), ch(b), static_cast<uint32_t>(std::lround(std::min(1.0, a / cell) * 255.0)));
}

bool GroupPanelFace::tileAt(float pxPerUnit) const noexcept {
  const Vec2 ws = worldSize();
  return std::max(ws.x, ws.y) * pxPerUnit < kTilePx;
}

void GroupPanelFace::paintTile(ui::FacePainter& p, const FaceEnv& env) {
  const ui::Theme& th = *env.theme;
  const Vec2 ws = worldSize();
  if (tileLayout_ != layoutGen_ || tileTheme_ != &th) {  // the marks: the largest shown elements, by area
    tileLayout_ = layoutGen_;
    tileTheme_ = &th;
    marks_.clear();
    std::vector<int8_t>& memo = freshMemo();
    std::vector<std::pair<float, size_t>> big;
    for (size_t i = 0; i < elements_.size(); ++i) {
      if (!shownNow(i, memo)) continue;
      const Rect r = elements_[i]->rect();
      const float area = (r.x1 - r.x0) * (r.y1 - r.y0);
      // (the bottom element of a round panel is its plate; an element as large as the panel is a background)
      if (!(area > 0.0f) || (round_ && i == 0) || area >= 0.9f * ws.x * ws.y) continue;
      big.emplace_back(area, i);
    }
    const size_t n = std::min(big.size(), kTileMarks);
    std::partial_sort(big.begin(), big.begin() + static_cast<std::ptrdiff_t>(n), big.end(),
                      [](const auto& x, const auto& y) { return x.first > y.first || (x.first == y.first && x.second < y.second); });
    TileTarget quiet(*target_, env.sparse);
    ElementEnv ee;
    ee.theme = &th;
    ee.target = &quiet;
    ee.uiScale = env.uiScale;
    for (size_t k = 0; k < n; ++k) {
      Element& e = *elements_[big[k].second];
      if (const Rgba c = meanColour(e, ee); ui::alphaOf(c) != 0) marks_.push_back({e.rect(), c});
    }
    // A round panel's plate is its bottom element (a dial's face, its glyph): the plate takes that element's colour.
    tilePlate_ = th.face.body;
    if (round_ && !elements_.empty())
      if (const Rgba c = meanColour(*elements_[0], ee); ui::alphaOf(c) != 0)
        tilePlate_ = ui::lerp(th.face.body, c | 0xFF000000u, static_cast<float>(ui::alphaOf(c)) / 255.0f);
  }
  // Device px, whole pixels, plain quads (a tile is a few px: no corners or anti-aliasing to see): the frame (the rim's
  // colour when selected or hovered), the plate inside it one px in, a title bar along the top, the marks.
  ui::DrawList& dl = p.drawList();
  const float sc = p.transform().scale;
  const Vec2 o = p.transform().origin;
  auto dev = [&](const Rect& r) {
    return Rect{std::round(o.x + r.x0 * sc), std::round(o.y + r.y0 * sc), std::round(o.x + r.x1 * sc), std::round(o.y + r.y1 * sc)};
  };
  const Rgba rim = env.selected ? th.circuit.selected : (env.hovered && hovered_ == kFrame ? th.circuit.hover : th.face.frame);
  if (round_) {  // (an oval: its rounded box)
    const float rx = roundShape_.radius, ry = roundShape_.ry > 0.0f ? roundShape_.radiusY() : rx;
    const Rect b = dev({roundShape_.centre.x - rx, roundShape_.centre.y - ry, roundShape_.centre.x + rx, roundShape_.centre.y + ry});
    const float rr = 0.5f * std::min(b.x1 - b.x0, b.y1 - b.y0);
    dl.addRoundedRectFilled(b, rr, rim);
    if (b.x1 - b.x0 > 2.0f && b.y1 - b.y0 > 2.0f) dl.addRoundedRectFilled({b.x0 + 1.0f, b.y0 + 1.0f, b.x1 - 1.0f, b.y1 - 1.0f}, rr - 1.0f, tilePlate_);
  } else {
    const Rect b = dev({0.0f, 0.0f, ws.x, ws.y});
    dl.addRectFilled(b, rim);
    if (b.x1 - b.x0 > 2.0f && b.y1 - b.y0 > 2.0f) {
      dl.addRectFilled({b.x0 + 1.0f, b.y0 + 1.0f, b.x1 - 1.0f, b.y1 - 1.0f}, th.face.body);
      const float bar = std::max(1.0f, std::round(std::min(ws.y * 0.2f, 16.0f) * sc));
      dl.addRectFilled({b.x0 + 1.0f, b.y0 + 1.0f, b.x1 - 1.0f, std::min(b.y1 - 1.0f, b.y0 + 1.0f + bar)}, th.face.frame);
    }
  }
  for (const Mark& m : marks_) {
    const Rect d = dev(m.r);
    // (a mark under a px still shows as one: its colour is what the element averages to)
    dl.addRectFilled({d.x0, d.y0, std::max(d.x1, d.x0 + 1.0f), std::max(d.y1, d.y0 + 1.0f)}, m.colour);
  }
}

void GroupPanelFace::paintJacks(ui::FacePainter& p, const FaceEnv& env) const {
  if (tileAt(p.transform().scale) && cable_ < 0 && !popupRect()) return;
  Face::paintJacks(p, env);
}

namespace {
// TH.3 (Theme::Style::device Chip, the mock C): a panel's plate as an IC — the body inset by the pin length, a row of
// pins down each side (one every 9 units, kept off the corners), a notch half-disc at the top's centre and a pin-1 dot.
// Paint cost: one body, two outlines, ~ height / 9 pin quads a side (≈ 40 for a 180-unit panel), one disc, one dot.
void paintChipPlate(ui::FacePainter& p, const ui::Theme& th, Vec2 ws) {
  constexpr float kPin = 3.0f, kPitch = 9.0f, kPinH = 3.0f, kEnd = 7.0f;
  const Rect body{kPin, 0.0f, std::max(kPin + 1.0f, ws.x - kPin), ws.y};
  const Rgba pin = ui::lerp(th.face.frame, th.face.handle, 0.5f);
  auto quad = [&](float x0, float y0, float x1, float y1) {  // (a plain quad: 4 vertices)
    const Vec2 q[4] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    p.convex(q, pin);
  };
  for (float y = kEnd; y + kPinH <= ws.y - kEnd; y += kPitch) {
    quad(0.0f, y, kPin + 0.5f, y + kPinH);
    quad(ws.x - kPin - 0.5f, y, ws.x, y + kPinH);
  }
  p.roundedRect(body, 2.0f, th.face.body);
  outlineRect(p, {body.x0 + 0.6f, 0.6f, body.x1 - 0.6f, ws.y - 0.6f}, 1.4f, 1.2f, th.face.frame);
  const float notch = std::min(6.0f, (body.x1 - body.x0) * 0.08f);
  if (notch >= 2.0f) {
    Vec2 half[9];  // the notch: the lower half of a disc on the top edge (nothing drawn outside the panel)
    for (int k = 0; k < 9; ++k) {
      const float a = std::numbers::pi_v<float> * static_cast<float>(k) / 8.0f;
      half[k] = {ws.x * 0.5f + notch * std::cos(a), notch * std::sin(a)};
    }
    p.convex(half, ui::lerp(th.face.body, ui::rgba(0, 0, 0), 0.6f));
    p.disc({body.x0 + 6.0f, ws.y - 6.0f}, 1.6f, th.face.frame);  // pin 1
  }
}
}  // namespace

void GroupPanelFace::paintLive(ui::FacePainter& p, const FaceEnv& env) {
  (void)sync();
  stats_ = {};
  // SW.P3 (a gesture on it: drawn in full). BIGSET-2: a tile's displays let go at once; drawn in full, the paint takes them again.
  const bool tile = tileAt(p.transform().scale) && cable_ < 0 && !popupRect();
  if (std::exchange(tiled_, tile) != tile && shown_ == 1)
    for (const std::unique_ptr<Element>& e : elements_) e->setShown(!tile);
  if (tiled_) {
    drawn_.clear();  // (no rings to hit)
    paintTile(p, env);
    return;
  }
  const ui::Theme& th = *env.theme;
  const Vec2 ws = worldSize();
  lastXf_ = p.transform();  // SW.U4
  // The plate: the meta faces' body and frame (GU.5b: a round panel's bottom element is its plate).
  if (!round_ && th.style.device == ui::Theme::DeviceStyle::Chip) {
    paintChipPlate(p, th, ws);  // TH.3 (Ribbon & Silicon): the plate as a chip
  } else if (!round_) {
    p.roundedRect({0.0f, 0.0f, ws.x, ws.y}, corner_, th.face.body);
    outlineRect(p, {0.6f, 0.6f, ws.x - 0.6f, ws.y - 0.6f}, std::max(0.0f, corner_ - 0.6f), 1.2f, th.face.frame);
  }
  ui::TileAtlas* at = atlas();
  ElementTiles& cache = elementTiles();
  const float sc = p.transform().scale;
  const Vec2 o0 = p.transform().origin;
  tilesWanted_ = 0.0f;
  std::vector<int8_t>& memo = freshMemo();
  ElementEnv ee;
  ee.theme = &th;
  ee.target = target_.get();
  ee.uiScale = env.uiScale;
  // bug-mod-ghost: the ghost pass's target (made at the first ghost) and the responses whose reads tell a display's ghost.
  std::optional<GhostTarget> ghost;
  GroupResponses* responses = target_->responses();
  // SW.P2: a partial repaint (the damage of the few controls a ghost or a voice moved) paints only the elements that
  // reach its clip. An element draws inside its rect, a unit past it (a driven ring) and its own depth rings one step
  // each further (what changedRects damages for it); the panel's rings of it (below) are made for every element
  // (drawn_ is hit-tested) and clipped by the list.
  const ui::ClipRect clip = p.drawList().clip();
  const auto reaches = [&](const Rect& r, float out) {
    return o0.x + (r.x1 + out) * sc >= static_cast<float>(clip.x0) && o0.x + (r.x0 - out) * sc <= static_cast<float>(clip.x1) &&
           o0.y + (r.y1 + out) * sc >= static_cast<float>(clip.y0) && o0.y + (r.y0 - out) * sc <= static_cast<float>(clip.y1);
  };
  const bool whole = o0.x >= static_cast<float>(clip.x0) && o0.y >= static_cast<float>(clip.y0) &&
                     o0.x + ws.x * sc <= static_cast<float>(clip.x1) && o0.y + ws.y * sc <= static_cast<float>(clip.y1);
  const float aa = 3.0f + 2.0f / std::max(sc, 1e-3f);  // (the driven ring, anti-aliasing)
  auto outside = [&](const Element& e, const Rect& r) {
    if (whole || reaches(r, aa)) return false;
    uint32_t own = 0;
    for (const doc::Binding& b : e.desc().bindings)
      if (b.bound() && b.kind == doc::BindingKind::Control) own = std::max<uint32_t>(own, static_cast<uint32_t>(target_->depthArcs(b).size()));
    return own == 0 || !reaches(r, aa + kDepthStep * static_cast<float>(own) + kDepthHandle);
  };
  // SW.P7: the recordings (what they were made with; one per element).
  checkRecordings(th, env.uiScale, p);
  if (recs_.size() != elements_.size()) recs_.resize(elements_.size());
  if (dirty_.size() != elements_.size()) dirty_.assign(elements_.size(), 1);
  if (untiled_.size() != elements_.size()) untiled_.assign(elements_.size(), 0);
  ui::DrawList& dl = p.drawList();
  ui::Atlas* glyphs = p.text() != nullptr ? p.text()->atlas().get() : nullptr;
  bool culled = false;
  const bool hadDisplayGhost = displayGhost_;
  displayGhost_ = false;
  drawn_.clear();  // MD.4: this paint's rings
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (!shownNow(i, memo)) continue;
    Element& e = *elements_[i];
    const Rect r = e.rect();
    const Vec2 o{std::round(o0.x + r.x0 * sc), std::round(o0.y + r.y0 * sc)};
    const bool skip = outside(e, r);
    culled = culled || skip;
    for (uint32_t layer = 0; !skip && layer < e.staticLayerCount(); ++layer) {
      const Rgba col = e.staticLayerColour(th, layer);
      if (ui::alphaOf(col) == 0) continue;
      bool drawn = false;
      if (at != nullptr && !e.staticLayerVolatile(layer)) {
        const uint64_t key = e.staticLayerKey(layer);
        const auto it = cache.map.find(ElementTiles::key(key, layer, sc, at));
        if (it != cache.map.end() && it->second.tile.scale == sc && ui::layerReady(*at, it->second.tile)) {
          ui::drawLayer(p.drawList(), *at, it->second.tile, o, sc, col);
          it->second.used = cache.epoch;
          drawn = true;
          ++stats_.fromTiles;
        } else if (!(it != cache.map.end() && it->second.tile.failed) && !layerMoves(i, layer, key, env.frame)) {
          tilesWanted_ = sc;
          untiled_[i] = 1;
        }
      }
      if (!drawn) {
        ui::FacePainter q = p.at({o, sc});
        q.setTint(col);
        e.paintStatic(q, layer);
        ++stats_.direct;
      }
    }
    if (!skip) {
      ++stats_.drawn;
      ee.hovered = hovered_ == static_cast<int32_t>(i);
      ee.focused = focus_ == static_cast<int32_t>(i);
      // SW.P7: its live layer and ghost from its recording, unless it may draw differently now (LiveRec).
      LiveRec& rec = recs_[i];
      const bool same = rec.gen == recGen_ && rec.origin.x == o.x && rec.origin.y == o.y && rec.scale == sc;
      if (env.frame == 0 || rec.passFrame != env.frame) {
        rec.several = env.frame != 0 && rec.passes > 1;
        rec.passes = 0;
        rec.passFrame = env.frame;
      }
      ++rec.passes;
      bool replay = same && rec.held && dirty_[i] == 0 && rec.hovered == ee.hovered && rec.focused == ee.focused && clip.x0 >= rec.clip.x0 &&
                    clip.y0 >= rec.clip.y0 && clip.x1 <= rec.clip.x1 && clip.y1 <= rec.clip.y1;
      if (replay && !(env.frame != 0 && rec.frame == env.frame)) {  // (within one frame nothing it shows moves)
        replay = !rec.perFrame && e.liveKey(*target_) == rec.key;
        if (replay) rec.frame = env.frame;
      }
      if (!replay) {
        const bool straight = rec.gen == recGen_ && rec.perFrame && !rec.several && rec.passes == 1;
        if (!straight && !recList_) recList_ = std::make_unique<ui::DrawList>();
        ui::DrawList& rl = straight ? dl : *recList_;
        const uint32_t idx0 = straight ? static_cast<uint32_t>(dl.indices().size()) : 0;
        if (!straight) rl.reset(dl.targetWidth(), dl.targetHeight());
        // Drawn under this pass's clip (a kind may leave out what it cannot reach: ui::clipSeries), grown to the last
        // recording's when only the clip moved — the damage rects of a frame reaching it — so it serves them all.
        rec.clip = same ? ui::ClipRect{std::min(clip.x0, rec.clip.x0), std::min(clip.y0, rec.clip.y0), std::max(clip.x1, rec.clip.x1),
                                       std::max(clip.y1, rec.clip.y1)}
                        : clip;
        if (!straight)
          rl.pushClip({static_cast<float>(rec.clip.x0), static_cast<float>(rec.clip.y0), static_cast<float>(rec.clip.x1),
                       static_cast<float>(rec.clip.y1)});
        ui::FacePainter q = p.on(rl, {o, sc});
        const uint64_t uses = responses != nullptr ? responses->uses() : 0;
        if (responses != nullptr) responses->clearSawGhost();
        e.paintLive(q, ee);
        // bug-mod-ghost: the element's ghost over it, where live modulation has its values (or its response) now.
        rec.sawGhost = responses != nullptr && responses->sawGhost();
        rec.ghost = rec.sawGhost || e.ghosted(*target_);
        if (rec.ghost) {
          if (!ghost) ghost.emplace(*target_);
          ui::FacePainter g = p.on(rl, {o, sc});
          g.setGhost(Element::kGhostOpacity);
          ElementEnv ge = ee;
          ge.target = &*ghost;
          ge.hovered = ge.focused = false;
          ge.ghost = true;
          e.paintGhost(g, ge);
        }
        if (!straight) rl.popClip();
        rec.key = e.liveKey(*target_);  // (after the paint: a kind may read what it shows lazily)
        std::span<const ui::DrawCmd> c = rl.commands();
        rec.held = !straight;
        if (straight) {
          // (Its own commands: those with indices behind the ones there were. Not by their number: it may have gone on with the last
          // one, and the list drops one that stayed empty.)
          size_t k = c.size();
          while (k > 0 && c[k - 1].idxOffset + c[k - 1].idxCount > idx0) --k;
          c = c.subspan(k);
          ++stats_.straight;
        } else {
          const std::span<const ui::Vertex> v = rl.vertices();
          const std::span<const uint32_t> x = rl.indices();
          rec.vtx.assign(v.begin(), v.end());
          rec.idx.assign(x.begin(), x.end());
          rec.cmd.assign(c.begin(), c.end());
        }
        bool sampled = false;  // tiles or images: they may be rebuilt or evicted between frames
        rec.glyphPages = 0;
        for (const ui::DrawCmd& k : c) {
          if (ui::isAtlasPageTexture(k.texture)) rec.glyphPages |= 1u << (k.texture - 1);
          sampled = sampled || k.texture >= ui::kFirstUserTexture;
        }
        const bool response = responses != nullptr && responses->uses() != uses;  // (GroupResponses::uses)
        // (an element that cannot tell what it shows — kAnyChange — may show what lands outside any signal: a background
        // job's result picked up at its paint, the Math plot's poles)
        rec.perFrame = rec.key == Element::kAnyChange || rec.sawGhost || sampled || response;
        rec.gen = recGen_;
        rec.frame = env.frame;
        rec.origin = o;
        rec.scale = sc;
        rec.hovered = ee.hovered;
        rec.focused = ee.focused;
        dirty_[i] = 0;
        ++stats_.recorded;
      } else {
        ++stats_.replayed;
      }
      if (rec.held) dl.appendRecorded(rec.vtx, rec.idx, rec.cmd);
      if (rec.glyphPages != 0 && glyphs != nullptr) glyphs->touchMask(rec.glyphPages);  // (resident while replayed)
      if (greyed(i)) p.roundedRect(r, 2.0f, ui::mulAlpha(th.face.body, 0.62f));  // BR21.E: a veil of the plate over it
      displayGhost_ = displayGhost_ || rec.sawGhost;
      if (rec.ghost) ++stats_.ghosts;
    }
    // MD.4: the ranges of its controls it does not draw itself, over it.
    const size_t first = drawn_.size();
    addRings(i, drawn_);
    for (size_t k = first; k < drawn_.size(); ++k) {
      Ring& g = drawn_[k];
      const std::span<const DepthArc> arcs = target_->depthArcs(g.b);
      ringArcs_.assign(arcs.begin(), arcs.end());
      snapDepthArcs(ringArcs_, target_->info(g.b).steps);  // a stepped control: the steps it switches over
      const bool hot = g.b == ringHot_ || (ringDrag_.active() && std::any_of(ringArcs_.begin(), ringArcs_.end(), [&](const DepthArc& a) {
                                             return a.wire == ringDrag_.wire();
                                           }));
      g.live = liveOf(g.b);  // MD.5
      paintDepthArcs(p, g.track, ringArcs_, th.face.body, hot, g.live);
    }
  }
  if (culled) displayGhost_ = displayGhost_ || hadDisplayGhost;  // SW.P2: a display not painted keeps what it said
  if (responses != nullptr) responses->usePositions(target_.get(), false);  // (the ghost target goes now)
  // GU.5: a mod source's cable on the pointer: a hanging curve from its handle, the control a release wires outlined.
  if (cable_ >= 0 && static_cast<size_t>(cable_) < elements_.size()) {
    const Element& src = *elements_[static_cast<size_t>(cable_)];
    const Vec2 h = src.cableHandle().value_or(Vec2{src.desc().w * 0.5f, src.desc().h * 0.5f});
    const Vec2 a{src.desc().x + h.x, src.desc().y + h.y}, b = cableTo_;
    const float sag = std::min(40.0f, 0.2f * std::hypot(b.x - a.x, b.y - a.y));
    std::array<Vec2, 17> pts;
    for (size_t k = 0; k < pts.size(); ++k) {
      const float u = static_cast<float>(k) / static_cast<float>(pts.size() - 1);
      pts[k] = {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u + sag * 4.0f * u * (1.0f - u)};
    }
    if (cableTarget_ >= 0 && static_cast<size_t>(cableTarget_) < elements_.size()) {
      const Rect r = elements_[static_cast<size_t>(cableTarget_)]->rect();
      outlineRect(p, {r.x0 - 2.0f, r.y0 - 2.0f, r.x1 + 2.0f, r.y1 + 2.0f}, 3.0f, 1.5f, th.circuit.selected);
    }
    p.polyline(pts, 2.4f, ui::mulAlpha(th.face.signal, 0.95f));
    p.disc(b, 2.5f, th.face.signal);
  }
  // SW.U4: the keyboard focus's ring round its element (accent.focus, at least 2 device px, just outside it).
  if (keyFocusShown_ && focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size() && !elements_[static_cast<size_t>(focus_)]->drawsOwnFocus() &&
      shown(static_cast<size_t>(focus_))) {
    const Rect r = elements_[static_cast<size_t>(focus_)]->rect();
    const float w = std::max(1.2f, 2.0f / std::max(sc, 1e-3f)), g = 1.0f + w * 0.5f;
    outlineRect(p, {r.x0 - g, r.y0 - g, r.x1 + g, r.y1 + g}, 3.0f, w, th.accent.focus);
    // (an element with several controls stepped by the arrows: the one they step, ringed thinner inside it)
    if (const std::vector<std::pair<doc::Binding, Rect>> cs = focusedControls(); cs.size() > 1) {
      const Rect c = cs[static_cast<size_t>(std::clamp(subControl_, 0, static_cast<int32_t>(cs.size()) - 1))].second;
      outlineRect(p, {r.x0 + c.x0, r.y0 + c.y0, r.x0 + c.x1, r.y0 + c.y1}, 2.0f, w * 0.6f, th.accent.focus);
    }
  }
  // The block's selection / hover rim.
  const Rgba rim = env.selected ? th.circuit.selected : (env.hovered && hovered_ == kFrame ? th.circuit.hover : 0u);
  if (round_ && roundShape_.ry > 0.0f)  // SM.9: an oval
    ellipseRing(p, roundShape_.centre, roundShape_.radius - 0.75f, roundShape_.radiusY() - 0.75f, env.selected ? 1.75f : 1.25f, rim);
  else if (round_) p.ring(roundShape_.centre, roundShape_.radius - 0.75f, env.selected ? 1.75f : 1.25f, rim);
  else outlineRect(p, {0.6f, 0.6f, ws.x - 0.6f, ws.y - 0.6f}, kCorner - 0.6f, env.selected ? 1.75f : 1.25f, rim);
}

// ---- SW.P7: recorded live layers -----------------------------------------------------------------------------------

void GroupPanelFace::checkRecordings(const ui::Theme& th, float uiScale, const ui::FacePainter& p) {
  ui::TextSystem* text = p.text();
  const uint64_t evictions = text != nullptr && text->atlas() ? text->atlas()->evictions() : 0;
  const uint64_t rev = target_->revision();
  // (the tokens as well as the theme's address: a theme swapped in where an old one was freed)
  if (&th == recTheme_ && th.face == recFaceTokens_ && th.device == recDeviceTokens_ && th.style == recStyle_ && th.fonts == recFonts_ &&
      uiScale == recUiScale_ && text == recText_ && evictions == recEvictions_ && rev == recRevision_ && layoutGen_ == recLayout_)
    return;
  recTheme_ = &th;
  recFaceTokens_ = th.face;
  recDeviceTokens_ = th.device;
  recStyle_ = th.style;
  recFonts_ = th.fonts;
  recUiScale_ = uiScale;
  recText_ = text;
  recEvictions_ = evictions;
  recRevision_ = rev;
  recLayout_ = layoutGen_;
  invalidateRecordings();
}

// ---- MD.4: range rings ---------------------------------------------------------------------------------------------

void GroupPanelFace::addRings(size_t i, std::vector<Ring>& out) const {
  const Element& e = *elements_[i];
  const Rect er = e.rect();
  const size_t first = out.size();
  e.visitControls([&](const doc::Binding& b, const Rect& r) {
    if (b.kind != doc::BindingKind::Control) return;
    const size_t n = target_->depthArcs(b).size();
    if (n == 0) return;
    std::optional<DepthTrack> t = e.depthTrackFor(b, r);
    if (!t) return;
    Ring g{static_cast<int32_t>(i), b, {er.x0 + r.x0, er.y0 + r.y0, er.x0 + r.x1, er.y0 + r.y1}, t->translate({er.x0, er.y0}),
           static_cast<uint32_t>(n)};
    // a control in the same place as one before (a tempo slider's time and sync): outside its rings
    for (size_t k = first; k < out.size(); ++k)
      if (out[k].control.x0 == g.control.x0 && out[k].control.y0 == g.control.y0 && out[k].control.x1 == g.control.x1 &&
          out[k].control.y1 == g.control.y1)
        g.track.outward(out[k].track.step * static_cast<float>(out[k].arcs) + 1.0f);
    out.push_back(std::move(g));
  });
}

void GroupPanelFace::refreshRings() const {
  rings_.clear();
  if (target_ == nullptr) return;
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < elements_.size(); ++i)
    if (shownNow(i, memo)) addRings(i, rings_);
}

int32_t GroupPanelFace::ringAt(Vec2 l, float pxPerUnit) const noexcept {
  refreshRings();  // (no paint needed: a press right after a document change finds the ring where it now is)
  for (size_t k = rings_.size(); k-- > 0;)
    if (depthArcAt(rings_[k].track, l, rings_[k].arcs, pxPerUnit)) return static_cast<int32_t>(k);
  return -1;
}

int32_t GroupPanelFace::ringControlAt(Vec2 l, float pxPerUnit) const noexcept {
  if (const int32_t k = ringAt(l, pxPerUnit); k >= 0) return k;
  for (size_t k = rings_.size(); k-- > 0;) {
    const Rect& r = rings_[k].control;
    if (l.x >= r.x0 - 2.0f && l.x <= r.x1 + 2.0f && l.y >= r.y0 - 2.0f && l.y <= r.y1 + 2.0f) return static_cast<int32_t>(k);
  }
  return -1;
}

bool GroupPanelFace::setRingHot(int32_t ring) {
  doc::Binding b = ring >= 0 && static_cast<size_t>(ring) < rings_.size() ? rings_[static_cast<size_t>(ring)].b : doc::Binding{};
  if (b == ringHot_) return false;
  ringHot_ = std::move(b);
  return true;
}

int32_t GroupPanelFace::cableTargetAt(Vec2 l) const {
  const int32_t i = elementAt(l);
  if (i < 0 || i == cable_) return -1;
  const doc::Binding* b = elements_[static_cast<size_t>(i)]->binding();
  return b != nullptr && b->kind == doc::BindingKind::Control ? i : -1;
}

std::string GroupPanelFace::portKey(doc::DeviceId group, const doc::Binding& b) {
  if (b.device == group) return b.name;
  return b.name + "@" + std::to_string(b.device.value);
}

doc::Binding GroupPanelFace::controlOfKey(doc::DeviceId group, std::string_view key) {
  const size_t at = key.rfind('@');
  if (at == std::string_view::npos) return key.empty() ? doc::Binding{} : doc::controlBinding(group, std::string(key));
  uint32_t id = 0;
  for (const char c : key.substr(at + 1)) {
    if (c < '0' || c > '9' || id > 100000000u) return {};
    id = id * 10u + static_cast<uint32_t>(c - '0');
  }
  if (at == 0 || id == 0) return {};
  return doc::controlBinding(doc::DeviceId{id}, std::string(key.substr(0, at)));
}

std::string GroupPanelFace::paramAt(Vec2 local) const {
  const int32_t i = elementAt(local);
  if (i < 0) return {};
  const Element& el = *elements_[static_cast<size_t>(i)];
  const doc::Binding* b = el.controlAt({local.x - el.rect().x0, local.y - el.rect().y0});  // (GU.6: inside an embed)
  if (b == nullptr || !b->meta.empty()) return {};
  // BR22.B: a group's offered Mix bar (doc::offersGroupMix) takes a cable: the drop makes its block.
  if (b->kind != doc::BindingKind::Control && !(b->kind == doc::BindingKind::Setting && b->name == doc::kGroupMixSetting)) return {};
  return portKey(owner_, *b);
}

std::optional<ControlAnchor> GroupPanelFace::elementAnchor(size_t i) const {
  if (i >= elements_.size()) return std::nullopt;
  const Element& e = *elements_[i];
  const Rect r = e.rect();
  ControlAnchor a = e.anchor().value_or(ControlAnchor{{e.desc().w * 0.5f, e.desc().h * 0.5f}, 0.0f, e.desc().w * 0.5f});
  a.at = {a.at.x + r.x0, a.at.y + r.y0};
  return a;
}

std::optional<ControlAnchor> GroupPanelFace::bindingAnchor(const doc::Binding& want, bool shownOnly) const {
  if (!want.bound()) return std::nullopt;
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (shownOnly && !shownNow(i, memo)) continue;
    if (std::optional<ControlAnchor> a = elements_[i]->anchorFor(want, shownOnly)) {  // (GU.6: an embed's inner control)
      const Rect r = elements_[i]->rect();
      a->at = {a->at.x + r.x0, a->at.y + r.y0};
      return a;
    }
  }
  return columnAnchor(want, shownOnly);  // VS.45
}

std::optional<ControlAnchor> GroupPanelFace::controlAnchor(std::string_view param) const {
  return bindingAnchor(controlOfKey(owner_, param), true);
}

std::optional<ControlAnchor> GroupPanelFace::controlHome(std::string_view param) const {
  if (std::optional<ControlAnchor> now = controlAnchor(param)) return now;
  return bindingAnchor(controlOfKey(owner_, param), false);  // on another tab: where it is placed
}

void GroupPanelFace::liveRects(std::vector<Rect>& out) const {
  const Vec2 ws = worldSize();
  out.push_back({0.0f, 0.0f, ws.x, ws.y});
  if (const std::optional<Rect> pr = popupRect()) out.push_back(*pr);
}

bool GroupPanelFace::needsPrepare(float pxPerUnit) const noexcept {
  if (tileAt(pxPerUnit)) return false;  // SW.P3: a tile uses no element tiles
  if (tilesWanted_ > 0.0f && tilesWanted_ == pxPerUnit && atlas() != nullptr) return true;
  for (const std::unique_ptr<Element>& e : elements_)
    if (e->needsPrepare(pxPerUnit)) return true;  // GU.6: an embedded panel's own tiles
  return false;
}

void GroupPanelFace::attach(FaceHost* host) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  // SW.P3: a host's new scene that keeps this face attaches it again: its elements are bound to it already (a rebuilt
  // element is bound as it is made), no rebinding (an engine section's face looked up by a made key) per re-layout.
  if (host == host_ && host != nullptr) return;
  host_ = host;
  for (const std::unique_ptr<Element>& e : elements_) e->bind(*target_, host_);
}

GroupPanelFace::LayerSeen& GroupPanelFace::layerSeen(size_t i, uint32_t layer) {
  if (layerSeen_.size() != elements_.size() * kSeenLayers) layerSeen_.assign(elements_.size() * kSeenLayers, {});
  return layerSeen_[i * kSeenLayers + std::min(layer, kSeenLayers - 1)];
}

bool GroupPanelFace::layerMoves(size_t i, uint32_t layer, uint64_t key, uint64_t frame) {
  LayerSeen& s = layerSeen(i, layer);
  if (s.key == key) {
    if (s.moving && !(frame != 0 && frame == s.frame)) s.moving = false;  // (another pass of the frame is no later sight)
    return s.moving;
  }
  const bool first = s.key == 0;
  s = {key, frame, !first && std::find(passed_.begin(), passed_.end(), key) == passed_.end()};
  if (s.moving) passed_[passedAt_++ % passed_.size()] = key;
  return s.moving;
}

// AQ.6: true: the elements drawn without a tile have one now (preparedRects: they, not the host's whole canvas, which each
// table level a note crossed repainted: 9 – 15 % of a core under vibrato on a level's edge). Drawn once more because a
// layer's shapes that overlap blend twice drawn directly, once in its tile.
bool GroupPanelFace::prepare(float pxPerUnit) {
  if (tileAt(pxPerUnit)) return false;  // SW.P3
  ui::TileAtlas* at = atlas();
  if (at == nullptr) return false;
  tilesWanted_ = 0.0f;
  ElementTiles& cache = elementTiles();
  ++cache.epoch;
  prepared_.clear();
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (!shownNow(i, memo)) continue;
    const Element& e = *elements_[i];
    for (uint32_t layer = 0; layer < e.staticLayerCount(); ++layer) {
      if (e.staticLayerVolatile(layer) || layerSeen(i, layer).moving) continue;  // CP.1, AQ.6: drawn directly while it changes
      TileEntry& t = cache.map[ElementTiles::key(e.staticLayerKey(layer), layer, pxPerUnit, at)];
      t.used = cache.epoch;
      if (t.tile.scale == pxPerUnit && (ui::layerReady(*at, t.tile) || t.tile.failed)) continue;
      ui::LayerTile fresh;
      (void)ui::recordLayer(*at, cache.scratch, e.desc().w, e.desc().h, pxPerUnit, [&](ui::FacePainter& p) { e.paintStatic(p, layer); }, fresh);
      t.tile = fresh;
      ++stats_.tilesBuilt;
    }
  }
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (!shownNow(i, memo)) continue;
    const bool again = i < untiled_.size() && std::exchange(untiled_[i], uint8_t{0}) != 0;
    if (elements_[i]->prepare(pxPerUnit) || again) {  // (GU.6: or an embedded panel's own)
      const Rect r = elements_[i]->rect();
      prepared_.push_back({r.x0 - 2.0f, r.y0 - 2.0f, r.x1 + 2.0f, r.y1 + 2.0f});
    }
  }
  cache.prune();
  return !prepared_.empty();
}

bool GroupPanelFace::preparedRects(std::vector<Rect>& out) const {
  out.insert(out.end(), prepared_.begin(), prepared_.end());
  return true;
}

int32_t GroupPanelFace::hitTest(Vec2 l, float pxPerUnit) const noexcept {
  if (const int32_t pop = popupAt(l); pop >= 0) return pop;  // GU.5b: outside the panel too
  if (const int32_t k = ringAt(l, pxPerUnit); k >= 0) return rings_[static_cast<size_t>(k)].element;  // MD.4: a range ring
  const Vec2 ws = worldSize();
  const bool outside = l.x < 0.0f || l.y < 0.0f || l.x > ws.x || l.y > ws.y || (round_ && !roundShape_.contains(l, 0.75f));
  if (outside) {  // SM.9: outside a round / oval plate (its rim drawn in); MD.4: but a control's rings reaching past it
    if (target_ != nullptr) {
      std::vector<int8_t>& memo = freshMemo();
      for (size_t k = elements_.size(); k-- > 0;) {
        if (!elements_[k]->interactive() || !shownNow(k, memo)) continue;
        const Rect r = elements_[k]->rect();
        if ((elements_[k]->pastPlate() || elements_[k]->altPress({l.x - r.x0, l.y - r.y0}, *target_, pxPerUnit)) &&
            elementAt(l) == static_cast<int32_t>(k))
          return static_cast<int32_t>(k);
      }
    }
    return kNone;
  }
  int32_t i = elementAt(l);
  if (i < 0) (void)triggerFoldAt(l, &i);  // SM.11: the press reaches the face (a double-click unfolds)
  return i >= 0 ? i : kFrame;
}

bool GroupPanelFace::onPointer(const FacePointer& e) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  const bool used = pointerImpl(e);
  if (used && strip_.strip.any()) (void)sync();  // VS.45: another band selected, the bar moved: other columns, and the press goes on
  if (used && e.kind == FacePointer::Kind::Down) wakeFocused();  // TI.1: a press opened (or clicked in) a type-in
  return used;
}

bool GroupPanelFace::pointerImpl(const FacePointer& e) {
  using K = FacePointer::Kind;
  (void)sync();
  auto local = [&](int32_t i) {
    FacePointer x = e;
    const Rect r = elements_[static_cast<size_t>(i)]->rect();
    x.local = {e.local.x - r.x0, e.local.y - r.y0};
    return x;
  };
  // MD.5: whether the pointer is over a modulation ring (a generic one or an element's own): the ring's cursor.
  if (capture_ < 0 && !ringDrag_.active() && (e.kind == K::Move || e.kind == K::Down || e.kind == K::Leave))
    ringOver_ = e.kind != K::Leave && (ringAt(e.local, e.pxPerUnit) >= 0 || altPress(e.local, e.pxPerUnit));
  if (ringDrag_.active()) {  // MD.4: a ring's depth drag runs
    if (e.kind == K::Leave) return false;
    const bool used = ringDrag_.pointer(e, *target_);
    if (!ringDrag_.active()) (void)setRingHot(ringControlAt(e.local, e.pxPerUnit));
    return used;
  }
  if (e.kind == K::Move || e.kind == K::Leave) {  // MD.4: the rings under the pointer lit
    const bool lit = setRingHot(e.kind == K::Move ? ringControlAt(e.local, e.pxPerUnit) : -1);
    if (capture_ < 0) {
      if (e.kind == K::Leave) return lit;
      const int32_t i = elementAt(e.local);
      return (i >= 0 && elements_[static_cast<size_t>(i)]->onPointer(local(i), *target_)) || lit;
    }
  }
  if (capture_ >= 0 && static_cast<size_t>(capture_) < elements_.size()) {
    const int32_t c = capture_;
    if (e.kind == K::Up) capture_ = -1;
    if (e.kind == K::Leave) return false;
    const bool used = elements_[static_cast<size_t>(c)]->onPointer(local(c), *target_) || e.kind == K::Up || e.kind == K::Move;
    // GU.5: a mod source's cable follows the pointer; released on a control, the cable is made (one undo step).
    if (c == cable_) {
      cableTo_ = e.local;
      cableTarget_ = cableTargetAt(e.local);
      if (e.kind == K::Up) {
        const int32_t to = cableTarget_;
        cable_ = cableTarget_ = -1;
        if (to >= 0) {
          const doc::Binding from = *elements_[static_cast<size_t>(c)]->binding();
          const doc::Binding into = *elements_[static_cast<size_t>(to)]->binding();
          (void)target_->connect(from, into);  // (the host's scene may rebuild; this face stays)
        }
      }
    }
    return used;
  }
  switch (e.kind) {
    case K::Down: {
      if (const int32_t k = e.button == ui::PointerButton::Left ? ringAt(e.local, e.pxPerUnit) : -1; k >= 0) {  // MD.4: a ring's
        endWheel();
        const Ring g = rings_[static_cast<size_t>(k)];
        const std::span<const DepthArc> arcs = target_->depthArcs(g.b);
        const std::optional<size_t> a = depthArcAt(g.track, e.local, arcs.size(), e.pxPerUnit);
        if (a && *a < arcs.size() && target_->info(g.b).editable) {
          const DepthArc arc = arcs[*a];
          ringDrag_.press(e, g.track, arc, *target_);
        }
        (void)setRingHot(k);
        return true;  // (a ring's press is never the control under it)
      }
      int32_t i = elementAt(e.local);
      endWheel();  // GU.13: a press ends a wheel run (its undo step) before anything else
      if (focus_ >= 0 && focus_ != i && static_cast<size_t>(focus_) < elements_.size()) {
        elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
        i = elementAt(e.local);  // AQ.7: the text it committed (a Math equation) may have given the panel other elements
      }
      focus_ = i;
      keyFocusShown_ = false;  // SW.U4: a pointer press: no ring (pressFocused puts it back)
      int32_t trigger = -1;
      const int32_t fold = triggerFoldAt(e.local, &trigger);
      if (i < 0 && fold < 0) return false;
      // (an edit made by the element may rebuild the host's scene; this face and its elements stay)
      const Element* const pressed = i >= 0 ? elements_[static_cast<size_t>(i)].get() : nullptr;
      const bool used = i >= 0 && elements_[static_cast<size_t>(i)]->onPointer(local(i), *target_);
      // VS.45: a band it selected may have brought other columns already: the pressed element has another place among them.
      if (const auto at = std::find_if(elements_.begin(), elements_.end(), [&](const auto& x) { return x.get() == pressed; }); i >= 0 && at != elements_.end())
        i = static_cast<int32_t>(at - elements_.begin());
      if (!used && fold >= 0 && (i < 0 || i == trigger)) {  // SM.11: a double-click on the fold's trigger toggles it
        if (e.clicks < 2 || e.button != ui::PointerButton::Left) return false;
        const doc::PanelElement& f = elements_[static_cast<size_t>(fold)]->desc();
        target_->setFoldOpen(f.id, !target_->foldOpen(f.id).value_or(doc::foldOpenByDefault(f)));
        return true;
      }
      if (i < 0) return false;
      if (used && static_cast<size_t>(i) < elements_.size() && elements_[static_cast<size_t>(i)]->dragging()) {
        capture_ = i;
        if (elements_[static_cast<size_t>(i)]->cableHandle()) {  // GU.5: a mod source's cable comes out
          cable_ = i;
          cableTo_ = e.local;
          cableTarget_ = -1;
        }
      }
      return used;
    }
    case K::Move: {
      const int32_t i = elementAt(e.local);
      return i >= 0 && elements_[static_cast<size_t>(i)]->onPointer(local(i), *target_);
    }
    case K::Wheel: {  // GU.7: an element that uses the wheel (the harmonic editor's scroll / zoom, a scope's zoom)
      const int32_t i = elementAt(e.local);
      return i >= 0 && elements_[static_cast<size_t>(i)]->onPointer(local(i), *target_);
    }
    case K::Up:
    case K::Leave: return false;
  }
  return false;
}

void GroupPanelFace::endWheel() {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  for (const std::unique_ptr<Element>& e : elements_) e->endWheel(*target_);
}

void GroupPanelFace::visitControls(const Element::ControlVisitor& fn) const {
  std::vector<int8_t>& memo = freshMemo();
  for (size_t i = 0; i < elements_.size(); ++i) {
    if (!shownNow(i, memo)) continue;
    const Rect er = elements_[i]->rect();
    elements_[i]->visitControls([&](const doc::Binding& b, const Rect& r) {
      fn(b, {er.x0 + r.x0, er.y0 + r.y0, er.x0 + r.x1, er.y0 + r.y1});
    });
  }
}

const doc::Binding* GroupPanelFace::controlAt(Vec2 local) const {
  const int32_t i = elementAt(local);
  if (i < 0) return nullptr;
  const Element& e = *elements_[static_cast<size_t>(i)];
  const doc::Binding* b = e.controlAt({local.x - e.rect().x0, local.y - e.rect().y0});
  return b != nullptr && b->kind == doc::BindingKind::Control ? b : nullptr;
}

// DR.1: the element under `local` (shown, taking presses) names the Sampler a dropped file goes to.
doc::DeviceId GroupPanelFace::sampleTargetAt(Vec2 local) const {
  if (const int32_t i = elementAt(local); i >= 0) {
    const Element& e = *elements_[static_cast<size_t>(i)];
    if (const doc::DeviceId d = e.sampleTargetAt({local.x - e.rect().x0, local.y - e.rect().y0}, *target_); d.valid()) return d;
  }
  // BR.AF: a slot that takes no presses of its own (an empty Sampler well: no part of the face there) still takes a
  // sample: the shown elements under the point, top first.
  std::vector<int8_t>& memo = freshMemo();
  for (size_t k = elements_.size(); k-- > 0;) {
    const Element& e = *elements_[k];
    const Rect r = e.rect();
    if (local.x < r.x0 || local.x > r.x1 || local.y < r.y0 || local.y > r.y1 || !shownNow(k, memo)) continue;
    if (const doc::DeviceId d = e.sampleTargetAt({local.x - r.x0, local.y - r.y0}, *target_); d.valid()) return d;
  }
  return {};
}
bool GroupPanelFace::setSampleHover(std::optional<Vec2> local) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  bool changed = false;
  const int32_t at = local ? elementAt(*local) : -1;
  for (size_t k = 0; k < elements_.size(); ++k) {
    Element& e = *elements_[k];
    const bool here = static_cast<int32_t>(k) == at;
    changed = e.setSampleHover(here ? std::optional<Vec2>(Vec2{local->x - e.rect().x0, local->y - e.rect().y0}) : std::nullopt,
                               *target_) || changed;
  }
  return changed;
}

bool GroupPanelFace::dragging() const noexcept {
  if (ringDrag_.active()) return true;  // MD.4
  return capture_ >= 0 && static_cast<size_t>(capture_) < elements_.size() && elements_[static_cast<size_t>(capture_)]->dragging();
}

bool GroupPanelFace::holdsMoves() const noexcept {
  if (ringDrag_.active()) return true;
  return capture_ >= 0 && static_cast<size_t>(capture_) < elements_.size() && elements_[static_cast<size_t>(capture_)]->holdsMoves();
}

bool GroupPanelFace::altPress(Vec2 l, float pxPerUnit) const {
  if (ringAt(l, pxPerUnit) >= 0) return true;  // MD.4: Alt+click on a ring flips its polarity
  const int32_t i = elementAt(l);
  if (i < 0 || target_ == nullptr) return false;
  const Rect r = elements_[static_cast<size_t>(i)]->rect();
  return elements_[static_cast<size_t>(i)]->altPress({l.x - r.x0, l.y - r.y0}, *target_, pxPerUnit);
}

void GroupPanelFace::cancelDrag() {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  ringDrag_.cancel(*target_);  // MD.4
  if (capture_ >= 0 && static_cast<size_t>(capture_) < elements_.size()) elements_[static_cast<size_t>(capture_)]->cancelDrag(*target_);
  capture_ = -1;
  cable_ = cableTarget_ = -1;
}

// TI.1: after an input event the focused element may have work due (a type-in's caret blink restarted): the host pumps
// (Face::update / nextWake) at its next frame. Nothing is asked while nothing is due.
void GroupPanelFace::wakeFocused() {
  if (host_ == nullptr || focus_ < 0 || static_cast<size_t>(focus_) >= elements_.size()) return;
  if (elements_[static_cast<size_t>(focus_)]->nextWake() < std::numeric_limits<double>::infinity()) host_->faceNeedsUpdate(*this);
}

bool GroupPanelFace::onKey(const ui::KeyEvent& e) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  const bool used =
      focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size() && elements_[static_cast<size_t>(focus_)]->onKey(e, *target_);
  if (used && strip_.strip.any()) (void)sync();  // VS.45
  if (used) wakeFocused();
  if (used || !keyFocusShown_ || !e.down) return used;
  // SW.U4: the keyboard focus's own keys, after the element's.
  const ui::Mods chord = e.mods & ui::mod::kChordMask;
  if (e.key == ui::key::kTab && (chord & ~ui::mod::kShift) == 0) return focusControl((chord & ui::mod::kShift) != 0, focusWrap_);
  if ((chord & ~ui::mod::kShift) == 0 && (e.key == ui::key::kUp || e.key == ui::key::kDown || e.key == ui::key::kLeft || e.key == ui::key::kRight))
    if (stepSubControl(e.key, (chord & ui::mod::kShift) != 0)) return true;
  if (chord != ui::mod::kNone || e.repeat) return false;
  if (e.key == ui::key::kEscape) {
    focusLost();
    return true;
  }
  if (e.key == ui::key::kReturn || e.key == ui::key::kSpace) return pressFocused();
  return false;
}

// SW.U4: the keyboard-focused element's editable controls (Element::visitControls), each once, in its order.
std::vector<std::pair<doc::Binding, Rect>> GroupPanelFace::focusedControls() const {
  std::vector<std::pair<doc::Binding, Rect>> out;
  if (focus_ < 0 || static_cast<size_t>(focus_) >= elements_.size()) return out;
  elements_[static_cast<size_t>(focus_)]->visitControls([&](const doc::Binding& b, const Rect& r) {
    if (b.kind != doc::BindingKind::Control) return;
    const BoundInfo& i = target_->info(b);
    if (!i.valid || !i.editable) return;
    for (const auto& [o, _] : out)
      if (o == b) return;
    out.emplace_back(b, r);
  });
  return out;
}

// SW.U4: the arrows on a keyboard-focused element that has no keys of its own (a display with handles: an envelope's,
// a response's nodes; an engine face): Left / Right pick which of its controls (when it has several), Up / Down step
// that one by its step (a stepped control: one step; else 1 % of its travel, Shift: 0.1 %). One undo step per press.
bool GroupPanelFace::stepSubControl(ui::Key k, bool fine) {
  const std::vector<std::pair<doc::Binding, Rect>> cs = focusedControls();
  if (cs.empty()) return false;
  const int32_t n = static_cast<int32_t>(cs.size());
  subControl_ = std::clamp(subControl_, 0, n - 1);
  const bool pick = n > 1 && (k == ui::key::kLeft || k == ui::key::kRight);
  if (pick) {
    subControl_ = (subControl_ + (k == ui::key::kRight ? 1 : n - 1)) % n;
    return true;
  }
  const doc::Binding& b = cs[static_cast<size_t>(subControl_)].first;
  const BoundInfo& i = target_->info(b);
  const double step = i.steps >= 2 ? 1.0 / static_cast<double>(i.steps - 1) : (fine ? 0.001 : 0.01);
  const bool up = k == ui::key::kUp || k == ui::key::kRight;
  const double to = std::clamp(target_->position(b) + (up ? step : -step), 0.0, 1.0);
  target_->setOnce(b, to, "Panel Key");
  return true;
}

std::vector<int32_t> GroupPanelFace::focusOrder() const {
  struct Stop {
    int32_t i;
    Rect r;
  };
  std::vector<Stop> stops;
  std::vector<int8_t>& memo = freshMemo();
  for (size_t k = 0; k < elements_.size(); ++k)
    if (elements_[k]->interactive() && shownNow(k, memo)) stops.push_back({static_cast<int32_t>(k), elements_[k]->rect()});
  // Rows: by top; an element whose top is above the middle of the row's first element joins that row; each row by x.
  std::stable_sort(stops.begin(), stops.end(), [](const Stop& a, const Stop& b) { return a.r.y0 < b.r.y0; });
  std::vector<int32_t> out;
  out.reserve(stops.size());
  for (size_t a = 0; a < stops.size();) {
    const float mid = (stops[a].r.y0 + stops[a].r.y1) * 0.5f;
    size_t b = a + 1;
    while (b < stops.size() && stops[b].r.y0 < mid) ++b;
    std::stable_sort(stops.begin() + static_cast<ptrdiff_t>(a), stops.begin() + static_cast<ptrdiff_t>(b),
                     [](const Stop& x, const Stop& y) { return x.r.x0 < y.r.x0; });
    for (size_t k = a; k < b; ++k) out.push_back(stops[k].i);
    a = b;
  }
  return out;
}

bool GroupPanelFace::focusControl(bool backwards, bool wrap) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  (void)sync();
  focusWrap_ = wrap;
  const std::vector<int32_t> order = focusOrder();
  const int32_t n = static_cast<int32_t>(order.size());
  int32_t at = -1;
  if (keyFocusShown_)
    for (int32_t k = 0; k < n; ++k)
      if (order[static_cast<size_t>(k)] == focus_) at = k;
  for (int32_t step = 1; step <= n; ++step) {
    int32_t k = at < 0 ? (backwards ? n - step : step - 1) : (backwards ? at - step : at + step);
    if (k < 0 || k >= n) {
      if (!wrap || at < 0) break;
      k = (k + n) % n;
    }
    const int32_t i = order[static_cast<size_t>(k)];
    Element& el = *elements_[static_cast<size_t>(i)];
    if (focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size()) elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
    focus_ = -1;
    if (!el.enterFocus(backwards, *target_)) continue;
    focus_ = i;
    keyFocusShown_ = true;
    subControl_ = 0;
    el.keyFocus(*target_);
    wakeFocused();
    return true;
  }
  // past the last (first) without wrapping, or nothing to focus: the keys leave the panel
  if (focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size()) elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
  focus_ = -1;
  keyFocusShown_ = false;
  return false;
}

// SW.U4: Enter / Space on the keyboard-focused element that has no use for them: the press-and-release a pointer gives
// at its anchor (or the point nearest its middle where it takes presses), through the face's own pointer path.
bool GroupPanelFace::pressFocused() {
  if (focus_ < 0 || static_cast<size_t>(focus_) >= elements_.size()) return false;
  const int32_t i = focus_;
  const Element& el = *elements_[static_cast<size_t>(i)];
  const Rect r = el.rect();
  std::optional<Vec2> at;
  if (const std::optional<ControlAnchor> a = el.anchor(); a && el.hit(a->at) && elementAt({r.x0 + a->at.x, r.y0 + a->at.y}) == i)
    at = Vec2{r.x0 + a->at.x, r.y0 + a->at.y};
  for (int k = 0; k < 82 && !at; ++k) {  // the centre first, then a 9 x 9 grid
    const int gx = k == 0 ? 4 : (k - 1) % 9, gy = k == 0 ? 4 : (k - 1) / 9;
    const Vec2 l{(r.x1 - r.x0) * (static_cast<float>(gx) + 0.5f) / 9.0f, (r.y1 - r.y0) * (static_cast<float>(gy) + 0.5f) / 9.0f};
    if (el.hit(l) && elementAt({r.x0 + l.x, r.y0 + l.y}) == i) at = Vec2{r.x0 + l.x, r.y0 + l.y};
  }
  if (!at) return false;
  FacePointer p;
  p.kind = FacePointer::Kind::Down;
  p.local = *at;
  p.device = lastXf_.map(*at);
  p.pxPerUnit = lastXf_.scale;
  p.button = ui::PointerButton::Left;
  p.valueGestures = true;
  if (host_ != nullptr)
    if (ui::Widget* w = host_->hostWidget(); w != nullptr) {
      const ui::IRect hr = w->rect();
      p.room = {static_cast<float>(hr.x), static_cast<float>(hr.y), static_cast<float>(hr.right()), static_cast<float>(hr.bottom())};
    }
  (void)onPointer(p);
  p.kind = FacePointer::Kind::Up;
  (void)onPointer(p);
  if (focus_ != i && focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size()) elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
  focus_ = i;  // (the press keeps the keyboard focus where it was)
  keyFocusShown_ = true;
  return true;
}
bool GroupPanelFace::onText(const ui::TextEvent& e) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  const bool used =
      focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size() && elements_[static_cast<size_t>(focus_)]->onText(e, *target_);
  if (used) wakeFocused();
  return used;
}
bool GroupPanelFace::wantsText() const noexcept {
  return focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size() && elements_[static_cast<size_t>(focus_)]->wantsText();
}
bool GroupPanelFace::focusText(uint32_t element) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  for (size_t i = 0; i < elements_.size(); ++i) {
    if ((element != 0 && elements_[i]->desc().id != element) || !elements_[i]->focusText(*target_)) continue;
    if (focus_ >= 0 && static_cast<size_t>(focus_) != i && static_cast<size_t>(focus_) < elements_.size())
      elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
    focus_ = static_cast<int32_t>(i);
    wakeFocused();
    return true;
  }
  return false;
}
void GroupPanelFace::focusLost() {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  if (focus_ >= 0 && static_cast<size_t>(focus_) < elements_.size()) elements_[static_cast<size_t>(focus_)]->focusLost(*target_);
  focus_ = -1;
  keyFocusShown_ = false;
}

ui::Cursor GroupPanelFace::cursor(int32_t part) const noexcept {
  if (ringOver_) return kDepthCursor;  // MD.5
  if (capture_ >= 0) part = capture_;
  if (part >= 0 && static_cast<size_t>(part) < elements_.size()) return elements_[static_cast<size_t>(part)]->cursor();
  return ui::Cursor::Inherit;
}

void GroupPanelFace::describe(int32_t part, std::string& title, std::string& body) const {
  if (part >= 0 && static_cast<size_t>(part) < elements_.size()) {
    elements_[static_cast<size_t>(part)]->describe(*target_, title, body);
    // MD.4: the lit rings' cables first (the control under the pointer, or its ring).
    for (const Ring& g : rings_)
      if (g.element == part && g.b == ringHot_) {
        if (const std::string help = depthArcsHelp(target_->depthArcs(g.b), *target_); !help.empty()) body = help + body;
        break;
      }
    return;
  }
  title = "Group panel";
  body = "The group's panel: its elements edit the controls and settings inside the group. Drag the panel's frame to move "
         "the group; its menu's Open Group opens the group's circuit.";
}

bool GroupPanelFace::setHoveredPart(int32_t part) noexcept {
  if (part == hovered_) return false;
  hovered_ = part;
  return true;
}

// ---- DT.3: horizontal stretch ---------------------------------------------------------------------------------------

std::optional<Face::StretchRange> GroupPanelFace::stretchX() const {
  if (!panel_ || elements_.size() != panel_->elements.size() || panel_ != whole_) return std::nullopt;  // (VS.45: not with columns left out)
  float slack = -1.0f;  // how far the panel can narrow: the least any stretching element can give
  for (const std::unique_ptr<Element>& e : elements_)
    if (const float mw = e->stretchMinWidth(); mw > 0.0f) slack = slack < 0.0f ? std::max(0.0f, e->desc().w - mw) : std::min(slack, std::max(0.0f, e->desc().w - mw));
  if (slack < 0.0f) return std::nullopt;
  const float w = panel_->width;
  return StretchRange{std::max(1.0f, w - slack), std::max(w, kMaxStretchWidth)};
}

bool GroupPanelFace::stretchTo(float width) {
  invalidateRecordings();  // SW.P7: what an element shows may change with any input
  (void)sync();
  const std::optional<StretchRange> r = stretchX();
  if (!r || !owner_.valid() || !std::isfinite(width)) return false;
  const float to = std::round(std::clamp(width, r->min, r->max));
  const float d = to - panel_->width;
  if (d == 0.0f) return false;
  // The rule: every stretching element widens by the change, and so does one spanning the whole panel (a plate behind
  // the rest); an element whose left edge is at or right of a stretching element's right edge moves right by it (a
  // button row beside a slider keeps its place at the slider's end); the panel holds them all.
  // (BR21.B: of the group's own panel: the strip, last in the face's, is laid out again from the new width)
  auto p = std::make_shared<doc::Panel>(doc::withoutStrip(*panel_));
  const size_t n = std::min(p->elements.size(), elements_.size());
  std::vector<float> ends;
  for (size_t i = 0; i < n; ++i)
    if (elements_[i]->stretchMinWidth() > 0.0f) ends.push_back(p->elements[i].x + p->elements[i].w);
  for (size_t i = 0; i < n; ++i) {
    doc::PanelElement& e = p->elements[i];
    if (elements_[i]->stretchMinWidth() > 0.0f) {
      e.w = std::max(elements_[i]->stretchMinWidth(), e.w + d);
      continue;
    }
    if (e.x <= 0.5f && e.x + e.w >= panel_->width - 0.5f) {
      e.w = std::max(1.0f, e.w + d);
      continue;
    }
    for (const float end : ends)
      if (e.x >= end - 0.5f) {
        e.x = std::max(0.0f, e.x + d);
        break;
      }
  }
  p->width = to;
  for (const doc::PanelElement& e : p->elements) p->width = std::max(p->width, e.x + e.w);
  const doc::DeviceId g = owner_;
  doc::PanelPtr next = std::move(p);
  return target_->run([g, next](const doc::Project& pr, doc::IdSource&) { return doc::ops::setGroupPanel(pr, g, next); });
}

// ---- sources --------------------------------------------------------------------------------------------------------

GroupPanelFace::Source docPanelSource(ViewContext& ctx, doc::DeviceId group, bool strip, float bar, bool presets) {
  // The group's device, found once per snapshot (a paint reads the source; findDevice walks the project).
  struct Memo {
    doc::Snapshot seen;
    doc::PanelPtr panel;
    doc::PanelPtr source;  // BR21.B: the group's panel the strip panel was made from, and its Mix block: while both
    doc::DeviceId mix;     // stay, the face keeps the same panel (its elements — a drag in progress — live on)
    bool offer = false;    // BR22.B: the Mix bar without a Mix block (doc::offersGroupMix)
    doc::StripPreset preset = doc::StripPreset::None;  // PS.1
    doc::PanelPtr bar;     // BR22.B: the empty panel the strip stands on alone
  };
  auto memo = std::make_shared<Memo>();
  if (bar > 0.0f) {
    auto p = std::make_shared<doc::Panel>();
    p->width = bar;
    p->height = 0.0f;
    memo->bar = std::move(p);
  }
  return [&ctx, group, memo, strip, presets]() -> doc::PanelPtr {
    const doc::Snapshot& s = ctx.doc();
    if (s != memo->seen) {
      memo->seen = s;
      const doc::GroupMixIndex* index = ctx.groupMixes();
      const doc::GroupMixIndex::At loc = index != nullptr ? index->find(group) : doc::GroupMixIndex::At{};
      const doc::Device* d = loc.device;
      const doc::PanelPtr own = d == nullptr ? nullptr : memo->bar ? memo->bar : d->hasPanel() ? d->panel : nullptr;
      if (own && strip && loc.track != nullptr && !doc::roundFace(*own, &loc.track->devices)) {  // BR21.B: the strip under every group's face
        const doc::Device* m = index->mixBlock(group);
        const doc::DeviceId mix = m != nullptr ? m->id : doc::DeviceId{};
        const bool offer = m == nullptr && index->offers(*d);
        const doc::StripPreset preset = presets ? doc::stripPresetOf(*d) : doc::StripPreset::None;
        // BR22.B: the drag that makes the Mix block keeps its bar until it ends (the bar then binds the block).
        if (memo->panel && memo->source == own && memo->offer && mix.valid() && ctx.store().inGesture()) {
          memo->seen = nullptr;
          return memo->panel;
        }
        if (!memo->panel || memo->source != own || memo->mix != mix || memo->offer != offer || memo->preset != preset) {
          memo->panel = std::make_shared<const doc::Panel>(doc::withStrip(*own, group, mix, offer, preset));
          memo->preset = preset;
          memo->source = own;
          memo->mix = mix;
          memo->offer = offer;
        }
      } else {
        memo->panel = own;
        memo->source = nullptr;
      }
    }
    return memo->panel;
  };
}

doc::Panel valueKnobPanel(doc::DeviceId block, float w, float h) {
  doc::Panel p;
  p.width = w;
  p.height = h;
  doc::PanelElement k;
  k.id = 1;
  k.kind = "knob";
  k.x = 0.0f, k.y = 0.0f, k.w = w, k.h = h;
  k.bindings = {doc::controlBinding(block, std::string(doc::kValueParam))};
  p.elements.push_back(std::move(k));
  return p;
}

doc::Panel inspectorPanel(doc::DeviceId group, float width) {
  doc::Panel p;
  constexpr float kRow = 24.0f, kPad = 8.0f;
  const float w = std::max(80.0f, width);
  float y = kPad;
  uint32_t id = 1;
  auto add = [&](std::string kind, float x, float ew, float h, std::vector<doc::Binding> b) -> doc::PanelElement& {
    doc::PanelElement e;
    e.id = id++;
    e.kind = std::move(kind);
    e.x = x, e.y = y, e.w = ew, e.h = h;
    e.bindings = std::move(b);
    p.elements.push_back(std::move(e));
    return p.elements.back();
  };
  auto title = [&](const char* text) {
    doc::PanelElement& t = add("label", kPad, w - 2.0f * kPad, 12.0f, {});
    t.setField(doc::styleText("text", text));
    t.setField(doc::styleText("align", "left"));
    t.setField(doc::styleNumber("size", 7.5));
    y += 16.0f;
  };
  title("POLYPHONY");
  for (const doc::SettingSpec& s : doc::groupSettings()) {
    doc::PanelElement& l = add("label", kPad, w * 0.42f - kPad, 18.0f, {});
    l.setField(doc::styleText("text", std::string(s.label)));
    l.setField(doc::styleText("align", "left"));
    l.setField(doc::styleNumber("size", 8.0));
    const std::string kind = s.isSwitch() ? "toggle" : !s.choices.empty() ? "menu" : "number";
    doc::PanelElement& c = add(kind, w * 0.42f, w * 0.58f - kPad, 18.0f, {doc::settingBinding(group, std::string(s.name))});
    c.setField(doc::styleText("label", "-"));
    y += kRow;
  }
  y += 4.0f;
  // TX.group-oversample: the group's oversampling, the menu's items with their latency (compensated by PDC).
  title("OVERSAMPLE");
  doc::PanelElement& os = add("menu", kPad, w - 2.0f * kPad, 18.0f,
                              {doc::settingBinding(group, std::string(doc::groupOversampleSetting().name))});
  os.setField(doc::styleText("label", "-"));
  y += kRow;
  p.width = w;
  p.height = y + kPad - (kRow - 18.0f);
  return p;
}

// ---- PanelHost ------------------------------------------------------------------------------------------------------

PanelHost::PanelHost(std::string name, std::unique_ptr<Face> face) : Widget(std::move(name)), face_(std::move(face)) {
  setFocusable(true);
  face_->attach(this);
  if (const GroupPanelFace* g = panelFace()) laid_ = g->layoutCount();
}

PanelHost::~PanelHost() {
  endWheel();
  face_->attach(nullptr);
}

void PanelHost::endWheel() {
  if (wheelTimer_ == 0) return;
  cancelTimer(wheelTimer_);
  wheelTimer_ = 0;
  face_->endWheel();
  markDirty();
}

ui::IRect PanelHost::shownNow() {
  const ui::IRect on = tree() != nullptr ? tree()->shownPart(*this, rect()) : ui::IRect{};
  sayShown(!on.empty());
  return on;
}

void PanelHost::sayShown(bool on) {
  const int8_t v = on ? 1 : 0;
  if (std::exchange(shown_, v) != v) face_->setShown(on);
}

void PanelHost::wake() {
  if (!onScreen()) return;  // AQ.9: it is painted when it is shown again, and polled from there
  markDirty();
  (void)face_->frameTick();   // DT.1 (the dirty mark above repaints it anyway)
  (void)face_->pollGhosts();  // bug-mod-ghost (likewise)
  if (voiceTimer_ == 0 && (face_->voices() != nullptr || face_->ticking() || face_->ghostsLive()))
    voiceTimer_ = requestReadoutTimer();
}

void PanelHost::wakeVoices() {  // OP.2
  if (voiceTimer_ != 0 || !onScreen()) return;
  if (face_->voices() != nullptr || face_->ticking() || face_->ghostsLive()) voiceTimer_ = requestReadoutTimer();
}

void PanelHost::wakePoll() noexcept {
  wakeVoices();
  if (shown_ == 1) requestFrame();
}

void PanelHost::transportChanged() {
  if (!onScreen()) return;
  if (face_->frameTick()) damageMoved();
  ghostTick();
  if (voiceTimer_ == 0 && (face_->ticking() || face_->ghostsLive())) voiceTimer_ = requestReadoutTimer();
}

// bug-mod-ghost: a ghost that moved repaints only the controls whose ghost moved (a group panel: notifyChanged's live
// keys hold the ghost positions); another face its whole rect.
void PanelHost::ghostTick() {
  if (!face_->pollGhosts()) return;
  if (panelFace() != nullptr) notifyModulated();
  else markDirty();
}

void PanelHost::onTimer(uint32_t id) {
  if (id == wheelTimer_) {
    wheelTimer_ = 0;
    face_->endWheel();
    markDirty();
    return;
  }
  if (id == updateTimer_ && id != 0) {  // BR.U
    updateTimer_ = 0;
    pumpFace();
    return;
  }
  if (id != voiceTimer_) return;
  voiceTimer_ = 0;
  const ui::IRect on = shownNow();
  if (on.empty()) return;  // AQ.9: (its own flag only, before: the Device view behind the clip view polled and repainted on)
  VoiceTapReader* v = face_->voices();
  bool moved = face_->frameTick();  // DT.1: a tempo slider while the transport plays
  ghostTick();                     // bug-mod-ghost
  const ui::FaceTransform tr = transform();
  const Vec2 a = tr.unmap({static_cast<float>(on.x), static_cast<float>(on.y)});
  const Vec2 z = tr.unmap({static_cast<float>(on.right()), static_cast<float>(on.bottom())});
  face_->tellShown({a.x, a.y, z.x, z.y});  // CP.13a
  if (v != nullptr) {
    face_->setShownPart({a.x, a.y, z.x, z.y});
    moved = face_->pollVoices() || moved;
  }
  if (moved) damageMoved();
  if (voiceTimer_ == 0 &&  // (the poll may have asked for the next one: wakePoll)
      ((v != nullptr && (v->live() || face_->animating())) || face_->ticking() || face_->ghostsLive()))
    voiceTimer_ = requestReadoutTimer();
}

ui::FaceTransform PanelHost::transform() const noexcept {
  const ui::IRect r = rect();
  const Vec2 ws = face_->worldSize();
  const float s = std::max(1e-3f, std::min(static_cast<float>(r.w) / ws.x, static_cast<float>(r.h) / ws.y));
  return {{std::round(static_cast<float>(r.x) + (static_cast<float>(r.w) - ws.x * s) * 0.5f), std::round(static_cast<float>(r.y))}, s};
}

GroupPanelFace* PanelHost::panelFace() const noexcept { return dynamic_cast<GroupPanelFace*>(face_.get()); }

namespace {
bool shownInTree(const ui::Widget& w) noexcept {
  if (w.tree() == nullptr) return false;
  for (const ui::Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return true;
}
}  // namespace

bool PanelHost::inView() const noexcept { return !rect().empty() && shownInTree(*this); }

void PanelHost::visitControls(const ControlFn& fn) const {
  const GroupPanelFace* g = panelFace();
  const ui::IRect hr = rect();
  if (g == nullptr || !inView()) return;
  const ui::FaceTransform t = transform();
  g->visitControls([&](const doc::Binding& b, const Rect& r) {
    const Vec2 a = t.map({r.x0, r.y0}), z = t.map({r.x1, r.y1});
    const ui::IRect cr{static_cast<int32_t>(std::floor(a.x)), static_cast<int32_t>(std::floor(a.y)),
                       static_cast<int32_t>(std::ceil(z.x) - std::floor(a.x)), static_cast<int32_t>(std::ceil(z.y) - std::floor(a.y))};
    const ui::IRect clipped = ui::intersect(cr, hr);
    if (!clipped.empty()) fn(b, clipped);
  });
}

const doc::Binding* PanelHost::controlAt(Vec2 p) const {
  const GroupPanelFace* g = panelFace();
  if (g == nullptr || !rect().contains(p)) return nullptr;
  return g->controlAt(transform().unmap(p));
}

std::optional<ui::IRect> PanelHost::controlRect(const doc::Binding& b) const {
  std::optional<ui::IRect> out;
  visitControls([&](const doc::Binding& x, const ui::IRect& r) {
    if (!out && x == b) out = r;
  });
  return out;
}

std::optional<Vec2> PanelHost::controlPoint(const doc::Binding& b) const {
  const GroupPanelFace* g = panelFace();
  if (g == nullptr || rect().empty() || !shownInTree(*this)) return std::nullopt;
  const std::optional<ControlAnchor> a = g->bindingAnchor(b, true);
  if (!a) return std::nullopt;
  return transform().map({a->at.x, a->at.y - 0.5f * a->radius});
}

void PanelHost::notifyChanged(bool elsewhere) {
  damageChanged(elsewhere ? GroupPanelFace::Change::Elsewhere : GroupPanelFace::Change::Any);
}

void PanelHost::notifyModulated() { damageChanged(GroupPanelFace::Change::Live); }

void PanelHost::damageChanged(GroupPanelFace::Change what) {
  if (GroupPanelFace* g = panelFace(); g != nullptr && tree() != nullptr) {
    const bool rebuilt = g->sync();  // (hidden too: the layout asks the face its size)
    sayControls();
    if (!onScreen()) return;         // AQ.9: all of it is painted when it is shown
    // GU.13: only the elements whose shown values changed are repainted (the rest of the panel is not damaged).
    movedRects_.clear();
    if (!rebuilt && g->changedRects(movedRects_, what) && !g->popupRect()) {
      damageFaceRects(movedRects_);
      return;
    }
  }
  markDirty();
}

void PanelHost::damageFaceRects(const std::vector<Rect>& rs) {
  const ui::FaceTransform t = transform();
  for (const Rect& r : rs) {
    const Vec2 a = t.map({r.x0, r.y0}), z = t.map({r.x1, r.y1});
    const ui::IRect d = ui::intersect(ui::IRect{static_cast<int32_t>(std::floor(a.x)), static_cast<int32_t>(std::floor(a.y)),
                                                static_cast<int32_t>(std::ceil(z.x) - std::floor(a.x)),
                                                static_cast<int32_t>(std::ceil(z.y) - std::floor(a.y))},
                                      rect());
    if (!d.empty()) tree()->damagePart(*this, d);  // AQ.9: (where it is on screen: not what now lies in a hidden view's place)
  }
}

// PX.4: a poll or the face's clock moved the face: only what moved is repainted (a panel's elements that moved: an
// analyser's plot, not the panel around it); a face that cannot tell, its whole rect.
void PanelHost::damageMoved() {
  movedRects_.clear();
  if (tree() != nullptr && face_->movedRects(movedRects_)) damageFaceRects(movedRects_);
  else markDirty();
}

void PanelHost::paint(ui::PaintContext& ctx) {
  const bool came = shown_ != 1;
  sayShown(true);
  // CP.13a: opened while the song plays (nothing tells it so): its displays look whether it does, and with that ask for the polls below.
  if (came) (void)face_->frameTick();
  if (ctx.res.theme == nullptr) return;
  const ui::FaceTransform tr = transform();
  FaceEnv env;
  env.theme = ctx.res.theme;
  env.uiScale = ctx.scale.factor;
  env.hovered = hover_ != Face::kNone;
  env.frame = ctx.frame;  // SW.P7: a panel's recordings, made once per frame
  ui::FacePainter p(ctx.dl, tr);
  p.setText(ctx.res.text);
  p.setImages(ctx.res.images);
  face_->paintGhosts(p, env);  // bug-mod-ghost: under the live layer (a group panel's are inside its paintLive)
  face_->paintLive(p, env);
  face_->paintPopup(p, env);   // GU.13: an element's floating popup (the dial's range and curve), over the panel
  if (face_->needsPrepare(tr.scale)) requestFrame();
  // GU.13: voices (an engine face's dots, a phase orbit): polled while live (as the old device panel's faces were).
  if (voiceTimer_ == 0)
    if (VoiceTapReader* v = face_->voices();
        (v != nullptr && (v->live() || face_->animating())) || face_->ticking() || face_->ghostsLive())
      voiceTimer_ = requestReadoutTimer();
}

void PanelHost::onFrame(double /*now*/) {
  const float s = transform().scale;
  if (face_->needsPrepare(s) && face_->prepare(s)) {
    movedRects_.clear();
    if (tree() != nullptr && face_->preparedRects(movedRects_)) damageFaceRects(movedRects_);  // AQ.6
    else markDirty();
  }
  pumpFace();
}

// BR.U: the face's own clock (Face::update: an analyser moving at the display's rate between the readout polls): what
// is due runs, a change repaints, and the next wake is a frame (due now) or one timer. A face with nothing pending
// (nextWake +inf) costs a call.
void PanelHost::pumpFace() {
  if (tree() == nullptr || !visible()) return;
  const double now = tree()->now();
  if (face_->update(now)) damageMoved();
  const double due = face_->nextWake();
  if (updateTimer_ != 0) {
    cancelTimer(updateTimer_);
    updateTimer_ = 0;
  }
  if (due <= now) requestFrame();
  else if (due < std::numeric_limits<double>::infinity()) updateTimer_ = requestTimer(due - now);
}

void PanelHost::faceNeedsUpdate(Face& /*f*/) noexcept {
  markDirty();
  wakePoll();  // (an analysis feed got sound: AQ.9: polled from now on — a frame alone only ran update())
}

FacePointer PanelHost::pointerOf(const ui::PointerEvent& e) const {
  const ui::FaceTransform tr = transform();
  FacePointer f;
  f.local = tr.unmap(e.pos);
  f.device = e.pos;
  f.pxPerUnit = tr.scale;
  f.uiScale = tree() != nullptr ? tree()->scale() : 1.0f;
  f.mods = e.mods;
  f.clicks = std::max<uint8_t>(1, e.clickCount);
  f.wheel = e.wheel;
  f.button = e.button;
  f.valueGestures = true;  // GU.13
  f.room = rect().toRect();  // BR.ui: a floating panel opens inside the host (none fits: over the face)
  switch (e.type) {
    case ui::PointerType::Down: f.kind = FacePointer::Kind::Down; break;
    case ui::PointerType::Up: f.kind = FacePointer::Kind::Up; break;
    case ui::PointerType::Wheel: f.kind = FacePointer::Kind::Wheel; break;
    case ui::PointerType::Leave: f.kind = FacePointer::Kind::Leave; break;
    case ui::PointerType::Move: f.kind = FacePointer::Kind::Move; break;
  }
  return f;
}

bool PanelHost::onPointer(const ui::PointerEvent& e) {
  const FacePointer f = pointerOf(e);
  if (e.type == ui::PointerType::Move && !captured_) {
    const int32_t part = face_->hitTest(f.local, f.pxPerUnit);
    const bool hov = face_->setHoveredPart(part) || part != hover_;
    const bool moved = part != hover_;
    hover_ = part;
    if (moved && onHoverPart) onHoverPart();
    if (face_->onPointer(f) || hov) markDirty();
    return part != Face::kNone;
  }
  if (e.type == ui::PointerType::Leave) {
    endWheel();  // (ui::ValueControl: a run ends when the pointer leaves)
    if (face_->setHoveredPart(Face::kNone)) markDirty();
    const bool moved = hover_ != Face::kNone;
    hover_ = Face::kNone;
    if (moved && onHoverPart) onHoverPart();
    return false;
  }
  if (e.type == ui::PointerType::Down) {
    endWheel();
    if (tree() != nullptr) tree()->setFocus(this);
  }
  if (e.type == ui::PointerType::Wheel && tree() != nullptr && tree()->wheelRun() != this) tree()->finishWheelRun();  // SW-A-03
  const bool used = face_->onPointer(f);
  if (e.type == ui::PointerType::Wheel && used) {  // GU.13: the run's end, re-armed by every notch
    if (wheelTimer_ != 0) cancelTimer(wheelTimer_);
    wheelTimer_ = requestTimer(kWheelRunSeconds);
    if (tree() != nullptr) tree()->setWheelRun(this);  // SW-A-03: the next press or key ends it first
  }
  if (e.type == ui::PointerType::Down) captured_ = used && face_->dragging();
  if (e.type == ui::PointerType::Up) captured_ = false;
  if (used) markDirty();
  if (used) sayControls();
  setAcceptsTextInput(face_->wantsText());
  return used;
}

void PanelHost::sayControls() {
  const GroupPanelFace* g = panelFace();
  if (g == nullptr || g->layoutCount() == laid_) return;
  laid_ = g->layoutCount();
  if (onControls) onControls();
}

bool PanelHost::onKey(const ui::KeyEvent& e) {
  const bool used = face_->onKey(e);
  if (used) markDirty();
  if (used) sayControls();
  setAcceptsTextInput(face_->wantsText());
  return used;
}

bool PanelHost::onText(const ui::TextEvent& e) {
  const bool used = face_->onText(e);
  if (used) markDirty();
  return used;
}

void PanelHost::onCaptureLost() {
  if (captured_) face_->cancelDrag();
  captured_ = false;
  markDirty();
}

void PanelHost::onFocusChanged(bool focused) {
  // SW.U4: Tab (Shift+Tab) into the panel: its first (last) control takes the keyboard focus; Tab past its last control
  // goes on to the next widget (the face does not wrap here).
  if (focused && tree() != nullptr && tree()->focusVisible()) {
    if (face_->focusControl((tree()->mods() & ui::mod::kShift) != 0, false)) markDirty();
    return;
  }
  if (!focused) {
    face_->focusLost();
    setAcceptsTextInput(false);
    markDirty();
  }
}

void PanelHost::onHoverChanged(bool hovered) {
  if (hovered || hover_ == Face::kNone || captured_) return;
  (void)face_->setHoveredPart(Face::kNone);  // the pointer went to another widget: nothing of the panel is hovered
  hover_ = Face::kNone;
  markDirty();
  if (onHoverPart) onHoverPart();
}

ui::Cursor PanelHost::cursorAt(Vec2 pos) const {
  const ui::FaceTransform tr = transform();
  return face_->cursor(captured_ ? face_->hoveredPart() : face_->hitTest(tr.unmap(pos), tr.scale));
}

ui::InfoText PanelHost::info() const {
  face_->describe(hover_, title_, body_);
  return {title_, body_};
}

}  // namespace pq::views::panel
