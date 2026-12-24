// GL.2 (docs/plans/BR13.md "GL.2", ticket 2026-12-13_18-31-25: "the groove options … also in the circuit, to the left of
// the track like how the MOS circle works for tuning … a clear clockwise movement as it plays … offset the scale by
// generator steps"): a MIDI or audio band's GROOVE BLOCK, hitched outside its band's left edge LEFT of the tuning block
// (the tuning block stays next to the band: its notes cable runs into the band; the groove block is a view only, no
// sockets), drawn as a face (TreeFace, tree_face.h: the tuning block's hosting).
//
//   closed   a narrow vertical plate like the tuning block's: the track's colour on its cap, G-R-O-O-V-E down it, under
//            them the edited layer's step count when the track has a section ("8"), a dash when it has none.
//   opened   (doc::PatchNudge::grooveOpen: a double-click, its menu) it grows LEFTWARD in place (its right edge stays) to
//            a panel: a header (GROOVE, the Bar | Beat layer switch), the GrooveCircle (common/groove_circle.h: the
//            section as a rhythm circle, the hand sweeping clockwise as the song plays, a ring drag through the MOS's
//            modes) and under it the shared groove controls in their Panel style (common/groove_controls.h, GC.1):
//            the MOS families as tiles (Even, 1L 7s, … one click each), the mode slider (a notch per mode), then
//            Steps (the divisions stepper [−] ÷ n [+]), Hardness, Swing, Amount and Reset Nodes — editing the SAME
//            document groove as the arrangement's groove strip and the
//            piano roll's Groove lane (common/track_groove.h: the groove the track uses, through doc::ops::
//            setGrooveLayer), on the same edited layer (GL.4: ViewContext::grooveLayer, one per track). A track
//            without a section offers "Create groove", over the loop while it is on, else
//            over the whole song.
//
// UI thread only.

#include <algorithm>
#include <cmath>
#include <string>

#include "../common/groove_chip.h"
#include "../common/groove_circle.h"
#include "../common/groove_controls.h"
#include "../common/paint.h"
#include "../common/track_groove.h"
#include "internal.h"
#include "pq/ui/controls.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/document/region_groove.h"
#include "tree_face.h"
#include "pq/document/edit_notes.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Vec2;

namespace {

class GroovePanel final : public ui::Widget {
public:
  static constexpr float kHeaderH = metrics::kGrooveHeaderH;
  static constexpr float kLabelW = 96.0f;  // the GROOVE label's room at the header's left

