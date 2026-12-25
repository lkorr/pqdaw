// CI.1: a device's circuit in its frame or under its track's row (pq/views/project_patch/inline_circuit.h).

#include "pq/views/project_patch/inline_circuit.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "../arrangement/internal.h"
#include "../common/paint.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/racks.h"
#include "pq/ui/controls.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"

namespace pq::views {

using namespace pq::ui;
using project_patch::ProjectPatchView;

namespace {

bool shownInTree(const Widget& w) noexcept {
  if (w.tree() == nullptr) return false;
  for (const Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return true;
}

// Holds the shell's InlineCircuits in the patch slot (draws nothing).
class InlineCircuitsHost : public Widget {
public:
  InlineCircuitsHost(Shell& shell, ProjectPatchView& main) : Widget("inline-circuits") {
    setVisible(false);
    setHittable(false);
    circuits = std::make_unique<InlineCircuits>(shell, main);
  }
  void onFrame(double) override { circuits->dropRetired(); }
  std::unique_ptr<InlineCircuits> circuits;
};

}  // namespace

// --- RowCircuits -------------------------------------------------------------------------------------------------------

// One device: its title strip (name, x) over its circuit.
class RowCircuits::Cell : public Widget {
public:
  Cell(ViewContext& ctx, doc::DeviceId id) : Widget("circuit[" + std::to_string(id.value) + "]"), device(id) {
    setLayout(LayoutKind::Custom);
    view = &add<ProjectPatchView>(ctx, id);
    view->faceVoices = [c = &ctx](doc::DeviceId d, std::string_view path) { return c->faceVoices(d, path); };
    close = &add<Button>("close", "\xC3\x97");
    close->setTooltip("Close this circuit (the circuit key on the selected device closes it too)");
  }
  void arrange(LayoutPass& pass) override {
    const IRect r = rect();
    const int32_t t = std::min(r.h, pass.px(kTitleH)), b = pass.px(kTitleH - 4.0f);
    pass.place(*view, {r.x, r.y + t, r.w, r.h - t});
    pass.place(*close, {r.right() - b - pass.px(2.0f), r.y + pass.px(2.0f), b, b});
  }
  void paint(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    if (th == nullptr) return;
    IRect t = rect();
    t.h = std::min(t.h, ctx.scale.px(kTitleH));
    ctx.dl.addRectFilled(t.toRect(), ui::lerp(th->surface.raised, th->circuit.wireAudio, 0.25f));
    if (ctx.res.uiFonts != nullptr)
      paint::text(ctx, ctx.res.uiFonts->small, t, title, th->text.primary, TextAlign::Left, ctx.scale.px(6.0f), ctx.scale.px(kTitleH));
  }
  doc::DeviceId device;
  std::string title;
  ProjectPatchView* view = nullptr;
  Button* close = nullptr;
};

RowCircuits::RowCircuits(ViewContext& ctx, ArrangementView& arr, doc::TrackId track)
    : Widget("row-circuits[" + std::to_string(track.value) + "]"), ctx_(ctx), arr_(arr), track_(track) {
  setLayout(LayoutKind::Custom);
}

ProjectPatchView& RowCircuits::add(doc::DeviceId device) {
  Cell& c = Widget::add<Cell>(ctx_, device);
  c.close->onClick = [this, device] {
    if (onClose) onClose(device);
  };
  cells_.push_back(&c);
  refresh();
  invalidateArrange();
  return *c.view;
}

std::unique_ptr<Widget> RowCircuits::take(doc::DeviceId device) {
  const auto it = std::find_if(cells_.begin(), cells_.end(), [&](const Cell* c) { return c->device == device; });
  if (it == cells_.end()) return nullptr;
  std::unique_ptr<Widget> w = removeChild(**it);
  cells_.erase(it);
  invalidateArrange();
  markDirty();
  return w;
}

ProjectPatchView* RowCircuits::viewOf(doc::DeviceId device) const noexcept {
  for (const Cell* c : cells_)
    if (c->device == device) return c->view;
  return nullptr;
}

std::vector<doc::DeviceId> RowCircuits::devices() const {
  std::vector<doc::DeviceId> out;
  for (const Cell* c : cells_) out.push_back(c->device);
  return out;
}

void RowCircuits::refresh() {
  for (Cell* c : cells_) {
    const doc::Device* d = ctx_.findDevice(c->device).device;
    std::string name = d != nullptr && !d->name.empty() ? d->name : std::string("Group");
    if (name == c->title) continue;
    c->title = std::move(name);
    c->markDirty();
  }
}

void RowCircuits::arrange(LayoutPass& pass) {
  const IRect r = rect();
  if (cells_.empty()) return;
  const int32_t gap = pass.px(3.0f), n = static_cast<int32_t>(cells_.size());
  const int32_t w = std::max(0, r.w - pass.px(arr_.headerWidth()) - gap);
  const int32_t h = std::max(0, r.h - pass.px(kHandleH));
  for (int32_t i = 0; i < n; ++i) {
    const int32_t x0 = w * i / n, x1 = w * (i + 1) / n - (i + 1 < n ? gap : 0);
    pass.place(*cells_[static_cast<size_t>(i)], {r.x + x0, r.y, std::max(0, x1 - x0), h});
  }
}

void RowCircuits::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const IRect r = rect();
  ctx.dl.addRectFilled(r.toRect(), th->surface.panel);
  // The track's colour down the header column's left edge: the row belongs to the header above it.
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), track_);
  const int32_t hx = r.right() - ctx.scale.px(arr_.headerWidth()), bar = std::max(2, ctx.scale.px(3.0f));
  if (t != nullptr) ctx.dl.addRectFilled(IRect{hx, r.y, bar, r.h}.toRect(), arrangement::rgbOf(t->colour));
  const int32_t hh = ctx.scale.px(kHandleH), line = std::max(1, ctx.scale.px(1.0f));
  ctx.dl.addRectFilled(IRect{r.x, r.bottom() - line, r.w, line}.toRect(), th->arrangement.separator);
  const float cx = 0.5f * static_cast<float>(r.x + hx), cy = static_cast<float>(r.bottom()) - 0.5f * static_cast<float>(hh);
  const float gw = static_cast<float>(ctx.scale.px(16.0f)), gh = static_cast<float>(line);
  ctx.dl.addRectFilled({cx - gw, cy - gh, cx + gw, cy + gh}, th->surface.divider);
}

