#include "source_bar.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "../mixer/internal.h"
#include "added_sign.h"
#include "pq/document/edit_core.h"
#include "pq/ui/theme.h"

namespace pq::views::visualizer {

using namespace pq::ui;
namespace mm = mixer_metrics;

namespace {
constexpr float kScrollH = 8.0f, kGap = 4.0f, kAddedLineW = 78.0f;  // logical px; the last: Added at one line
}

// What scrolls: the strips side by side, and the names over them.
class SourceBar::Row final : public Widget {
public:
  explicit Row(SourceBar& bar) : Widget("row"), bar_(bar) { setLayout(LayoutKind::Custom); }
  ISize contentExtent(ISize viewport) const override {
    if (!bar_.mixing()) return viewport;
    return {std::max(viewport.w, bar_.cells(viewport.w, tree() != nullptr ? tree()->scale() : 1.0f).all), viewport.h};
  }
  void arrange(LayoutPass& pass) override {
    const IRect r = rect();
    std::vector<IRect> heads;
    if (bar_.mixing()) {
      const int32_t room = bar_.scroll_->rect().w;
      const Cells c = bar_.cells(room, pass.scale());
      const bool first = c.all > room && bar_.added_->visible();  // (Added, before the others)
      int32_t x = r.x + (first ? c.added : 0);
      for (size_t i = 0; i < bar_.strips_.size(); ++i) {
        MixerStrip* const s = bar_.strips_[i];
        const bool added = s == nullptr && bar_.names_->items()[i].track == kAddedTrack;
        const IRect at{added && first ? r.x : x, r.y, added ? c.added : c.strip, r.h};
        if (!(added && first)) x += at.w;
        IRect head{at.x, at.y, at.w - std::max(1, pass.px(1.0f)), bar_.line_ ? at.h : std::min(at.h, pass.px(mm::kBarNameH))};
        if (s != nullptr) {
          pass.place(*s, at);
          head = s->nameRect();
        } else if (added) {
          const IRect solo = mixer::barSoloRect(at, UiScale(pass.scale()));
          pass.place(*bar_.added_, solo);
          if (bar_.line_) head.w = std::max(0, solo.x - pass.px(2.0f) - head.x);
        }
        heads.push_back({head.x - r.x, head.y - r.y, head.w, head.h});
      }
    }
    bar_.names_->setCells(std::move(heads));
    pass.place(*bar_.names_, r);
  }

private:
  SourceBar& bar_;
};

SourceBar::SourceBar(ViewContext& ctx) : Widget("sources"), ctx_(ctx), high_(mm::kBarChannelH), most_(mm::kBarChannelMostH) {
  setLayout(LayoutKind::Custom);
  setClipChildren(true);
  scroll_ = &add<ScrollView>("strips", true, false);
  scroll_->setClipChildren(true);
  row_ = &scroll_->add<Row>(*this);
  added_ = &row_->add<mixer::LiveToggle>("added-solo", mixer::LiveToggle::Kind::Added);
  added_->setKeepsFocus(true);
  added_->setVisible(false);
  added_->onToggle = [this](bool on) {
    if (onAdded) onAdded(on);
  };
  setAdded(false, false);
  names_ = &row_->add<Legend>();
  bar_ = &add<Scrollbar>("hscroll", *scroll_, Scrollbar::Axis::Horizontal);
  bar_->setFocusable(false);
  groupName_ = &add<Legend>("group");
  masterName_ = &add<Legend>("master");
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) { onDocument(e); });
  viewSub_ = ctx_.observe([this](uint32_t bits) {  // (as the mixer view: the automation's marks, what is heard of a solo)
    if ((bits & (view_change::kAutomation | view_change::kKeyboard)) != 0) bindAll();
  });
}

SourceBar::~SourceBar() = default;

bool SourceBar::hasMixer() {
  if (ctl_ == nullptr && tree() != nullptr) ctl_ = ctx_.mixer();
  return ctl_ != nullptr;
}

const doc::Track* SourceBar::find(doc::TrackId t) const {
  const doc::Project& p = *ctx_.doc();
  return p.master && p.master->id == t ? p.master.get() : doc::findTrackPtr(p, t);
}

MixerStrip* SourceBar::strip(doc::TrackId t) const noexcept {
  const auto it = std::find_if(all_.begin(), all_.end(), [&](const MixerStrip* s) { return s->trackId() == t; });
  return it != all_.end() ? *it : nullptr;
}

void SourceBar::setAdded(bool heard, bool shows) {
  added_->setOn(heard);
  added_->setInfo(kAddedSoloTitle, addedSoloHelp(false, shows));
}

void SourceBar::setMixing(bool on) {
  if (std::exchange(wanted_, on) != on) sync();
}

void SourceBar::set(std::vector<Legend::Item> items, const std::optional<Legend::Item>& group, doc::TrackId only) {
  names_->set(std::move(items), {}, only);
  groupName_->set(group ? std::vector{*group} : std::vector<Legend::Item>{}, {}, {});
  const doc::TrackPtr& master = ctx_.doc()->master;
  masterName_->set(master ? std::vector{Legend::Item{master->id, master->name, oklchOf(master->colour.rgb)}} : std::vector<Legend::Item>{}, {}, {});
  if (std::exchange(only_, only) != only && only.valid()) reveal_ = true;
  sync();
}

