// GR.7 / GR.12 (docs/plans/GR.md "GR.7", "Round 3"): the piano roll's Groove lane — the clip TRACK's groove under the
// clip in RollState (the section edited, the shown groove, the draft, the header's edits, the groove gesture), the lane
// header (Velocity / Chance / Groove selector and the groove's controls) and the Groove lane widget over the shared
// editor (views/common/groove_editor.h).
//
// The roll draws its content as played through the track's groove (RollState::displayFwd, roll_state.cpp); this file
// is only what edits it: one section of the track's groove lane (doc::GrooveRegion), through the ops the arrangement's
// strip uses. Cost: a groove gesture dispatches at most once per frame (one SetGrooveRegions replacing the gesture's
// previous step: the ProjectLink recompiles the track warps, and the roll its display warp); painting the lane walks
// the visible whole cycles only (forCycles), a few nodes each; finding the section is a scan of the section list.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "pq/document/commands.h"
#include "pq/document/groove.h"
#include "pq/ui/theme.h"
#include "roll_playhead.h"
#include "roll_widgets.h"

namespace pq::views::roll {

using namespace pq::ui;

namespace {
constexpr int64_t kMaxGrooveDivisions = 64;
}  // namespace

// --- the track's groove under the clip ---------------------------------------------------------------------------

const doc::GrooveRegion* RollState::grooveSection() const noexcept {
  if (!clip_) return nullptr;
  const doc::Snapshot& p = ctx.doc();
  if (!p) return nullptr;
  const Ticks a = clip_->start, b = clip_->start + std::max<Ticks>(clip_->length, 1);
  for (const doc::GrooveRegion& r : p->timeline->grooveRegions)  // sorted by (target, start): the first one in reach
    if (r.target == ref_.track && r.range.start < b && r.range.end > a) return &r;
  return nullptr;
}

doc::ops::EditResult RollState::grooveEdit(const doc::Groove& groove, std::string label) const {
  const doc::Project& p = *ctx.doc();
  doc::Groove g = doc::normalizeGroove(groove);
  const doc::GrooveRegion* cur = grooveSection();
  const doc::TrackId track = ref_.track;
  const std::span<const doc::TrackId> self(&track, 1);
  if (g.period < 2 || g.nodes.empty()) {  // one division: nothing to warp — the section goes
    doc::ops::Edit e;
    e.command = doc::Batch{std::move(label), {}};
    if (cur) {
      std::vector<doc::GrooveRegion> out = p.timeline->grooveRegions;
      std::erase_if(out, [&](const doc::GrooveRegion& r) { return r.target == track && r.range.start == cur->range.start; });
      std::get<doc::Batch>(e.command.v).commands.push_back(doc::SetGrooveRegions{std::move(out)});
    }
    return e;
  }
  doc::GrooveRegion r;
  if (cur) {  // in place: its start, its length in whole periods (of a new period: the nearest count, at least one)
    r = *cur;
    const Ticks len = cur->range.end - cur->range.start;
    r.range.end = r.range.start + std::max<Ticks>(1, (len + g.period / 2) / g.period) * g.period;
  } else {  // the draft: over the clip's extent (addGrooveRegion snaps the end to whole periods)
    r.range = {clip_->start, clip_->start + std::max<Ticks>(clip_->length, 1)};
    r.warpsAutomation = true;
  }
  r.groove = std::move(g);
  return doc::ops::setGrooveSections(p, cur ? self : std::span<const doc::TrackId>{}, cur ? cur->range.start : 0, r, self,
                                     std::move(label));
}

Ticks RollState::groovePeriodTicks(GroovePeriod p) const noexcept {
  const TimeSignature sig = clip_ ? clip_->signature : TimeSignature{};
  const Ticks beat = ticksPerBeat(sig);
  const Ticks bar = beat * std::max<int32_t>(1, sig.numerator);
  switch (p) {
    case GroovePeriod::Beat: return beat;
    case GroovePeriod::Bar: return bar;
    case GroovePeriod::TwoBars: return 2 * bar;
  }
  return beat;
}

int64_t RollState::grooveDivisions() const noexcept {
  if (grooveGesture_ && grooveGesture_->shown) return static_cast<int64_t>(grooveGesture_->shown->nodes.size()) + 1;
  if (const doc::GrooveRegion* s = grooveSection()) return static_cast<int64_t>(s->groove.nodes.size()) + 1;
  if (grooveDraftDivisions_ > 0) return grooveDraftDivisions_;
  // The draft follows the roll's grid: as many cells as the period holds (at least two: one node to drag).
  const Ticks period = groovePeriodTicks(grooveDraftPeriod_);
  const Grid g = grid();
  const Ticks cell = g.enabled() ? g.lineAfter(0) - g.lineAtOrBefore(0) : 0;
  if (cell <= 0) return 4;
  return std::clamp<int64_t>(static_cast<int64_t>(std::llround(static_cast<double>(period) / static_cast<double>(cell))), 2, kMaxGrooveDivisions);
}

doc::Groove RollState::grooveShown() const {
  if (grooveGesture_ && grooveGesture_->shown) return *grooveGesture_->shown;
  if (const doc::GrooveRegion* s = grooveSection()) return s->groove;
  return doc::grooveDivide(groovePeriodTicks(grooveDraftPeriod_), grooveDivisions());
}

std::optional<RollState::GroovePeriod> RollState::groovePeriodChoice() const noexcept {
  const Ticks p = grooveShown().period;
  for (const GroovePeriod c : {GroovePeriod::Beat, GroovePeriod::Bar, GroovePeriod::TwoBars})
    if (groovePeriodTicks(c) == p) return c;
  return std::nullopt;
}

double RollState::grooveSwingShown() const noexcept { return groove::swingOf(grooveShown()); }

void RollState::setGroovePeriod(GroovePeriod p) {
  grooveDraftPeriod_ = p;
  const doc::GrooveRegion* cur = grooveSection();
  if (!cur) {
    markNotesDirty();
    if (laneHeaderView) laneHeaderView->refresh();
    return;
  }
  // The same shape over the new period: every node scaled (rounded; normalised).
  const doc::Groove old = cur->groove;
  const Ticks np = groovePeriodTicks(p);
  if (np == old.period) return;
  doc::Groove g;
  g.period = np;
  g.amount = old.amount;
  const double k = static_cast<double>(np) / static_cast<double>(old.period);
  for (const doc::GrooveNode& n : old.nodes)
    g.nodes.push_back({static_cast<Ticks>(std::llround(static_cast<double>(n.src) * k)), static_cast<Ticks>(std::llround(static_cast<double>(n.dst) * k))});
  (void)setGroove(g, "Groove Period");
}

void RollState::setGrooveDivisions(int64_t n) {
  n = std::clamp<int64_t>(n, 1, kMaxGrooveDivisions);
  grooveDraftDivisions_ = n;
  const doc::GrooveRegion* cur = grooveSection();
  if (!cur) {
    markNotesDirty();
    if (laneHeaderView) laneHeaderView->refresh();
    return;
  }
  const doc::Groove old = cur->groove;
  (void)setGroove(doc::grooveResample(old, n), "Groove Divisions");
}

const doc::Groove& RollState::grooveGestureBase() const noexcept {
  static const doc::Groove none{};  // lint-static-ok: immutable (UI thread)
  return grooveGesture_ ? grooveGesture_->base : none;
}

void RollState::beginGrooveGesture(std::string label) {
  if (!clip_) return;
  if (grooveGesture_) endGrooveGesture(true);
  GrooveGesture g;
  g.base = doc::normalizeGroove(grooveShown());
  g.label = std::move(label);
  grooveGesture_ = std::move(g);
}

void RollState::previewGroove(const doc::Groove& g) {
  if (!grooveGesture_) return;
  const doc::Groove n = doc::normalizeGroove(g);
  if (grooveGesture_->shown && *grooveGesture_->shown == n) return;
  grooveGesture_->shown = n;
  grooveGesture_->pending = n;
  if (grooveView && grooveView->tree()) grooveView->requestFrame();
  else flushGroove();
  if (grooveView) grooveView->markDirty();
}

void RollState::flushGroove() {
  if (!grooveGesture_ || !grooveGesture_->pending || !clip_) return;
  const doc::Groove g = std::move(*grooveGesture_->pending);
  grooveGesture_->pending.reset();
  const doc::ops::EditResult e = grooveEdit(g, grooveGesture_->label);
  if (!e) {
    ctx.setStatus("Groove: " + e.error().message);
    return;
  }
  if (e->empty()) return;
  doc::DocumentStore& st = ctx.store();
  if (!grooveGesture_->open) {
    if (st.inGesture() || !st.beginGesture(grooveGesture_->label)) return;  // another gesture holds the store: the end stores it
    grooveGesture_->open = true;  // (before the dispatch: its notification's refresh keeps the gesture)
  }
  if (Status s = st.dispatchReplacing(e->command); !s) ctx.setStatus("Groove: " + s.error().message);
}

void RollState::endGrooveGesture(bool commit) {
  if (!grooveGesture_) return;
  if (commit) flushGroove();
  const GrooveGesture g = std::move(*grooveGesture_);
  grooveGesture_.reset();
  doc::DocumentStore& st = ctx.store();
  if (g.open) {
    if (st.inGesture()) (void)(commit ? st.commitGesture() : st.cancelGesture());  // ONE undo step (or none)
  } else if (commit && g.shown && clip_) {
    const doc::GrooveRegion* cur = grooveSection();
    if (!cur || !(cur->groove == *g.shown)) (void)setGroove(*g.shown, g.label);  // the store was busy: one plain step now
  }
  (void)refresh();
  markNotesDirty();
  if (laneHeaderView) laneHeaderView->refresh();
}

bool RollState::setGroove(const doc::Groove& g, std::string_view what) {
  if (!clip_) return false;
  const doc::ops::EditResult e = grooveEdit(g, std::string(what));
  if (!e) {
    ctx.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx.store().dispatch(e->command); !s) {
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  (void)refresh();
  markNotesDirty();
  if (laneHeaderView) laneHeaderView->refresh();
  return true;
}

bool RollState::resetGroove() {
  const doc::GrooveRegion* cur = grooveSection();
  if (!cur) return false;
  if (grooveGesture_) endGrooveGesture(false);
  // The section goes (the track is straight there again); the draft keeps its period and divisions.
  const int64_t divisions = static_cast<int64_t>(cur->groove.nodes.size()) + 1;
  const std::optional<GroovePeriod> period = groovePeriodChoice();
  doc::Groove none;
  none.period = cur->groove.period;
  if (!setGroove(none, "Reset Groove")) return false;
  grooveDraftDivisions_ = divisions;
  if (period) grooveDraftPeriod_ = *period;
  markNotesDirty();
  if (laneHeaderView) laneHeaderView->refresh();
  return true;
}

void RollState::syncGrooveEditor(float uiScale) {
  groove::GrooveEditor& ed = grooveEditor;
  ed.setScale(uiScale);
  if (!ed.dragging()) ed.setGroove(grooveShown());
  ed.setAxis({static_cast<double>(area().x), scrollTick_, pxPerTick_});
  // The section's cycles on the roll's axis (the clip's first pass: content = song − regionShift()); the draft's: whole
  // periods from the clip's start, as ops::addGrooveRegion will snap them.
  groove::CycleRange r{};
  size_t n = 0;
  if (clip_) {
    if (const doc::GrooveRegion* s = grooveSection()) {
      r = {s->range.start - regionShift_, s->range.end - regionShift_, s->range.start - regionShift_};
    } else {
      const Ticks period = std::max<Ticks>(ed.groove().period, 1);
      const Ticks a = clip_->start - regionShift_;
      r = {a, a + std::max<Ticks>(1, (std::max<Ticks>(clip_->length, 1) + period / 2) / period) * period, a};
    }
    n = 1;
  }
  ed.setRanges(std::span<const groove::CycleRange>(&r, n));
}

// --- the lane header ---------------------------------------------------------------------------------------------

namespace {
const char* modeTitle(LaneMode m) noexcept {
  switch (m) {
    case LaneMode::Velocity: return "Velocity";
    case LaneMode::Chance: return "Chance";
    case LaneMode::Groove: return "Groove";
  }
  return "";
}
}  // namespace

LaneHeaderWidget::LaneHeaderWidget(RollState& s) : Widget("lane-header"), s_(s) {
  setLayout(LayoutKind::Column);
  setPadding({4, 4, 4, 4});
  setGap(2);
  title_ = &add<Label>("title", "Velocity", FontRoleId::Small, TextTone::Secondary);
  title_->setHeight(Length::fixed(14));
  // The 3-way selector: three latching toggles, the lit one the lane's mode.
  Widget& sel = add<Widget>("modes");
  sel.setLayout(LayoutKind::Row);
  sel.setHeight(Length::fixed(16));
  sel.setGap(2);
  struct ModeDef {
    const char* name;
    const char* text;
    const char* title;
    const char* info;
  };
  static constexpr ModeDef kModes[3] = {  // lint-static-ok: constant table
      {"mode-velocity", "V", "Velocity", "Shows and edits each note's velocity."},
      {"mode-chance", "C", "Chance", "Shows and edits each note's probability of playing instead of its velocity."},
      {"mode-groove", "G", "Groove",
       "Shows and edits the track's groove under this clip: a repeating time warp that moves where the track's notes "
       "play without moving what is written. Drag a node sideways (snaps to simple fractions of the period, Shift: "
       "free); the notes above follow as they will play. The groove belongs to the track, not the clip."},
  };
  for (int i = 0; i < 3; ++i) {
    Toggle& t = sel.add<Toggle>(kModes[i].name, kModes[i].text, ToggleStyle::Accent);
    t.setSize(Length::fixed(20), Length::fixed(16));
    t.setFocusable(false);
    t.setTooltip(kModes[i].title);
    t.setInfo(kModes[i].title, kModes[i].info);
    t.onToggle = [this, i](bool) {
      setMode(static_cast<LaneMode>(i));
      s_.focusNotes();
    };
    modes_[i] = &t;
  }
  // Groove mode: the groove's controls.
  grooveRows_ = &add<Widget>("groove");
  grooveRows_->setLayout(LayoutKind::Column);
  grooveRows_->setGap(2);
  grooveRows_->setHeight(Length::flex(1));
  auto row = [this]() -> Widget& {
    Widget& w = grooveRows_->add<Widget>();
    w.setLayout(LayoutKind::Row);
    w.setHeight(Length::fixed(16));
    w.setGap(2);
    return w;
  };
  period_ = &grooveRows_->add<Dropdown>("period", std::vector<std::string>{"Beat", "Bar", "2 Bars"}, 0);
  period_->setHeight(Length::fixed(16));
  period_->setFocusable(false);
  period_->setInfo("Groove Period", "How long one cycle of the groove is: a beat or a bar of the clip's signature, or "
                                    "two bars. The pattern repeats every period; changing it keeps the pattern's shape.");
  period_->onChange = [this](int32_t i) {
    s_.setGroovePeriod(static_cast<RollState::GroovePeriod>(std::clamp(i, 0, 2)));
    s_.focusNotes();
  };
  Widget& r1 = row();
  ValueSpec ds;
  ds.min = 1.0;
  ds.max = static_cast<double>(kMaxGrooveDivisions);
  ds.def = 4.0;
  ds.step = 1.0;
  ds.keyStep = 1.0;
  ds.dragPixels = 400.0;
  ds.decimals = 0;
  divisions_ = &r1.add<DragBox>("divisions", ds);
  divisions_->setWidth(Length::flex(1));
  divisions_->formatter = [](double v) { return "\xC3\xB7" + std::to_string(std::lround(v)); };
  divisions_->setSpec(ds);
  divisions_->setInfo("Groove Divisions", "How many equal steps the period has: one node between each two (follows the "
                                          "roll's grid until a groove is stored). Changing it keeps the shape.");
  divisions_->onGestureBegin = [this] {
    if (s_.grooveStored()) s_.beginGrooveGesture("Groove Divisions");
  };
  divisions_->onChange = [this](double v) {
    const int64_t n = std::clamp<int64_t>(std::lround(v), 1, kMaxGrooveDivisions);
    if (s_.grooveGestureOpen()) s_.previewGroove(doc::grooveResample(s_.grooveGestureBase(), n));
    else s_.setGrooveDivisions(n);
  };
  divisions_->onGestureEnd = [this] { s_.endGrooveGesture(true); };
  divisions_->onGestureCancel = [this] { s_.endGrooveGesture(false); };
  ValueSpec as;
  as.min = 0.0;
  as.max = 100.0;
  as.def = 100.0;
  as.step = 1.0;
  as.keyStep = 1.0;
  as.dragPixels = 200.0;
  as.decimals = 0;
  as.unit = "%";
  amount_ = &r1.add<DragBox>("amount", as);
  amount_->formatter = [](double v) { return std::to_string(std::lround(v)) + "%"; };
  amount_->setSpec(as);
  amount_->setWidth(Length::flex(1));
  amount_->setInfo("Groove Amount", "How much of the groove plays: 100 % as drawn, 0 % straight (the nodes blended "
                                    "toward straight time).");
  amount_->onGestureBegin = [this] { s_.beginGrooveGesture("Groove Amount"); };
  amount_->onChange = [this](double v) {
    if (!s_.grooveGestureOpen()) s_.beginGrooveGesture("Groove Amount");
    doc::Groove g = s_.grooveGestureBase();
    g.amount = static_cast<float>(std::clamp(v, 0.0, 100.0) / 100.0);
    s_.previewGroove(g);
  };
  amount_->onGestureEnd = [this] { s_.endGrooveGesture(true); };
  amount_->onGestureCancel = [this] { s_.endGrooveGesture(false); };
  Widget& r2 = row();
  // GR.14: the swing as a number beside the fader. The lane's header is too narrow for a third item in the row, so
  // the label itself reads the number whenever there is swing ("Swing" at 0).
  swingValue_ = &r2.add<Label>("swing-label", "Swing", FontRoleId::Small, TextTone::Secondary);
  swingValue_->setWidth(Length::fixed(35));
  ValueSpec ss;
  ss.min = -100.0;
  ss.max = 100.0;
  ss.def = 0.0;
  ss.step = 1.0;
  ss.keyStep = 1.0;
  ss.dragPixels = 200.0;
  ss.decimals = 0;
  ss.unit = "%";
  swing_ = &r2.add<Fader>("swing", ss, Fader::Orientation::Horizontal);
  swing_->setWidth(Length::flex(1));
  swing_->setInfo("Swing", "Moves every off-beat node toward the next step (left: toward the previous one), from straight. "
                           "33 % on eighths is a triplet feel. It replaces the nodes' positions.");
  swing_->onGestureBegin = [this] { s_.beginGrooveGesture("Swing"); };
  swing_->onChange = [this](double v) {
    if (!s_.grooveGestureOpen()) s_.beginGrooveGesture("Swing");
    s_.previewGroove(doc::grooveSwing(doc::grooveReset(s_.grooveGestureBase()), std::clamp(v, -100.0, 100.0) / 100.0));
    char buf[32];
    std::snprintf(buf, sizeof buf, "Swing %+.0f %%", v);
    s_.ctx.setStatus(buf);
    showSwing(v);
  };
  swing_->onGestureEnd = [this] { s_.endGrooveGesture(true); };
  swing_->onGestureCancel = [this] { s_.endGrooveGesture(false); };
  reset_ = &row().add<Button>("reset", "Reset");
  reset_->setWidth(Length::flex(1));
  reset_->setFocusable(false);
  reset_->setInfo("Reset Groove", "Removes this section of the track's groove: it plays straight again (the period and "
                                  "divisions stay in the lane). One undo step.");
  reset_->onClick = [this] {
    (void)s_.resetGroove();
    s_.focusNotes();
  };
}

void LaneHeaderWidget::showSwing(double percent) {
  const long v = std::lround(percent);
  std::string t = v == 0 ? std::string("Swing") : std::to_string(v) + "%";
  if (t != swingValue_->text()) swingValue_->setText(std::move(t));
}

void LaneHeaderWidget::setMode(LaneMode m) {
  s_.setLaneMode(m);
  refresh();  // (a click on the lit toggle changes nothing: it stays lit)
}

void LaneHeaderWidget::refresh() {
  const LaneMode m = s_.laneMode();
  title_->setText(modeTitle(m));
  for (int i = 0; i < 3; ++i) modes_[i]->setOn(static_cast<int>(m) == i);
  const bool groove = m == LaneMode::Groove;
  if (grooveRows_->visible() != groove) grooveRows_->setVisible(groove);
  if (groove) {
    if (const std::optional<RollState::GroovePeriod> p = s_.groovePeriodChoice()) period_->setIndex(static_cast<int32_t>(*p));
    if (!divisions_->inGesture()) divisions_->setValue(static_cast<double>(s_.grooveDivisions()));
    const doc::Groove g = s_.grooveShown();
    if (!amount_->inGesture()) amount_->setValue(static_cast<double>(g.amount) * 100.0);
    if (!swing_->inGesture()) swing_->setValue(std::round(s_.grooveSwingShown() * 100.0));
    showSwing(swing_->value());
    reset_->setEnabled(s_.grooveStored());
  }
  markDirty();
}

void LaneHeaderWidget::paint(PaintContext& ctx) {
  if (const Theme* th = ctx.res.theme) ctx.dl.addRectFilled(rect().toRect(), th->surface.panel);
}

// --- the Groove lane ---------------------------------------------------------------------------------------------

GrooveLaneWidget::GrooveLaneWidget(RollState& s) : Control("groove"), s_(s) {
  setInfo("Groove Editor", "The track's groove under this clip, one cycle per period: x is when it plays, y how far through the cycle "
                           "it is written; the faint diagonal is straight time. Drag a node sideways to move where that "
                           "written position plays (snaps to simple fractions of the period, Shift: free). Any cycle "
                           "edits the pattern. One undo step per drag.");
}

void GrooveLaneWidget::sync() const { s_.syncGrooveEditor(tree() ? tree()->scale() : 1.0f); }

void GrooveLaneWidget::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  const IRect vis = intersect(r, ctx.clip);
  if (vis.empty()) return;
  DrawList& dl = ctx.dl;
  dl.pushClip(r.toRect());
  dl.addRectFilled(vis.toRect(), th->roll.rowAccidental);
  if (!s_.hasClip()) {
    dl.popClip();
    return;
  }
  // The roll's bar and beat lines, as played (the warp moves the beat lines inside a bar-long groove).
  const double a = s_.tickAtX(static_cast<float>(vis.x - 1)), b = s_.tickAtX(static_cast<float>(vis.right() + 1));
  const Ticks from = static_cast<Ticks>(std::floor(a)), to = static_cast<Ticks>(std::ceil(b)) + 1;
  const Grid g = s_.grid();
  if (g.enabled())
    for (const GridLine& line : g.lines(from, to)) {
      if (line.strength != GridStrength::Bar && line.strength != GridStrength::Beat) continue;
      const float x = std::round(s_.xOfTick(static_cast<double>(line.tick)));
      dl.addRectFilled(Rect{x, static_cast<float>(vis.y), x + 1.0f, static_cast<float>(vis.bottom())},
                       line.strength == GridStrength::Bar ? th->grid.bar : th->grid.sub);
    }
  sync();
  s_.grooveEditor.paint(dl, *th, th->accent.primary, r, vis);
  dl.addRectFilled(Rect{static_cast<float>(vis.x), static_cast<float>(r.y), static_cast<float>(vis.right()), static_cast<float>(r.y) + 1.0f},
                   th->surface.divider);
  paintPlayhead(ctx, s_, r);
  dl.popClip();
}

bool GrooveLaneWidget::onPointer(const PointerEvent& e) {
  if (!s_.hasClip()) return false;
  groove::GrooveEditor& ed = s_.grooveEditor;
  const float scale = tree() ? tree()->scale() : 1.0f;
  switch (e.type) {
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      sync();
      if (ed.beginDrag(e, rect())) {
        s_.beginGrooveGesture("Groove");
        markDirty();
      }
      return true;
    }
    case PointerType::Move: {
      if (!captured() || !ed.dragging()) {
        sync();
        if (ed.setHover(ed.hitTest(e.pos, rect()))) markDirty();
        return false;
      }
      if (const std::optional<doc::Groove> g = ed.updateDrag(e.pos, e.mods)) {
        s_.previewGroove(*g);
        char buf[96];
        const double f = ed.draggedFraction();
        std::snprintf(buf, sizeof buf, "Groove node at %.3f of the period%s", f, ed.draggedSnapped() ? " (snapped; Shift: free)" : "");
        s_.ctx.setStatus(buf);
        markDirty();
      }
      return true;
    }
    case PointerType::Up:
      if (e.button != PointerButton::Left) return false;
      if (ed.dragging()) {
        (void)ed.endDrag();
        s_.endGrooveGesture(true);
        markDirty();
      }
      return true;
    case PointerType::Wheel:
      s_.scrollByPx(-e.wheel.y * 60.0f * scale, 0.0f);
      return true;
    default: return false;
  }
}

bool GrooveLaneWidget::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && s_.grooveEditor.dragging()) {
    s_.grooveEditor.cancelDrag();
    s_.endGrooveGesture(false);
    markDirty();
    return true;
  }
  return false;
}

void GrooveLaneWidget::onCaptureLost() {
  if (!s_.grooveEditor.dragging()) return;
  s_.grooveEditor.cancelDrag();
  s_.endGrooveGesture(false);
  markDirty();
}

void GrooveLaneWidget::onHoverChanged(bool hovered) {
  if (!hovered && s_.grooveEditor.setHover({})) markDirty();
  Control::onHoverChanged(hovered);
}

void GrooveLaneWidget::onFrame(double) { s_.flushGroove(); }

Cursor GrooveLaneWidget::cursorAt(Vec2 p) const {
  if (!s_.hasClip()) return Cursor::Inherit;
  if (s_.grooveEditor.dragging()) return Cursor::ResizeEW;
  sync();
  return s_.grooveEditor.hitTest(p, rect()).valid() ? Cursor::ResizeEW : Cursor::Arrow;
}

}  // namespace pq::views::roll