bool RowCircuits::onHandle(Vec2 p) const noexcept {
  const float s = tree() ? tree()->scale() : 1.0f;
  return rect().contains(p) && p.y >= static_cast<float>(rect().bottom()) - kHandleH * s;
}

bool RowCircuits::onPointer(const PointerEvent& e) {
  const float s = tree() ? tree()->scale() : 1.0f;
  if (e.type == PointerType::Down && e.button == PointerButton::Left && onHandle(e.pos)) {
    dragging_ = true;
    pressY_ = e.pos.y;
    h0_ = static_cast<float>(rect().h) / s;
    return true;
  }
  if (dragging_ && e.type == PointerType::Move) {
    arr_.setRowPanelHeight(track_, std::clamp(h0_ + (e.pos.y - pressY_) / s, kMinH, kMaxH));
    return true;
  }
  if (dragging_ && e.type == PointerType::Up) {
    dragging_ = false;
    return true;
  }
  return e.type == PointerType::Down;  // (not the lanes behind it)
}

Cursor RowCircuits::cursorAt(Vec2 p) const { return dragging_ || onHandle(p) ? Cursor::ResizeNS : Cursor::Arrow; }

// --- InlineCircuits ----------------------------------------------------------------------------------------------------

InlineCircuits::InlineCircuits(Shell& shell, ProjectPatchView& main)
    : shell_(shell), ctx_(shell.context()), main_(main), mode_(shell.context().circuitMode()) {
  storeSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    if (rows_.empty() && (chain() == nullptr || !chain()->circuitShown())) return;
    if (e.kind != doc::StoreEventKind::Reset && (e.changes.paramOnly() || e.changes.flags == doc::kChangeSequence)) return;
    onStore();
  });
  viewSub_ = ctx_.observe([this](uint32_t bits) {
    if ((bits & view_change::kPrefs) == 0 || ctx_.circuitMode() == mode_) return;
    mode_ = ctx_.circuitMode();
    closeAll();
    if (active() && main_.shown()) main_.setShown(false, false);  // the project's circuit gives way to the built-in one
  });
}

InlineCircuits::~InlineCircuits() = default;

bool InlineCircuits::active() const noexcept { return mode_ == CircuitMode::DeviceStrip || mode_ == CircuitMode::TrackRow; }
ArrangementView* InlineCircuits::arrangement() const {
  return dynamic_cast<ArrangementView*>(shell_.slot(ShellSlot::TrackArea).find("arrangement"));
}
DeviceChainView* InlineCircuits::chain() const { return findDeviceChain(shell_); }