  GroovePanel(ViewContext& ctx, doc::TrackId track) : Widget("groove-panel"), ctx_(ctx), track_(track), edit_(ctx, track) {
    setLayout(ui::LayoutKind::Column);
    auto& header = add<ui::Widget>("header");
    header.setLayout(ui::LayoutKind::Row);
    header.setHeight(ui::Length::fixed(kHeaderH));
    header.setPadding({static_cast<int16_t>(kLabelW), 4, 8, 4});
    header.setGap(2);
    header.setAlign(ui::Align::End, ui::Align::Center);
    bar_ = &header.add<ui::Toggle>("layer-bar", "Bar", ui::ToggleStyle::Accent, false);
    bar_->setSize(ui::Length::fixed(34), ui::Length::fixed(18));
    bar_->setFocusable(false);
    bar_->setInfo("Bar Layer", "Edit the groove's bar layer: one pattern over 1, 2 or 4 bars (the outer ring), e.g. a 3L 5s "
                               "timeline across the bar. It shapes the bar on top of the beat layer.");
    bar_->onToggle = [this](bool) { setLayer(doc::GrooveLayer::Bar); };
    beat_ = &header.add<ui::Toggle>("layer-beat", "Beat", ui::ToggleStyle::Accent, true);
    beat_->setSize(ui::Length::fixed(34), ui::Length::fixed(18));
    beat_->setFocusable(false);
    beat_->setInfo("Beat Layer", "Edit the groove's beat layer: one pattern inside every beat (swing, microtiming; the inner "
                                 "ring when both layers are on). It acts first, on the written time.");
    beat_->onToggle = [this](bool) { setLayer(doc::GrooveLayer::Beat); };
    // GL.5: which groove the track plays (its chip: Inherit / a named groove / Off …), how many tracks use it, and the
    // groove's own on / off (the Master's switch when it is the Master).
    auto& grow = add<ui::Widget>("groove-row");
    grow.setLayout(ui::LayoutKind::Row);
    grow.setHeight(ui::Length::fixed(kGrooveRowH));
    grow.setPadding({8, 2, 8, 2});
    grow.setGap(4);
    grow.setAlign(ui::Align::Start, ui::Align::Center);
    chip_ = &grow.add<groove::GrooveChip>("groove-chip", ctx_);
    chip_->setTrack(track_);
    chip_->setWidth(ui::Length::flex(1));
    chip_->setHeight(ui::Length::fixed(18));
    users_ = &grow.add<ui::Label>("users", "", ui::FontRoleId::Small, ui::TextTone::Secondary);
    users_->setWidth(ui::Length::fixed(54));
    users_->setInfo("Groove Users", "How many tracks play this groove (every track that inherits it, or picked it).");
    on_ = &grow.add<ui::Toggle>("groove-on", "On", ui::ToggleStyle::Accent, false);
    on_->setOffText("Off");
    on_->setSize(ui::Length::fixed(34), ui::Length::fixed(18));
    on_->setFocusable(false);
    on_->setInfo("Groove On", "Switches this groove on or off for every track that plays it. Off plays straight but keeps "
                              "its sections and settings (the Master groove starts off).");
    on_->onToggle = [this](bool on) {
      const doc::GrooveId id = edit_.grooveId();
      if (!id.valid()) return;
      (void)groove::storeEdit(ctx_, doc::ops::setGrooveEnabled(*ctx_.doc(), id, on), "Groove");
      refresh();
    };
    circle_ = &add<groove::GrooveCircle>("circle");
    circle_->setHeight(ui::Length::flex(1));
    circle_->playhead = [this]() -> std::optional<Ticks> {
      const PlayheadSnapshot p = ctx_.transport().shownPlayhead();
      followCycle(p.tick);
      return p.playing ? std::optional<Ticks>(p.tick) : std::nullopt;
    };
    circle_->stoppedAt = [this] {
      const Ticks t = ctx_.transport().shownPlayhead().tick;
      followCycle(t);
      return t;
    };
    circle_->onMode = [this](int32_t mode, groove::GrooveCircle::Gesture g) { onMode(mode, g); };
    auto& foot = add<ui::Widget>("foot");
    foot.setLayout(ui::LayoutKind::Column);
    foot.setHeight(ui::Length::fixed(kFootH));
    foot.setPadding({10, 6, 10, 10});
    create_ = &foot.add<ui::Button>("create", "Create Groove");
    create_->setHeight(ui::Length::fixed(20));
    create_->setFocusable(false);
    create_->onClick = [this] {
      if (edit_.create()) refresh();
    };
    controls_ = &foot.add<groove::Controls>(edit_, groove::Controls::Style::Panel);
    controls_->setHeight(ui::Length::fixed(groove::Controls::kPanelHeight));
    docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) { refresh(); });
    // GL.4: the edited layer is the track's, shared with the arrangement and the roll: a switch there shows here.
    viewSub_ = ctx_.observe([this](uint32_t bits) {
      if ((bits & view_change::kGrid) && ctx_.grooveLayerSerial() != layerSerial_) refresh();
      if (bits & view_change::kTransport) circle_->transportChanged();  // SW.P5: instead of a stopped poll
    });
    refresh();
  }

  groove::GrooveCircle& circle() const noexcept { return *circle_; }
  groove::Controls& controls() const noexcept { return *controls_; }
  groove::TrackGroove& edit() noexcept { return edit_; }
  void startClock() { circle_->start(); }

  void setLayer(doc::GrooveLayer l) {
    edit_.setLayer(l);
    refresh();
  }

  // Everything again from the document (and the edit's running gesture).
  void refresh() {
    layerSerial_ = ctx_.grooveLayerSerial();
    const doc::GrooveSection* sec = edit_.section();
    const doc::Snapshot& p = ctx_.doc();
    const Ticks at = sec != nullptr ? sec->range.start : 0;
    const TimeSignature sig = p ? p->timeline->sigMap.signatureAt(at) : TimeSignature{};
    const doc::Track* t = p ? doc::findTrackPtr(*p, track_) : nullptr;  // DQ.1b: its colour per snapshot, not per paint
    colour_ = t != nullptr ? std::optional<uint32_t>(t->colour.rgb) : std::nullopt;
    // GL.7: an automated groove shows the cycle that plays at the playhead (the compile's own sampling: region_groove.h
    // grooveLayersAt); the controls keep the section's own values (what an edit starts from).
    doc::GrooveLayers shown = edit_.shownLayers();
    snap_ = p;
    lanes_.clear();
    if (p && sec != nullptr && edit_.grooveId().valid()) lanes_ = doc::grooveLanes(*p, edit_.grooveId());
    if (!lanes_.empty() && !edit_.grooveGestureOpen()) {
      shownCycle_ = doc::automatedCycleStart(*sec, ctx_.transport().shownPlayhead().tick);
      shown = doc::grooveLayersAt(shown, lanes_, shownCycle_);
    }
    circle_->setGroove(shown, edit_.layer(), at, ticksPerBeat(sig), ticksPerBar(sig), sec != nullptr);
    bar_->setOn(edit_.layer() == doc::GrooveLayer::Bar);
    beat_->setOn(edit_.layer() == doc::GrooveLayer::Beat);
    // GL.5: the groove's name (the chip), its users, its switch.
    const doc::GrooveSlot* gs = edit_.groove();
    const size_t users = gs != nullptr && p ? doc::grooveUsers(*p, gs->id).size() : 0;
    const std::string u = gs != nullptr ? std::to_string(users) + (users == 1 ? " track" : " tracks") : std::string();
    if (u != users_->text()) users_->setText(u);
    if (on_->visible() != (gs != nullptr)) on_->setVisible(gs != nullptr);
    if (gs != nullptr) on_->setOn(gs->enabled);
    const bool none = sec == nullptr;
    create_->setVisible(none);
    controls_->setVisible(!none);
    if (none) {
      const TickRange r = edit_.createRange();
      const bool loop = p && p->loop.enabled && p->loop.end > p->loop.start;
      create_->setText(loop ? "Create Groove over the Loop" : "Create Groove over the Song");
      create_->setInfo("Create Groove", std::string("Gives this track a groove section ") +
                                            (loop ? "over the arrangement loop" : "over the whole song") +
                                            ", straight at first (" + std::to_string(r.end - r.start) + " ticks): then shape it here or "
                                            "in the arrangement's groove strip.");
    } else {
      controls_->refresh();
    }
    markDirty();
  }

  // GC.1: the foot under the circle (its padding included).
  static constexpr float kFootH = groove::Controls::kPanelHeight + 16.0f;

  // GC.1: a wheel over the mode slider or the divisions box steps them (elsewhere the canvas pans and zooms).
  bool wheelOver(ui::Vec2 pos) const {
    if (!controls_->visible()) return false;
    for (const char* n : {"mode", "divisions"})
      if (const ui::Widget* w = find(*controls_, n); w != nullptr && w->rect().contains(pos)) return true;
    return false;
  }

  void paint(ui::PaintContext& ctx) override {
    if (ctx.res.theme == nullptr) return;
    const ui::Theme& th = *ctx.res.theme;
    const ui::IRect r = rect();
    const float us = ctx.scale.factor;
    const auto hh = static_cast<int32_t>(std::lround(kHeaderH * us));
    ctx.dl.addRectFilled(r.toRect(), th.mosCircle.background);
    ctx.dl.addRectFilled(ui::IRect{r.x, r.y, r.w, hh}.toRect(), th.face.body);
    ctx.dl.addRectFilled(ui::IRect{r.x, r.y + hh - std::max(1, static_cast<int32_t>(us)), r.w, std::max(1, static_cast<int32_t>(us))}.toRect(),
                         th.face.frame);
    if (colour_) {
      const float s = std::round(3.0f * us);
      ctx.dl.addRectFilled({static_cast<float>(r.x) + std::round(6.0f * us), static_cast<float>(r.y) + std::round(8.0f * us),
                            static_cast<float>(r.x) + std::round(6.0f * us) + s, static_cast<float>(r.y + hh) - std::round(8.0f * us)},
                           ui::hex(*colour_));
    }
    if (ctx.res.uiFonts != nullptr && ctx.res.text != nullptr)
      (void)paint::text(ctx, ctx.res.uiFonts->bodyStrong,
                        {r.x + static_cast<int32_t>(std::lround(13.0f * us)), r.y, static_cast<int32_t>(std::lround((kLabelW - 13.0f) * us)), hh},
                        "G R O O V E", th.face.value, ui::TextAlign::Left);
  }

  void onFrame(double /*now*/) override { refresh(); }  // GL.7: the playhead entered another automated cycle

