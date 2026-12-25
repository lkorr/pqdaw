// MixerView (T3.10): the basic mixer view (Ctrl+Alt+M) and installMixer, which also fills the arrangement headers'
// mixer section through ArrangementView::setHeaderDecorator.

#include <algorithm>
#include <cassert>

#include "internal.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/shell/shell.h"

namespace pq::views {

using namespace pq::ui;
namespace mm = mixer_metrics;

namespace {

// The scroll view's content: strips side by side, one kStripWidth each.
class StripRow : public Widget {
public:
  StripRow() : Widget("row") { setLayout(LayoutKind::Custom); }
  ISize contentExtent(ISize viewport) const override {
    const UiScale s = tree() ? tree()->uiScale() : UiScale{};
    return {std::max(viewport.w, s.px(mm::kStripWidth * static_cast<float>(childCount()))), viewport.h};
  }
  void arrange(LayoutPass& pass) override {
    const IRect r = rect();
    const UiScale s(pass.scale());
    for (size_t i = 0; i < childCount(); ++i) {
      const int32_t x0 = r.x + s.px(mm::kStripWidth * static_cast<float>(i));
      const int32_t x1 = r.x + s.px(mm::kStripWidth * static_cast<float>(i + 1));
      pass.place(child(i), {x0, r.y, x1 - x0, r.h});
    }
  }
};

ArrangementView* arrangementIn(const Widget& trackArea) { return dynamic_cast<ArrangementView*>(trackArea.find("arrangement")); }

}  // namespace

MixerView::MixerView(ViewContext& ctx, std::shared_ptr<MixerController> controller)
    : Widget("mixer-view"), ctx_(ctx), ctl_(std::move(controller)) {
  setLayout(LayoutKind::Custom);
  setClipChildren(true);
  setFocusable(true);
  ctl_->view = this;
  scroll_ = &add<ScrollView>("strips", true, false);
  row_ = &scroll_->add<StripRow>();
  add<Scrollbar>("hscroll", *scroll_, Scrollbar::Axis::Horizontal);
  pinned_ = &add<Widget>("main");
  pinned_->setLayout(LayoutKind::Stack);
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) { onDocument(e); });
  viewSub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & view_change::kSelection) syncSelected();
    if (bits & (view_change::kAutomation | view_change::kKeyboard)) {  // T3.15: automation markers; KB.1: auto-arm
      stale_ = true;
      if (shown()) sync();
    }
  });
}

MixerView::~MixerView() {
  ctl_->view = nullptr;
  // The context keeps the action (disabled without a handler): a rebuilt shell installs a new mixer over it.
  ctx_.clearViewAction("view.toggleMixer");
}

bool MixerView::shown() const noexcept {
  const Widget* slot = parent();
  return slot && slot->visible() && visible();
}

void MixerView::setShown(bool on) {
  Widget* slot = parent();
  if (!slot) return;
  if (on == shown()) return;
  slot->setVisible(on);
  ArrangementView* arr = slot->parent() ? arrangementIn(*slot->parent()) : nullptr;
  if (arr) arr->setVisible(!on);
  if (on) {
    stale_ = true;
    sync();
    if (tree()) tree()->setFocus(this);
  } else if (arr && tree()) {
    tree()->setFocus(arr);
  }
  wakeMeters();  // the meters that show changed
}

MixerStrip* MixerView::strip(doc::TrackId id) const noexcept {
  for (MixerStrip* s : strips_)
    if (s->trackId() == id) return s;
  return nullptr;
}

// BR.V: what a document change means to the strips. sync() binds every strip, places every strip again and repaints
// the view: right for a change of the tracks, wrong for the changes that come 60 a second — a drag of a device knob, of
// a note in the roll, of a fader (measured, 5 strips: 1440 – 1800 widgets placed and 582,000 px repainted per frame of
// a knob the mixer does not show).
//   clips and notes only, an engine's data only, params of devices / wires / tunings   nothing a strip shows
//   a track's volume, pan or send level                                                that strip, bound again
//   mute, solo, arm, monitor                                                           every strip, bound again (a
//                                                                                      solo changes the others' labels)
//   anything else (tracks, names, routing, devices, automation lanes),
//   or a group folded since the last sync (foldStamp)                                  sync()
// A strip's bind() repaints the controls whose value changed; nothing is placed again.
// Which groups are folded (view state: it hides their members' strips, and has no notification of its own).
uint64_t MixerView::foldStamp() const {
  uint64_t h = 0;
  for (const auto& [id, st] : ctx_.store().view().tracks)
    if (st.folded) h += (static_cast<uint64_t>(id.value) + 1) * 0x9E3779B97F4A7C15ull;  // (a sum: any order)
  return h;
}

