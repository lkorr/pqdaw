// MM.1 (docs/plans/BR16.md "MM.1"; pq/document/model.h "Control mappings"): the MIDI MAPPING LIST — while MIDI Map mode
// is on, a floating window at the right of the main window lists every mapping (Ableton's browser-side list): its
// source ("CC 21 · ch 2", the port), its target ("Basic Synth: Release", "Keys: Volume", "5L 7s: Generator"), its range
// Min / Max (in the param's position, 0 … 100 %: drag or type), its takeover (Pickup / Value Scaling / None) and
// encoding (Absolute / Relative ±, Relative 64) as buttons that cycle, and ✕ removing it. Every edit is one undo step
// (SetControlMapping / RemoveControlMapping); a row of the picked control is highlighted. It closes with the mode; the
// rest of the window stays live (no outside-click dismiss, no focus taken), so controls are picked while it is open.
// UI thread only.

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../common/paint.h"
#include "pq/document/commands.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace {

using ui::Length;

constexpr float kListW = 440.0f, kRowH = 22.0f, kHeadH = 24.0f;
constexpr uint32_t kMaxRows = 24;  // the window's height grows to this many rows (more: the last row says how many)

const char* takeoverName(doc::ControlTakeover t) {
  switch (t) {
    case doc::ControlTakeover::Pickup: return "Pickup";
    case doc::ControlTakeover::Scale: return "Scale";
    case doc::ControlTakeover::None: return "None";
  }
  return "";
}
const char* encodingName(doc::ControlEncoding e) {
  switch (e) {
    case doc::ControlEncoding::Absolute: return "Abs";
    case doc::ControlEncoding::TwosComplement: return "Rel \xC2\xB1";
    case doc::ControlEncoding::BinaryOffset: return "Rel 64";
  }
  return "";
}

class MidiMapList final : public ui::Widget {
public:
  explicit MidiMapList(ViewContext& ctx) : Widget("midi-map-list"), ctx_(ctx) {
    setLayout(ui::LayoutKind::Column);
    setPadding({6, 4, 6, 6});
    setGap(2);
    rebuild();
    // (Deferred to the next frame: an edit's dispatch comes from inside one of the rows' own callbacks.)
    docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) {
      stale_ = true;
      requestFrame();
    });
    viewSub_ = ctx_.observe([this](uint32_t bits) {
      if (bits & view_change::kMidiMap) markDirty();  // the picked row
    });
  }

  void onFrame(double /*now*/) override {
    if (stale_) rebuild();
  }

  ui::ISize contentExtent(ui::ISize /*viewport*/) const override {
    const auto rows = static_cast<float>(std::min<size_t>(std::max<size_t>(rows_, 1), kMaxRows));
    const float s = tree() != nullptr ? tree()->uiScale().factor : 1.0f;
    return {static_cast<int32_t>(std::lround(kListW * s)), static_cast<int32_t>(std::lround((kHeadH + 10.0f + rows * (kRowH + 2.0f)) * s))};
  }

  void paint(ui::PaintContext& ctx) override {
    const ui::Theme* th = ctx.res.theme;
    if (th == nullptr) return;
    paint::box(ctx.dl, rect(), ctx.scale.exact(4.0f), th->surface.panel, th->surface.divider);
    // The picked control's row: an accent bar at its left.
    const std::optional<ViewContext::MidiMapTarget>& picked = ctx_.midiMapTarget();
    if (!picked) return;
    for (size_t i = 0; i < rowTargets_.size(); ++i)
      if (rowTargets_[i] == picked->ref && i + 1 < childCount()) {
        const ui::IRect r = child(i + 1).rect();
        ctx.dl.addRectFilled(ui::IRect{r.x - ctx.scale.px(4.0f), r.y, ctx.scale.px(2.0f), r.h}.toRect(), th->accent.focus);
      }
  }

  ui::InfoText info() const override {
    return {"MIDI Mappings", "Every MIDI mapping of the project: the controller, the parameter it moves, the range it sweeps "
                             "(Min / Max, in the parameter's travel), its takeover (Pickup waits for the controller to "
                             "reach the value; Scale moves toward it; None jumps) and encoding (absolute, or a relative "
                             "encoder's steps). ✕ removes one. Ctrl+M or the MIDI switch ends MIDI Map mode."};
  }