private:
  static const ui::Widget* find(const ui::Widget& w, std::string_view name) {
    if (w.name() == name) return &w;
    for (size_t i = 0; i < w.childCount(); ++i)
      if (const ui::Widget* f = find(w.child(i), name)) return f;
    return nullptr;
  }
  // GL.7: while the groove is automated, a playhead in another cycle than the one shown asks for a refresh next frame.
  void followCycle(Ticks t) {
    if (lanes_.empty()) return;
    const doc::GrooveSection* sec = edit_.section();
    if (sec != nullptr && doc::automatedCycleStart(*sec, t) != shownCycle_) requestFrame();
  }

  static constexpr float kGrooveRowH = 22.0f;  // GL.5: the chip row under the header

  // The circle's mode changes: a ring drag is a gesture (Live per step, then Commit / Cancel).
  void onMode(int32_t mode, groove::GrooveCircle::Gesture g) {
    using G = groove::GrooveCircle::Gesture;
    const doc::Groove next = doc::grooveSetRotation(edit_.shownLayer(), mode);
    if (g == G::Commit && !edit_.grooveGestureOpen()) {
      (void)edit_.setMode(mode);
    } else {
      if (!edit_.grooveGestureOpen()) edit_.grooveBegin("Groove Mode");
      if (g == G::Cancel) edit_.grooveEnd(false);
      else {
        edit_.groovePreview(g == G::Cancel ? edit_.grooveBase() : next);
        if (g == G::Commit) edit_.grooveEnd(true);
      }
    }
    refresh();
  }

  ViewContext& ctx_;
  doc::TrackId track_;
  std::optional<uint32_t> colour_;  // the track's (refresh)
  groove::TrackGroove edit_;
  ui::Toggle* bar_ = nullptr;
  ui::Toggle* beat_ = nullptr;
  groove::GrooveChip* chip_ = nullptr;  // GL.5
  ui::Label* users_ = nullptr;
  ui::Toggle* on_ = nullptr;
  groove::GrooveCircle* circle_ = nullptr;
  ui::Button* create_ = nullptr;
  groove::Controls* controls_ = nullptr;
  ViewContext::Subscription docSub_;
  ViewContext::Subscription viewSub_;
  uint64_t layerSerial_ = 0;
  doc::Snapshot snap_;                             // GL.7: keeps lanes_ alive
  std::vector<const doc::AutomationLane*> lanes_;  // the groove's lanes (empty: not automated)
  Ticks shownCycle_ = 0;                           // the cycle start whose values the circle shows
};