void MixerView::onDocument(const doc::StoreEvent& e) {
  if (!stale_ && foldStamp() == folds_ && (!MixerController::concerns(e) || (shown() && MixerController::rebind(e, strips_)))) return;
  stale_ = true;
  if (shown()) sync();
}

bool MixerController::concerns(const doc::StoreEvent& e) {
  const doc::ChangeSet& c = e.changes;
  if (e.kind == doc::StoreEventKind::Reset) return true;
  if (c.flags == doc::kChangeSequence || c.flags == doc::kChangeMetaData) return false;
  return c.flags != doc::kChangeParam || std::any_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) { return doc::isTrackParam(r.kind); });
}

bool MixerController::rebind(const doc::StoreEvent& e, std::span<MixerStrip* const> strips) {
  const doc::ChangeSet& c = e.changes;
  if (e.kind == doc::StoreEventKind::Reset || c.flags != doc::kChangeParam) return false;
  const bool all = std::any_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) {
    return doc::isTrackParam(r.kind) && r.kind != doc::ParamKind::TrackVolume && r.kind != doc::ParamKind::TrackPan && r.kind != doc::ParamKind::TrackSend;
  });
  const doc::Project& p = *e.after;
  for (MixerStrip* s : strips) {
    if (!all && std::none_of(c.params.begin(), c.params.end(), [&](const doc::ParamRef& r) {
          return doc::isTrackParam(r.kind) && (r.owner == s->trackId().value || r.target == s->trackId().value);
        }))
      continue;
    const doc::Track* t = s->trackId() == (p.master ? p.master->id : doc::TrackId{}) ? p.master.get() : doc::findTrackPtr(p, s->trackId());
    if (t == nullptr) return false;  // (not a param change's doing: the strips are not the document's)
    s->bind(p, *t);
  }
  return true;
}

// Strips follow the document: tracks in arrangement order (members of folded groups hidden), the returns, then the
// master in the pinned host. Strips are reused by position; bind() updates only what changed.
void MixerView::sync() {
  if (!stale_) return;
  stale_ = false;
  ++syncs_;
  folds_ = foldStamp();
  const doc::Snapshot snap = ctx_.doc();
  const doc::Project& p = *snap;
  const doc::ViewState& vs = ctx_.store().view();
  std::vector<const doc::Track*> order;
  struct Walk {
    const doc::ViewState& vs;
    std::vector<const doc::Track*>& out;
    void operator()(const std::vector<doc::TrackPtr>& list) {
      for (const doc::TrackPtr& t : list) {
        out.push_back(t.get());
        const auto it = vs.tracks.find(t->id);
        const bool folded = it != vs.tracks.end() && it->second.folded;
        if (t->kind == doc::TrackKind::Group && !folded) (*this)(t->children);
      }
    }
  } walk{vs, order};
  walk(p.tracks);
  for (const doc::TrackPtr& r : p.returns) order.push_back(r.get());

  while (row_->childCount() > order.size()) (void)row_->removeChild(row_->child(row_->childCount() - 1));
  while (row_->childCount() < order.size())
    row_->add<MixerStrip>("strip[" + std::to_string(row_->childCount()) + "]", ctl_, StripLayout::Vertical);
  strips_.clear();
  for (size_t i = 0; i < order.size(); ++i) {
    auto& s = static_cast<MixerStrip&>(row_->child(i));
    s.bind(p, *order[i]);
    strips_.push_back(&s);
  }
  if (p.master) {
    if (pinned_->childCount() == 0) pinned_->add<MixerStrip>("master", ctl_, StripLayout::Vertical);
    auto& m = static_cast<MixerStrip&>(pinned_->child(0));
    m.bind(p, *p.master);
    strips_.push_back(&m);
  }
  // M6 review L21: the rows every strip shares (sends / pan / volume aligned across strip kinds).
  MixerController::VerticalRows& rows = ctl_->rows;
  rows.io = 0;
  for (const MixerStrip* st : strips_) rows.io = std::max(rows.io, st->ioRowCount());
  rows.returns.clear();
  for (const doc::TrackPtr& r : p.returns) rows.returns.push_back(r->id);
  (void)ctl_->updateLatencyRow();
  syncSelected();
  for (MixerStrip* st : strips_) st->invalidateArrange();
  row_->invalidateArrange();
  scroll_->invalidateArrange();
  markDirty();
}