private:
  // The rows from the document (a full rebuild: a handful of rows, on a document change only).
  void rebuild() {
    stale_ = false;
    clearChildren();
    rowTargets_.clear();
    const doc::Snapshot& d = ctx_.doc();
    const doc::ControlMappingList& v = d ? doc::controlMappingsOf(*d) : doc::ControlMappingList{};
    rows_ = v.size();
    auto& head = add<ui::Label>("title", v.empty() ? "MIDI Mappings \xE2\x80\x94 click a control, move a controller"
                                                   : "MIDI Mappings (" + std::to_string(v.size()) + ")",
                                ui::FontRoleId::BodyStrong, ui::TextTone::Primary);
    head.setHeight(Length::fixed(kHeadH));
    for (size_t i = 0; i < v.size() && i < kMaxRows; ++i) row(v[i], i);
    if (v.size() > kMaxRows)
      add<ui::Label>("more", "+ " + std::to_string(v.size() - kMaxRows) + " more", ui::FontRoleId::Small).setHeight(Length::fixed(kRowH));
    invalidateArrange();
    markDirty();
  }

  void row(const doc::ControlMapping& m, size_t i) {
    rowTargets_.push_back(m.target);
    auto& r = add<ui::Widget>("row[" + std::to_string(i) + "]");
    r.setLayout(ui::LayoutKind::Row);
    r.setHeight(Length::fixed(kRowH));
    r.setGap(4);
    r.setAlign(ui::Align::Start, ui::Align::Center);
    std::string src = doc::controlSourceLabel(m);
    if (!m.port.empty()) src += " \xC2\xB7 " + m.port;
    r.add<ui::Label>("source", src, ui::FontRoleId::Small, ui::TextTone::Primary).setWidth(Length::fixed(92));
    r.add<ui::Label>("target", ctx_.mappingTargetName(m), ui::FontRoleId::Small).setWidth(Length::flex(1));
    const doc::ParamRef ref = m.target;
    ViewContext* c = &ctx_;
    // Edits re-read the mapping (the list may be a frame behind the document) and replace it: one undo step.
    auto edit = [c, ref](auto change) {
      const doc::ControlMapping* cur = doc::findControlMapping(*c->doc(), ref);
      if (cur == nullptr) return;
      doc::ControlMapping n = *cur;
      change(n);
      if (n == *cur) return;
      if (Status s = c->store().dispatch(doc::SetControlMapping{n}); !s) c->setStatus("MIDI Map: " + s.error().message);
    };
    auto box = [&](const char* name, double v, bool isMin) {
      ui::ValueSpec s;
      s.min = 0.0;
      s.max = 100.0;
      s.def = isMin ? 0.0 : 100.0;
      s.decimals = 0;
      s.unit = "%";
      auto& b = r.add<ui::DragBox>(name, s);
      b.setWidth(Length::fixed(44));
      b.setValue(v * 100.0);
      b.setInfo(isMin ? "Mapping Min" : "Mapping Max",
                "Where the controller's lowest (Min) or highest (Max) value puts the parameter, in its travel. Max below Min "
                "inverts the controller.");
      ui::DragBox* bp = &b;
      b.onGestureEnd = [edit, bp, isMin] {
        const double x = std::clamp(bp->value() / 100.0, 0.0, 1.0);
        edit([x, isMin](doc::ControlMapping& n) { (isMin ? n.min : n.max) = x; });
      };
    };
    box("min", m.min, true);
    box("max", m.max, false);
    auto& t = r.add<ui::Button>("takeover", takeoverName(m.takeover));
    t.setWidth(Length::fixed(52));
    t.setInfo("Takeover", "Pickup: the parameter waits until the controller reaches it. Scale: it moves toward the "
                          "controller until they meet (Value Scaling). None: it jumps. Click: the next one.");
    t.onClick = [edit] {
      edit([](doc::ControlMapping& n) { n.takeover = static_cast<doc::ControlTakeover>((static_cast<int>(n.takeover) + 1) % 3); });
    };
    auto& e = r.add<ui::Button>("encoding", encodingName(m.encoding));
    e.setWidth(Length::fixed(48));
    e.setEnabled(m.source == doc::ControlSourceKind::Cc);
    e.setInfo("Encoding", "Absolute: the controller's value is the position. Relative ±: an endless encoder's steps (1 … 63 up, "
                          "127 … 65 down). Relative 64: steps around 64. A relative encoder is detected when it is learnt.");
    e.onClick = [edit] {
      edit([](doc::ControlMapping& n) { n.encoding = static_cast<doc::ControlEncoding>((static_cast<int>(n.encoding) + 1) % 3); });
    };
    auto& x = r.add<ui::Button>("remove", "\xE2\x9C\x95");
    x.setWidth(Length::fixed(20));
    x.setInfo("Remove Mapping", "Removes this MIDI mapping (one undo step).");
    x.onClick = [c, ref] {
      if (doc::findControlMapping(*c->doc(), ref) != nullptr) (void)c->store().dispatch(doc::RemoveControlMapping{ref});
    };
  }

  ViewContext& ctx_;
  bool stale_ = false;
  size_t rows_ = 0;
  std::vector<doc::ParamRef> rowTargets_;
  ViewContext::Subscription docSub_;
  ViewContext::Subscription viewSub_;
};