void SourceBar::sync() {
  const bool on = mixing();
  std::vector<MixerStrip*> had = std::exchange(all_, {});
  had.insert(had.end(), gone_.begin(), gone_.end());
  bool made = false;
  const auto take = [&](doc::TrackId t, Widget& in) -> MixerStrip* {
    const doc::Track* track = on && t.valid() ? find(t) : nullptr;
    if (track == nullptr) return nullptr;
    MixerStrip* s = nullptr;
    if (const auto it = std::find_if(had.begin(), had.end(), [&](const MixerStrip* x) { return x->trackId() == t && x->parent() == &in; }); it != had.end()) {
      s = *it;
      had.erase(it);
    } else {
      s = &in.add<MixerStrip>("strip[" + std::to_string(t.value) + "]", ctl_, StripLayout::Bar);
      s->setMetered(watched_);
      s->onWorked = [this] {
        if (onWorked) onWorked();
      };
      made = true;
    }
    s->bind(*ctx_.doc(), *track);
    all_.push_back(s);
    return s;
  };
  strips_.clear();
  for (const Legend::Item& i : names_->items()) strips_.push_back(take(i.track, *row_));
  const bool adds = on && std::any_of(names_->items().begin(), names_->items().end(), [](const Legend::Item& i) { return i.track == kAddedTrack; });
  if (added_->visible() != adds) added_->setVisible(adds);
  group_ = groupName_->items().empty() ? nullptr : take(groupName_->items()[0].track, *this);
  master_ = masterName_->items().empty() ? nullptr : take(masterName_->items()[0].track, *this);
  gone_ = std::move(had);
  for (MixerStrip* s : gone_)
    if (find(s->trackId()) == nullptr) s->letGo();
  if (!gone_.empty()) requestFrame();
  if (made) {  // (the names over them)
    row_->moveChild(*names_, row_->childCount() - 1);
    for (Legend* n : {groupName_, masterName_}) moveChild(*n, childCount() - 1);
    if (watched_) ctl_->wakeMeters();
  }
  row_->invalidateArrange();
  scroll_->invalidateArrange();
  invalidateArrange();
}

void SourceBar::bindAll() {
  if (all_.empty()) return;
  for (MixerStrip* s : all_) {
    const doc::Track* t = find(s->trackId());
    if (t == nullptr) return sync();
    s->bind(*ctx_.doc(), *t);
  }
}

void SourceBar::onDocument(const doc::StoreEvent& e) {
  if (!all_.empty() && MixerController::concerns(e) && !MixerController::rebind(e, all_)) bindAll();
}

void SourceBar::setWatched(bool on) {
  if (std::exchange(watched_, on) == on) return;
  for (MixerStrip* s : all_) s->setMetered(on);
  if (on && !all_.empty()) ctl_->wakeMeters();
}

void SourceBar::onFrame(double) {
  // Taking one away that is held ends its drag, which is an edit: whatever that brings finds gone_ empty.
  bool again = false;
  for (MixerStrip* s : std::exchange(gone_, {})) {
    const Widget* held = tree() != nullptr ? tree()->captured() : nullptr;
    if (held != nullptr && s->isAncestorOf(*held) && find(s->trackId()) != nullptr) {
      gone_.push_back(s), again = true;
      continue;
    }
    (void)s->parent()->removeChild(*s);
  }
  if (again) requestFrame();
  if (!std::exchange(reveal_, false)) return;
  if (const MixerStrip* s = strip(only_); s != nullptr && s->parent() == row_) {
    const IRect r = s->rect(), v = scroll_->rect();
    if (r.x < v.x) scroll_->scrollTo(scroll_->scrollX() + r.x - v.x, 0);
    else if (r.right() > v.right()) scroll_->scrollTo(scroll_->scrollX() + r.right() - v.right(), 0);
  }
}

// ---- layout --------------------------------------------------------------------------------------------------------------

SourceBar::Cells SourceBar::cells(int32_t room, float scale) const noexcept {
  const auto px = [&](float v) { return static_cast<int32_t>(std::lround(v * scale)); };
  const int32_t least = px(line_ ? mm::kBarLineW : mm::kBarChannelW), most = px(line_ ? mm::kBarLineMostW : mm::kBarChannelMostW);
  const int32_t own = line_ && added_->visible() ? std::min(px(kAddedLineW), room) : 0, n = static_cast<int32_t>(strips_.size()) - (own > 0 ? 1 : 0);
  const int32_t w = n <= 0 ? least : std::clamp((room - own) / n, least, most);
  return {w, own > 0 ? own : w, n * w + own};
}

int32_t SourceBar::sideWidth(float scale) const noexcept { return static_cast<int32_t>(std::lround((line_ ? mm::kBarLineW : mm::kBarChannelW) * scale)); }