void MixerView::syncSelected() {
  const std::vector<doc::TrackId>& on = ctx_.selectedTracks();
  for (MixerStrip* s : strips_) s->setSelected(std::find(on.begin(), on.end(), s->trackId()) != on.end());
}

void MixerView::setMeterSource(MeterSource* source) { ctl_->setSource(source); }
void MixerView::wakeMeters() { ctl_->wakeMeters(); }
bool MixerView::pollMeters() { return ctl_->pollMeters(); }

void MixerView::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const UiScale s(pass.scale());
  const PaintResources* res = tree() ? tree()->resources() : nullptr;
  const int32_t sb = s.px(res && res->theme ? res->theme->size.scrollbar : 10.0f);
  const int32_t mw = s.px(mm::kStripWidth);
  const int32_t gap = s.px(4.0f);
  const int32_t sw = std::max(0, r.w - mw - gap);
  pass.place(*scroll_, {r.x, r.y, sw, std::max(0, r.h - sb)});
  pass.place(child(1), {r.x, r.bottom() - sb, sw, std::min(sb, r.h)});
  pass.place(*pinned_, {r.right() - mw, r.y, mw, r.h});
}

void MixerView::paint(PaintContext& ctx) {
  if (const Theme* th = ctx.res.theme) ctx.dl.addRectFilled(intersect(rect(), ctx.clip).toRect(), th->arrangement.background);
}

// --- the meters' timer --------------------------------------------------------------------------------------------------

MeterPoll::MeterPoll(std::shared_ptr<MixerController> ctl) : Widget("meter-poll"), ctl_(std::move(ctl)) {
  setVisible(false);
  setHittable(false);
  ctl_->poll = this;
}

MeterPoll::~MeterPoll() {
  if (timer_) cancelTimer(timer_);
  ctl_->poll = nullptr;
}

void MeterPoll::wake() {
  if (timer_ || !ctl_->source) return;
  if (ctl_->pollMeters()) timer_ = requestReadoutTimer();
}

void MeterPoll::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  wake();
}

void MixerController::setSource(MeterSource* s) {
  source = s;
  wakeMeters();
}

void MixerController::wakeMeters() {
  if (poll != nullptr) poll->wake();
}

void setMeterSource(ViewContext& ctx, MeterSource* source) {
  if (const std::shared_ptr<MixerController> m = ctx.mixer()) m->setSource(source);
}

// --- install ------------------------------------------------------------------------------------------------------------

void installMixer(Shell& shell) {
  ViewContext& ctx = shell.context();
  auto ctl = std::make_shared<MixerController>(ctx);
  Widget& slot = shell.slot(ShellSlot::Mixer);
  slot.add<MeterPoll>(ctl);
  ctx.setMixer(ctl);
  if (ArrangementView* arr = arrangementIn(shell.slot(ShellSlot::TrackArea))) {
    ctl->selectedTracks = [arr] { return arr->selection().tracks; };
    ctl->selectTrack = [arr](doc::TrackId id, Mods m) { arr->selectTrack(id, m); };
    arr->setHeaderSideWidth(mm::kHeaderSideWidth);
    arr->setHeaderDecorator([ctl, arr](TrackHeader& h, const ArrangementRow& row) {
      Widget& sec = h.mixerSection();
      MixerStrip* s = sec.childCount() ? static_cast<MixerStrip*>(&sec.child(0))
                                       : &sec.add<MixerStrip>("strip", ctl, StripLayout::Header);
      s->bind(*arr->shown(), *row.track);
      s->setInputLineHidden(arr->automation().mode());  // RT.4: the parameter chooser takes the input line
      mixer::bindHeaderChip(h.chipSection(), ctl, *arr->shown(), *row.track);
    });
  }
  if (ctx.shelved().mixerView) return;  // SV.1 (pq/views/shelved.h)
  auto& view = slot.add<MixerView>(ctx, ctl);
  ctx.setViewAction("view.toggleMixer", [&view] { view.toggle(); });
}

MixerView* findMixer(const Shell& shell) noexcept {
  return dynamic_cast<MixerView*>(shell.slot(ShellSlot::Mixer).find("mixer-view"));
}

}  // namespace pq::views