class GrooveFace final : public TreeFace {
public:
  GrooveFace(ViewContext& ctx, doc::TrackId track, bool open, Vec2 size) : TreeFace(ctx, track, open, size) {
    if (open_) groove_ = &emplacePanel<GroovePanel>(ctx, track);
  }
  GroovePanel* panel() const noexcept { return groove_; }

protected:
  bool frameWidget(const ui::Widget& w) const override {
    // The header's empty strip and the panel's spare room are the block's (a double-click there closes it).
    for (const std::string_view n : {"header", "foot"})
      if (w.name() == n) return true;
    return false;
  }
  void startClocks() override {
    if (groove_ != nullptr) groove_->startClock();
  }
  bool wheelToTree(Vec2 pos) const override { return groove_ != nullptr && groove_->wheelOver(pos); }
  void describeBlock(std::string& title, std::string& body) const override {
    title = "Groove";
    body = open_ ? "The track's groove as a rhythm circle: the bar layer outside, the beat layer inside, the hand sweeping "
                   "clockwise as the song plays. A drag round the ring, or the mode slider, steps through the MOS's modes; the tiles "
                   "pick the MOS family; the controls edit the same groove as the arrangement's groove strip. Double-click "
                   "the header to close it."
                 : "The track's groove (when its notes and audio play: the arrangement's groove lane). Double-click to open its "
                   "rhythm circle.";
  }
  // The closed plate: G-R-O-O-V-E down it, the edited layer's step count under them ("–": no section).
  void paintClosed(ui::FacePainter& p, const ui::Theme& th) override {
    const float ly = paintPlate(p, th, "GROOVE");
    const ui::PaintResources* res = hostResources();
    ui::FacePainter q = p.at(p.transform());
    q.setText(res != nullptr ? res->text : nullptr, 1);
    std::string label = "\xE2\x80\x93";
    if (const doc::Snapshot& pr = ctx_.doc())
      if (const doc::GrooveSlot* gs = doc::trackGroove(*pr, track_); gs != nullptr && !gs->sections.empty()) {  // GL.5
        const doc::GrooveLayers& lr = gs->sections.front().groove;
        const doc::GrooveLayer l = ctx_.grooveLayer(gs->id, &lr);  // GL.4: the groove's edited layer (else the one it has)
        const doc::Groove& e = doc::grooveLayer(lr, l);
        const doc::Groove& g = e.period >= 2 ? e : doc::grooveLayer(lr, l == doc::GrooveLayer::Bar ? doc::GrooveLayer::Beat : doc::GrooveLayer::Bar);
        label = std::to_string(g.divisions);
      }
    if (label.size() <= 3) q.text({size_.x * 0.5f, ly + 1.5f}, label, 5.5f, th.face.ink);
  }

private:
  GroovePanel* groove_ = nullptr;
};

}  // namespace