RowCircuits* InlineCircuits::rowOf(doc::TrackId track) const noexcept {
  for (RowCircuits* r : rows_)
    if (r->track() == track) return r;
  return nullptr;
}

ProjectPatchView* InlineCircuits::viewOf(doc::DeviceId device) const noexcept {
  for (const RowCircuits* r : rows_)
    if (ProjectPatchView* v = r->viewOf(device)) return v;
  const DeviceChainView* c = chain();
  return c != nullptr ? c->circuitOf(device) : nullptr;
}

bool InlineCircuits::isOpen(doc::DeviceId device) const noexcept {
  for (const RowCircuits* r : rows_)
    if (r->viewOf(device) != nullptr) return true;
  const DeviceChainView* c = chain();
  return c != nullptr && c->circuitOpen(device);
}

doc::DeviceId InlineCircuits::target() const {
  // The circuit being worked in.
  if (const UiTree* t = main_.tree())
    for (const Widget* w = t->focus(); w != nullptr; w = w->parent())
      if (const auto* v = dynamic_cast<const ProjectPatchView*>(w); v != nullptr && v->scope().valid() && isOpen(v->scope())) return v->scope();
  std::vector<doc::DeviceId> order;
  if (const DeviceChainView* c = chain()) {
    if (!c->selection().empty()) return c->selection().back();
    order = c->shownOrder();
  } else {  // SV.1: no Device view: the main path of the track it would show
    const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), ctx_.selectedTrack().valid() ? ctx_.selectedTrack() : ctx_.detailClip().track);
    if (t == nullptr) return {};
    for (const doc::Device* d : doc::mainPath(*ctx_.doc(), *t).blocks) order.push_back(d->id);
  }
  doc::DeviceId first;
  for (const doc::DeviceId id : order) {
    const doc::Device* d = ctx_.findDevice(id).device;
    if (d == nullptr || !doc::isGroupDevice(*d)) continue;
    if (ctx_.isInstrumentGroup(id)) return id;
    if (!first.valid()) first = id;
  }
  return first;
}

void InlineCircuits::toggle() {
  const doc::DeviceId d = target();
  if (!d.valid()) {
    ctx_.setStatus("No device with a circuit on this track: select a device first");
    return;
  }
  if (isOpen(d)) {
    // Open but out of sight (the clip view over the Device view, the mixer over the arrangement): shown, not closed.
    const ProjectPatchView* v = viewOf(d);
    if (v != nullptr && shownInTree(*v)) (void)close(d);
    else (void)openIn(d);
    return;
  }
  // SV.1: without the Device view a return's or the master's circuit is shown in place (openIn): the key hides it again.
  if (chain() == nullptr && main_.shown()) return main_.setShown(false);
  (void)openIn(d);
}

int32_t InlineCircuits::rowIndex(doc::TrackId track) const {
  const ArrangementView* arr = arrangement();
  if (mode_ != CircuitMode::TrackRow || arr == nullptr) return -1;
  const auto rows = arr->rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (rows[i].id == track) return static_cast<int32_t>(i);
  return -1;
}

bool InlineCircuits::open(doc::TrackId track, doc::DeviceId device) {
  if (!device.valid()) {
    if (track.valid() && track != ctx_.selectedTrack()) ctx_.workOnTrack(track);
    device = target();
    if (!device.valid()) {
      ctx_.setStatus("No device with a circuit on this track");
      return false;
    }
  } else if (const doc::DeviceLoc l = doc::findDevice(*ctx_.doc(), device); l.track != nullptr) {
    const doc::DeviceId outer = doc::outermostGroup(l.track->devices, device);
    // (a rack's chain is a group too: the device in it is what has a frame)
    if (outer.valid() && !doc::rackOfChain(*ctx_.doc(), *l.track, outer)) device = outer;
    if (l.track->id != ctx_.selectedTrack()) ctx_.workOnTrack(l.track->id);
  }
  return openIn(device);
}