int32_t SourceBar::roomFor(int32_t width, float scale) const noexcept {
  const int32_t side = sideWidth(scale) + static_cast<int32_t>(std::lround(kGap * scale));
  return std::max(0, width - (group_ != nullptr ? side : 0) - (master_ != nullptr ? side : 0));
}

int32_t SourceBar::heightFor(int32_t width, int32_t room, int32_t pictures, float scale) {
  if (!mixing()) return names_->heightFor(width);
  const auto px = [&](float v) { return static_cast<int32_t>(std::lround(v * scale)); };
  line_ = room - pictures < px(mm::kBarChannelH + kScrollH);
  const int32_t between = roomFor(width, scale), scroll = cells(between, scale).all > between ? px(kScrollH) : 0;
  if (!line_) most_ = std::min(static_cast<float>(room - pictures - scroll) / scale, mm::kBarChannelMostH);
  channel_ = px(line_ ? mm::kBarLineH : seen());
  return channel_ + scroll;
}

void SourceBar::setHigh(float h) {
  h = std::clamp(h, mm::kBarChannelH, mm::kBarChannelMostH);
  if (std::exchange(high_, h) != h && parent() != nullptr) parent()->invalidateArrange();
}

void SourceBar::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const bool on = mixing();
  const int32_t high = on ? std::min(r.h, channel_) : r.h, gap = pass.px(kGap), side = sideWidth(pass.scale());
  int32_t from = r.x, to = r.right();
  const auto pin = [&](MixerStrip* s, Legend& name, int32_t x) {
    if (name.visible() != (s != nullptr)) name.setVisible(s != nullptr);
    if (s == nullptr) return;
    pass.place(*s, {x, r.y, side, high});
    const IRect head = s->nameRect();
    name.setCells({{0, 0, head.w, head.h}});
    pass.place(name, head);
  };
  pin(group_, *groupName_, from);
  if (group_ != nullptr) from += side + gap;
  pin(master_, *masterName_, to - side);
  if (master_ != nullptr) to -= side + gap;
  const int32_t w = std::max(0, to - from);
  const bool more = on && cells(w, pass.scale()).all > w;
  pass.place(*scroll_, {from, r.y, w, high});
  if (bar_->visible() != more) bar_->setVisible(more);
  if (more) pass.place(*bar_, {from, r.y + high, w, std::max(0, std::min(pass.px(kScrollH), r.h - high))});
  if (reveal_) requestFrame();
}

// The wheel over the names and between the controls: there is only one way to scroll.
bool SourceBar::onPointer(const PointerEvent& e) {
  if (e.type != PointerType::Wheel || !mixing() || (e.mods & mod::kChordMask) != 0) return false;
  const int32_t was = scroll_->scrollX();
  scroll_->scrollTo(was - static_cast<int32_t>(std::lround(48.0f * e.wheel.y * (tree() != nullptr ? tree()->scale() : 1.0f))), 0);
  return scroll_->scrollX() != was;
}

// ---- the edge over it ------------------------------------------------------------------------------------------------------

BarEdge::BarEdge(SourceBar& bar) : Control("mixer-edge"), bar_(bar) {
  setInfo("Mixer Height", "Drag to make the mixer higher or lower; double-click for the default height. Esc while dragging leaves it as it was.");
}

void BarEdge::paint(PaintContext& ctx) {
  if (ctx.res.theme == nullptr || !(drag_ || visualState().hover)) return;
  const IRect r = rect();
  const auto line = std::max(1, static_cast<int32_t>(std::lround(2.0f * (tree() != nullptr ? tree()->scale() : 1.0f))));
  ctx.dl.addRectFilled(IRect{r.x, r.y + (r.h - line) / 2, r.w, line}.toRect(), ctx.res.theme->accent.primary);
}

bool BarEdge::cancel() {
  if (!drag_) return false;
  const float was = drag_->was;
  drag_.reset();
  size(was);
  markDirty();
  return true;
}

bool BarEdge::onKey(const KeyEvent& e) { return e.down && e.key == key::kEscape && cancel(); }

void BarEdge::size(float h) {
  const float was = bar_.high();
  bar_.setHigh(h);
  if (bar_.high() != was && onSizing) onSizing();
}

bool BarEdge::onPointer(const PointerEvent& e) {
  const float s = tree() != nullptr ? tree()->scale() : 1.0f;
  switch (e.type) {
    case PointerType::Down:
      if (e.button != PointerButton::Left) return false;
      drag_.reset();
      if (e.clickCount == 2) size(0.0f);
      else drag_ = Drag{e.pos.y, bar_.seen(), bar_.high()};
      if (!drag_ && onSized) onSized();
      markDirty();
      return true;
    case PointerType::Move:
      if (!drag_) return false;
      // (Not higher than there is room: the mixer would be so in the next larger window, and the edge dead for as much of the way.)
      size(std::min(drag_->high + (drag_->y - e.pos.y) / s, bar_.most()));
      return true;
    case PointerType::Up:
      if (!drag_ || e.button != PointerButton::Left) return false;
      if (bar_.high() != drag_->was && onSized) onSized();
      drag_.reset();
      markDirty();
      return true;
    default: return false;
  }
}

}  // namespace pq::views::visualizer