std::string grooveFacePath(const Node& n) { return std::string(kGrooveFacePrefix) + (n.expanded ? "open" : "closed"); }

std::unique_ptr<Face> makeGrooveFace(ProjectPatchView& view, const ProjectPatch& pp, const Node& n) {
  if (n.kind != NodeKind::Groove || n.band >= pp.bands.size()) return nullptr;
  return std::make_unique<GrooveFace>(view.context(), pp.bands[n.band].track, n.expanded, Vec2{n.w, n.h});
}

groove::GrooveCircle* grooveFaceCircle(Face& f) {
  auto* g = dynamic_cast<GrooveFace*>(&f);
  return g != nullptr && g->panel() != nullptr && g->layoutScale() > 0.0f ? &g->panel()->circle() : nullptr;
}

ui::Widget* grooveFaceWidget(Face& f, std::string_view name) {
  auto* g = dynamic_cast<GrooveFace*>(&f);
  if (g == nullptr || g->panel() == nullptr || g->layoutScale() <= 0.0f) return nullptr;
  ui::Widget* found = nullptr;
  struct Find {
    std::string_view name;
    ui::Widget*& out;
    void operator()(ui::Widget& w) {
      if (out != nullptr) return;
      if (w.name() == name) {
        out = &w;
        return;
      }
      for (size_t i = 0; i < w.childCount(); ++i) (*this)(w.child(i));
    }
  } find{name, found};
  find(*g->panel());
  return found;
}

}  // namespace pq::views::project_patch