bool InlineCircuits::openIn(doc::DeviceId device) {
  const doc::DeviceLoc l = doc::findDevice(*ctx_.doc(), device);
  if (l.device == nullptr || l.track == nullptr) return false;
  if (!doc::isGroupDevice(*l.device)) {
    ctx_.setStatus("A block of its own: it has no circuit inside");
    return false;
  }
  const doc::TrackId track = l.track->id;
  ArrangementView* arr = arrangement();
  ProjectPatchView* view = nullptr;
  const int32_t row = rowIndex(track);
  if (row >= 0) {
    if (!shownInTree(*arr)) {
      if (main_.shown()) main_.setShown(false, false);
      if (main_.hideOthers) main_.hideOthers();
    }
    RowCircuits* rc = rowOf(track);
    if (rc == nullptr) {
      auto w = std::make_unique<RowCircuits>(ctx_, *arr, track);
      rc = w.get();
      rc->onClose = [this](doc::DeviceId d) { (void)close(d); };
      rows_.push_back(rc);
      (void)arr->setRowPanel(track, std::move(w), RowCircuits::kHeight);
    }
    view = rc->viewOf(device);
    if (view == nullptr) view = &rc->add(device);
    shell_.tree().layoutNow();
    // The track and its circuit both in view, the row's top first.
    if (const ArrangementView::RowPanel* rp = arr->rowPanel(track)) {
      const int32_t top = arr->rows()[static_cast<size_t>(row)].y, bottom = rp->y + rp->h, h = arr->lanesViewport().h, y = arr->scrollY();
      if (top < y || bottom - top > h) arr->scrollToY(top);
      else if (bottom > y + h) arr->scrollToY(bottom - h);
    }
  } else {
    DeviceChainView* c = chain();
    if (c == nullptr) return main_.openCircuit(track, device);  // SV.1: no frame to open it in: the project's circuit, on it
    ctx_.setDetailVisible(true);
    ctx_.setDetailMode(DetailMode::Device);
    shell_.tree().layoutNow();  // (its width decides the circuit's size and place)
    if (!c->setCircuitOpen(device, true)) {
      ctx_.setStatus("A rack has one circuit per chain: select a device inside it");
      return false;
    }
    view = c->circuitOf(device);
    shell_.tree().layoutNow();
    c->revealDevice(device);
  }
  shell_.tree().layoutNow();
  if (view != nullptr) {
    view->setMeterSource(main_.meterSource());  // its cables glow as the main circuit's
    view->fitAll(false);
    shell_.tree().setFocus(&view->canvas());
  }
  return true;
}

void InlineCircuits::retire(std::unique_ptr<Widget> w) {
  if (w == nullptr) return;
  retired_.push_back(std::move(w));
  if (Widget* host = shell_.slot(ShellSlot::Patch).find("inline-circuits")) host->requestFrame();
}

bool InlineCircuits::close(doc::DeviceId device) {
  bool done = false;
  Widget* focus = nullptr;
  for (size_t i = 0; i < rows_.size() && !done; ++i) {
    RowCircuits* r = rows_[i];
    if (r->viewOf(device) == nullptr) continue;
    retire(r->take(device));
    if (r->devices().empty()) {
      rows_.erase(rows_.begin() + static_cast<ptrdiff_t>(i));
      if (ArrangementView* arr = arrangement()) retire(arr->takeRowPanel(r->track()));
    }
    focus = arrangement();
    done = true;
  }
  if (DeviceChainView* c = chain(); !done && c != nullptr && c->circuitOpen(device)) {
    (void)c->setCircuitOpen(device, false);
    focus = c;
    done = true;
  }
  if (focus != nullptr && shell_.tree().focus() == nullptr) shell_.tree().setFocus(focus);  // (it went with the circuit)
  return done;
}

void InlineCircuits::closeAll() {
  std::vector<doc::DeviceId> ids;
  for (const RowCircuits* r : rows_)
    for (const doc::DeviceId d : r->devices()) ids.push_back(d);
  for (const doc::DeviceId d : ids) (void)close(d);
  if (DeviceChainView* c = chain()) c->closeCircuits();
}

// Devices gone, no longer groups or moved to another track: their circuits close.
void InlineCircuits::onStore() {
  std::vector<doc::DeviceId> gone;
  for (RowCircuits* r : rows_) {
    for (const doc::DeviceId d : r->devices()) {
      const doc::DeviceLoc l = doc::findDevice(*ctx_.doc(), d);
      if (l.device == nullptr || l.track == nullptr || l.track->id != r->track() || !doc::isGroupDevice(*l.device)) gone.push_back(d);
    }
    r->refresh();
    r->markDirty();
  }
  for (const doc::DeviceId d : gone) (void)close(d);
}

InlineCircuits* inlineCircuits(const Shell& shell) {
  auto* h = dynamic_cast<InlineCircuitsHost*>(shell.slot(ShellSlot::Patch).find("inline-circuits"));
  return h != nullptr ? h->circuits.get() : nullptr;
}

void installInlineCircuits(Shell& shell, ProjectPatchView& main) { shell.slot(ShellSlot::Patch).add<InlineCircuitsHost>(shell, main); }

}  // namespace pq::views