// Opens the list with MIDI Map mode, closes it with the mode (a hidden widget in the detail slot owns the hookup).
class MidiMapListHost final : public ui::Widget {
public:
  explicit MidiMapListHost(Shell& shell) : Widget("midi-map-list-host"), ctx_(shell.context()), layer_(&shell.overlay()) {
    setVisible(false);
    sub_ = ctx_.observe([this](uint32_t bits) {
      if (bits & view_change::kMidiMap) sync();
    });
  }
  ~MidiMapListHost() override {
    if (open_ != nullptr && layer_->isOpen(*open_)) layer_->close(*open_);
  }

private:
  void sync() {
    const bool want = ctx_.midiMapMode();
    if (want && open_ == nullptr) {
      ui::OverlayOptions o;
      const ui::IRect lr = layer_->rect();
      const float s = layer_->tree() != nullptr ? layer_->tree()->uiScale().factor : 1.0f;
      o.anchor = {lr.right() - static_cast<int32_t>(std::lround((kListW + 12.0f) * s)), lr.y + static_cast<int32_t>(std::lround(64.0f * s)), 1, 1};
      o.placement = ui::Placement::Free;
      o.dismissOnOutsideClick = false;
      o.takeFocus = false;
      o.onClosed = [this] { open_ = nullptr; };
      open_ = &layer_->open(std::make_unique<MidiMapList>(ctx_), std::move(o));
    } else if (!want && open_ != nullptr) {
      ui::Widget* w = open_;
      open_ = nullptr;
      layer_->close(*w);
    }
  }

  ViewContext& ctx_;
  ui::OverlayLayer* layer_;
  ui::Widget* open_ = nullptr;
  ViewContext::Subscription sub_;
};

}  // namespace

void installMidiMapList(Shell& shell) { shell.slot(ShellSlot::ClipDetail).add<MidiMapListHost>(shell); }

ui::Widget* midiMapList(Shell& shell) {
  ui::OverlayLayer& o = shell.overlay();
  for (size_t i = 0; i < o.childCount(); ++i)
    if (o.child(i).name() == "midi-map-list") return &o.child(i);
  return nullptr;
}

}  // namespace pq::views
