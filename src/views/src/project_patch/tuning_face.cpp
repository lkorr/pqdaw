// BR.tuning-block (user 2026-11-13: "the tuning module to be a physical object paired with every midi channel; it should
// be a very small vertical panel thing labeled 'tuning' … but when you open it up itll show the tuning circle and
// everything that you can zoom into; 12 edo by default, and the correct tones light up etc when the note passes
// through"): a MIDI band's tuning block drawn as a FACE (pq/views/meta/meta_face.h Face), hosted by the canvas like the
// mixer's face. It shows and edits the track's tuning (the named tuning it resolves to: TuningTarget::forTrack).
//
//   closed   a narrow vertical plate: the track's colour on its cap, T-U-N-I-N-G stacked down it in the UI's semibold
//            face (letter-spaced capitals in the accent, a soft glow behind them), the tuning's short label ("12")
//            under them when it fits; its notes socket on the bottom edge, its output on the right edge at the spine.
//            Vector painting only (a few primitives per paint, nothing static to cache), no clock.
//   opened   a ui::UiTree of its own (TuningPanel: a header — TUNING, the tuning's name, an EDO entry, the Wheel
//            button — over the MosCircle) laid out at the canvas's device scale with the theme's fonts
//            resolved at that scale, so it zooms with the canvas and its text stays crisp at every settled zoom (the
//            way TX.panel-faces hosted a device panel: retired/src/views/src/devices/panel_face.cpp). The tree paints
//            into a recorded draw list once per change; the list is replayed into the canvas's each frame, scaled while
//            a zoom settles (Face::prepare lays it out again at the new scale). The canvas routes presses on the
//            header's controls and on the circle to the tree in panel px; the header's empty strip is the block's (a
//            double-click there closes it). Keys and text go to the tree while one of its fields holds the focus.
//   wheel    (BR.tuning-outside, user 2026-11-13: "the wheel view … should just expand/open the wheel up on the same
//            module; keeping the mos circle in its same location, and just expanding out to its left") the Wheel button
//            grows the opened block LEFTWARD by kTuningWheelW: the full wheel's region chart (MosChart), a Scala button and
//            the temperament search in a column left of the circle's, which keeps its size and place (the block's right
//            edge stays put: the model anchors it). The button is the canvas's (ProjectCanvas: a press on it toggles
//            PatchNudge::tuningWheel, which re-lays out and so replaces this face — never from inside the face's own
//            dispatch); the face only draws it (tuningFaceWheelButton). The chart and the circle follow each other as in
//            the popover (mos_wheel.h's shared helpers: focusChartSelection, selectTemperament, findTemperament,
//            readScalaTuning).
//   edits    the circle's and chart's drags and buttons, a typed EDO: TuningEdit (pq/views/mos_wheel/mos_wheel.h) — live while
//            dragging, one undo step per gesture, Esc during a drag cancels it. A document change from elsewhere (undo,
//            the wheel, another track sharing the tuning) is shown at once.
//   automate BR.AO: the hardness slider is a view of the tuning's Generator (its lane spans the MOS and its sister,
//            collapsed – equalized – collapsed, as the slider: arrangement/automation.h paramRange). A right press on the
//            slider offers Show Automation (the Generator lane under this track); with a lane the circle shows the
//            lane's value at the playhead (followed each readout tick while playing, and at every document change), the
//            document's own value untouched. A drag edits that own value (SetTuningParam(MosGenerator)), as every
//            automated control's hand edit does (Record writes the lane while Automation Arm is on).
//   EDO      an equal division of the octave is shown on the circle as its n equal steps: the n-note MOS of its fifth's
//            generator at that region's equalized end (L = s), so 12-EDO — a new track's default — shows its 12
//            degrees and lights them. A drag of the hardness slider then makes it that MOS, as on the wheel.
//   lit      TU.2's CircleNotes for this track only (CircleNotes's `only`): its playback, the computer keyboard and MIDI
//            in while it listens, its clips' auditions. Frames run only while the face is opened AND on screen: a face
//            whose last two repaints were not painted (scrolled away, the view hidden) parks its tree until it is
//            painted again (no idle frames: while the transport plays CircleNotes polls on the readout grid, AQ.3, and
//            only a circle whose notes glow or fade asks for frames).
//
// UI thread only.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>
#include <string>

#include "../common/paint.h"
#include "../mos_wheel/circle_notes.h"
#include "internal.h"
#include "tree_face.h"
#include "pq/ui/atlas.h"
#include "pq/ui/controls.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/tile_atlas.h"
#include "pq/tuning/mos_data.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/mos_wheel/mos_circle.h"
#include "pq/core/automation_curve.h"
#include "pq/tuning/mos_regions.h"
#include "pq/ui/overlay.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/devices/knob_curve_menu.h"
#include "pq/views/mos_wheel/mos_wheel.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;
namespace tu = pq::tuning;

namespace {

// The MOS selection a MOS tuning shows (the region of its notes per period containing its generator, the stored hint
// first; `moreLarge`: one with more large steps than small, where the generator is at the boundary of two), as the
// wheel's chart picks it; nullopt when no region of `c`'s set holds it.
std::optional<MosSelection> selectionOf(const MosCircle& c, const tu::MosParams& m, bool moreLarge = false) {
  const tu::MosRegionSet& rs = c.regionSet();
  const tu::MosRegion* best = nullptr;
  for (const tu::MosRegion& r : rs.regions) {
    if (r.perPeriodSize != m.n || m.generator < r.lowCents || m.generator > r.highCents) continue;
    if (m.region && std::fabs(r.lowCents - m.region->lowCents) < 0.01 && std::fabs(r.highCents - m.region->highCents) < 0.01) {
      best = &r;
      break;
    }
    if (best == nullptr || (moreLarge && best->perPeriodKey.nL < best->perPeriodKey.nS && r.perPeriodKey.nL > r.perPeriodKey.nS)) best = &r;
  }
  if (best == nullptr) return std::nullopt;
  MosSelection s;
  s.key = best->key;
  s.perPeriodKey = best->perPeriodKey;
  s.periodsPerEquave = c.config().periodsPerEquave;
  s.period = c.config().period;
  s.generatorCents = std::clamp(m.generator, best->lowCents, best->highCents);
  s.regionLow = best->lowCents;
  s.regionHigh = best->highCents;
  s.mirror = best->isMirror;
  s.modeRotation = m.rotation >= 0 && m.rotation < best->perPeriodSize ? m.rotation : 0;
  for (int32_t n = 1; n <= c.config().maxEdo; ++n) {  // the generator's EDO identity (the chart's, smallest EDO)
    const double step = s.period / static_cast<double>(n);
    const auto k = static_cast<int32_t>(std::llround(s.generatorCents / step));
    if (std::fabs(static_cast<double>(k) * step - s.generatorCents) < 1e-9) {
      s.edo = MosSelection::Edo{k, n};
      break;
    }
  }
  return s;
}

// An n-EDO of the octave as its n equal steps on the circle: the n-note MOS at the equalized end of its region, the
// generator the step nearest the EDO's fifth that is coprime with n (12: 7\12, 7L 5s at L = s: of the two regions meeting
// there, the one with more large steps, the chromatic scale over the diatonic). nullopt: no such MOS in
// `c`'s regions (n < 2, n past the circle's sizes, another equave).
std::optional<MosSelection> edoSelection(const MosCircle& c, const tu::Edo& e) {
  const auto n = static_cast<int32_t>(e.n());
  if (n < 2 || n > c.config().maxSize || std::fabs(e.equaveCents() - 1200.0) > 1e-6 || c.config().periodsPerEquave != 1) return std::nullopt;
  const auto fifth = static_cast<int32_t>(std::lround(static_cast<double>(n) * std::log2(1.5)));
  for (int32_t d = 0; d < n; ++d)
    for (const int32_t k : {fifth - d, fifth + d}) {
      if (k < 1 || k >= n || std::gcd(k, n) != 1) continue;
      tu::MosParams m;
      m.n = n;
      m.generator = 1200.0 * static_cast<double>(k) / static_cast<double>(n);
      if (std::optional<MosSelection> s = selectionOf(c, m, true)) return s;
    }
  return std::nullopt;
}

// The opened face's widget tree root: the header over the circle (the circle's column, kTuningOpenW wide, at the right);
// BR.tuning-outside: with `wheel`, the wheel's column (its header: Scala, the temperament search; the region chart) left of
// it. Reads and edits the track's tuning.
class TuningPanel final : public ui::Widget {
public:
  static constexpr float kHeaderH = metrics::kTuningHeaderH;
  static constexpr float kLabelW = 96.0f;  // the TUNING label's room at the header's left

  TuningPanel(ViewContext& ctx, doc::TrackId track, bool wheel)
      : Widget("tuning-panel"), ctx_(ctx), track_(track), target_(TuningTarget::forTrack(track)), edit_(ctx, target_) {
    setLayout(ui::LayoutKind::Row);
    if (const doc::TuningDef* d = targetTuning(*ctx_.doc(), target_)) draft_ = *d;
    if (wheel) {
      auto& side = add<ui::Widget>("wheel-side");
      side.setLayout(ui::LayoutKind::Column);
      side.setWidth(ui::Length::fixed(metrics::kTuningWheelW));
      auto& wh = side.add<ui::Widget>("wheel-header");
      wh.setLayout(ui::LayoutKind::Row);
      wh.setHeight(ui::Length::fixed(kHeaderH));
      wh.setPadding({static_cast<int16_t>(kLabelW), 4, 8, 4});
      wh.setGap(4);
      wh.setAlign(ui::Align::Start, ui::Align::Center);
      auto& scala = wh.add<ui::Button>("scala", "Scala\xE2\x80\xA6");
      scala.setSize(ui::Length::fixed(52), ui::Length::fixed(18));
      scala.setFocusable(false);
      scala.setInfo("Scala File", "Imports a Scala scale (.scl) as this track's tuning.");
      scala.onClick = [this] { requestScalaFile(); };
      auto& exp = wh.add<ui::Button>("export-scala", "Export…");
      exp.setSize(ui::Length::fixed(52), ui::Length::fixed(18));
      exp.setFocusable(false);
      exp.setInfo("Export Scala", "Saves this tuning as a Scala scale (.scl) and keyboard mapping (.kbm) beside it.");
      exp.onClick = [this] { exportScalaTuning(ctx_, target_); };
      search_ = &wh.add<ui::TextEdit>("temperament");
      search_->setSize(ui::Length::flex(1), ui::Length::fixed(18));
      search_->setPlaceholder("Temperament\xE2\x80\xA6");
      search_->setInfo("Find Temperament", "Type part of a temperament's name (meantone, porcupine, magic\xE2\x80\xA6) and press "
                                           "Enter: its MOS at the middle of its generator range. Several matches open a short list.");
      search_->onCommit = [this](const std::string& t) {
        std::shared_ptr<bool> alive = alive_;
        if (!t.empty() && !findTemperament(*search_, t, [this, alive](int32_t i) {
              if (*alive) (void)chooseTemperament(i);
            }))
          ctx_.setStatus("Temperament: no name contains \xE2\x80\x9C" + t + "\xE2\x80\x9D");
      };
      auto& box = side.add<ui::Widget>("chart-box");
      box.setLayout(ui::LayoutKind::Column);
      box.setHeight(ui::Length::flex(1));
      box.setPadding({8, 4, 8, 8});
      chart_ = &box.add<MosChart>("chart", configFor(draft_));
      chart_->setHeight(ui::Length::flex(1));
      chart_->setOnChange([this](const std::optional<MosSelection>& s, MosGesture g) { onChart(s, g); });
    }
    auto& col = add<ui::Widget>("circle-side");
    col.setLayout(ui::LayoutKind::Column);
    col.setWidth(ui::Length::fixed(metrics::kTuningOpenW));
    auto& header = col.add<ui::Widget>("header");
    header.setLayout(ui::LayoutKind::Row);
    header.setHeight(ui::Length::fixed(kHeaderH));
    // (left: the TUNING label, at the block's left edge: the wheel's header has it when shown; right: clear of the output
    // socket on the edge)
    header.setPadding({static_cast<int16_t>(wheel ? 8.0f : kLabelW), 4, 10, 4});
    header.setGap(4);
    header.setAlign(ui::Align::Start, ui::Align::Center);
    name_ = &header.add<ui::Label>("name", std::string(), ui::FontRoleId::Small, ui::TextTone::Secondary);
    name_->setWidth(ui::Length::flex(1));
    edo_ = &header.add<ui::TextEdit>("edo");
    edo_->setSize(ui::Length::fixed(34), ui::Length::fixed(18));
    edo_->setPlaceholder("EDO");
    edo_->selectAllOnClick = true;
    edo_->setInfo("EDO", "Type a number of equal divisions of the octave and press Enter: the track's tuning (and every "
                         "track that shares it) retunes at once.");
    edo_->onCommit = [this](const std::string& t) {
      int32_t n = 0;
      if (std::sscanf(t.c_str(), "%d", &n) == 1 && n >= 1 && n <= 9999) (void)chooseEdo(n);
      else showDraft();
    };
    // The canvas takes its presses (TuningFace: tuningFaceWheelButton); the tree draws it and its hover.
    wheel_ = &header.add<ui::Button>("wheel", wheel ? "Circle" : "Wheel");
    wheel_->setSize(ui::Length::fixed(52), ui::Length::fixed(18));
    wheel_->setFocusable(false);
    if (wheel)
      wheel_->setInfo("Circle Only", "Folds the wheel's region chart away: the block is its MOS circle again.");
    else
      wheel_->setInfo("MOS Wheel", "Opens the full MOS wheel here, out to the block's left: the region chart, Scala files, the "
                                   "temperament search. The circle stays where it is.");
    circle_ = &col.add<MosCircle>("circle", configFor(draft_));
    circle_->setHeight(ui::Length::flex(1));
    circle_->setOnChange([this](const std::optional<MosSelection>& s, std::span<const double>, MosGesture g) { onCircle(s, g); });
    circle_->onAudition = [this](double cents) {
      const double hz = draft_.referenceHz * std::exp2(cents / 1200.0);
      ctx_.transport().auditionHz(static_cast<float>(hz), 100.0f, 400.0f);
      circle_->noteOn(CircleNotes::auditionId(0), 0, hz, 0.4);
    };
    circle_->onSliderMenu = [this](Vec2 pos) { return sliderMenu(pos); };
    // MM.2: in MIDI Map mode a press on the slider picks its param (the Generator) for the next controller; it does not
    // move. The marks follow the mode, the pick and the mappings.
    circle_->onSliderPress = [this](Vec2) {
      if (!ctx_.midiMapMode()) return false;
      if (const std::optional<doc::ParamRef> r = generatorRef()) ctx_.setMidiMapTarget(ViewContext::MidiMapTarget{*r, {}});
      return true;
    };
    mapSub_ = ctx_.observe([this](uint32_t bits) {
      if (bits & view_change::kMidiMap) markDirty();
    });
    mapLabel_ = mappingLabel();
    docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
      if (std::string l = mappingLabel(); l != mapLabel_) {  // MM.2: mapped, remapped or unmapped elsewhere
        mapLabel_ = std::move(l);
        markDirty();
      }
      if (applying_) return;
      if (!TuningChip::tuningMayChange(e)) {  // BR.AO: a Generator lane made, edited or removed shows at once
        if (!circle_->dragging() && (chart_ == nullptr || !chart_->dragging()) && automatedGenerator() != shownLaneGen_) showDraft();
        return;
      }
      const doc::TuningDef* d = targetTuning(*ctx_.doc(), target_);
      if (d == nullptr || *d == draft_ || circle_->dragging() || (chart_ != nullptr && chart_->dragging())) return;
      draft_ = *d;
      showDraft();
    });
    showDraft();
  }
  ~TuningPanel() override {
    *alive_ = false;
    edit_.finish();
  }

  MosCircle& circle() const noexcept { return *circle_; }
  ui::TextEdit& edo() const noexcept { return *edo_; }
  MosChart* chart() const noexcept { return chart_; }  // null: not grown to the wheel
  const ui::Button& wheelButton() const noexcept { return *wheel_; }

  // TU.2: what lights the circle — made once the panel is in its tree (a timer asked for outside a tree is dropped).
  void startNotes() {
    if (!notes_ && tree() != nullptr) notes_ = std::make_unique<CircleNotes>(ctx_, target_, *circle_, *this, track_);
  }
  void onTimer(uint32_t id) override {
    if (!notes_ || !notes_->onTimer(id, tree()->now())) return;
    // BR.AO: an automated generator moves the slider as it plays (polled while the transport plays: CircleNotes).
    if (!circle_->dragging() && (chart_ == nullptr || !chart_->dragging()) && automatedGenerator() != shownLaneGen_) showDraft();
  }
  void cancelEdit() { edit_.cancel(); }

  // MM.2: the hardness slider's MIDI Map mark (pq/views/devices/knob_curve_menu.h paintMidiMapMark).
  void paintOver(ui::PaintContext& ctx) override {
    const std::optional<doc::ParamRef> r = generatorRef();
    if (!r || !ctx_.doc()) return;
    const bool mode = ctx_.midiMapMode();
    const doc::ControlMapping* m = doc::findControlMapping(*ctx_.doc(), *r);
    if (!mode && m == nullptr) return;
    const std::optional<ViewContext::MidiMapTarget>& picked = ctx_.midiMapTarget();
    paintMidiMapMark(ctx, circle_->geometry().slider, mode, m, picked && picked->ref == *r);
  }

  void paint(ui::PaintContext& ctx) override {
    if (ctx.res.theme == nullptr) return;
    const ui::Theme& th = *ctx.res.theme;
    const ui::IRect r = rect();
    const float us = ctx.scale.factor;
    const auto hh = static_cast<int32_t>(std::lround(kHeaderH * us));
    ctx.dl.addRectFilled(ui::IRect{r.x, r.y, r.w, hh}.toRect(), th.face.body);
    ctx.dl.addRectFilled(ui::IRect{r.x, r.y + hh - std::max(1, static_cast<int32_t>(us)), r.w, std::max(1, static_cast<int32_t>(us))}.toRect(),
                         th.face.frame);
    // The track's colour, then T U N I N G (letter-spaced capitals in the accent).
    if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), track_)) {
      const float s = std::round(3.0f * us);
      ctx.dl.addRectFilled({static_cast<float>(r.x) + std::round(6.0f * us), static_cast<float>(r.y) + std::round(8.0f * us),
                            static_cast<float>(r.x) + std::round(6.0f * us) + s, static_cast<float>(r.y + hh) - std::round(8.0f * us)},
                           ui::hex(t->colour.rgb));
    }
    if (ctx.res.uiFonts != nullptr && ctx.res.text != nullptr)
      (void)paint::text(ctx, ctx.res.uiFonts->bodyStrong,
                        {r.x + static_cast<int32_t>(std::lround(13.0f * us)), r.y, static_cast<int32_t>(std::lround((kLabelW - 13.0f) * us)), hh},
                        "T U N I N G", th.face.value, ui::TextAlign::Left);
    if (chart_ != nullptr) {  // the wheel's column and the circle's: a rule between them under the header
      const auto lw = std::max(1, static_cast<int32_t>(us));
      const int32_t x = r.x + r.w - static_cast<int32_t>(std::lround(metrics::kTuningOpenW * us));
      ctx.dl.addRectFilled(ui::IRect{x, r.y + hh, lw, r.h - hh}.toRect(), th.face.frame);
    }
  }

private:
  static MosChartConfig configFor(const doc::TuningDef& d) {
    MosChartConfig cfg;
    if (const tu::MosParams* m = d.mos()) {
      cfg.period = m->period;
      cfg.periodsPerEquave = std::max(1, m->periodsPerEquave);
      cfg.octaveStretch = m->octaveStretch;
    }
    if (const tu::Edo* e = d.edo()) cfg.maxSize = std::clamp(static_cast<int32_t>(e->n()), cfg.maxSize, 64);  // its n steps
    return cfg;
  }

  // BR.AO: the hardness slider is a view of the tuning's Generator (the lane spans the MOS and its sister, collapsed –
  // equalized – collapsed, as the slider: automation.h paramRange). Its param; nullopt: not a MOS tuning.
  std::optional<doc::ParamRef> generatorRef() const {
    if (draft_.mos() == nullptr) return std::nullopt;
    const doc::TuningId id = targetTuningId(*ctx_.doc(), target_);
    if (!id.valid()) return std::nullopt;
    return doc::ParamRef::tuning(doc::ParamKind::MosGenerator, id);
  }
  // The Generator lane's value at the playhead (nullopt: no lane, or an empty one).
  std::optional<double> automatedGenerator() const {
    const std::optional<doc::ParamRef> r = generatorRef();
    if (!r) return std::nullopt;
    const LaneLookup l = findAutomationLane(*ctx_.doc(), *r);
    if (l.lane == nullptr || l.lane->points.empty()) return std::nullopt;
    const tu::MosParams* m = draft_.mos();
    return evalAutomation(std::span<const doc::Breakpoint>(l.lane->points), static_cast<double>(ctx_.transport().playhead().tick),
                          m->generator);
  }
  // MM.2: the slider's mapping's source ("CC 21"; empty: none).
  std::string mappingLabel() const {
    const std::optional<doc::ParamRef> r = generatorRef();
    const doc::ControlMapping* m = r && ctx_.doc() ? doc::findControlMapping(*ctx_.doc(), *r) : nullptr;
    return m != nullptr ? doc::controlSourceLabel(*m) : std::string();
  }
  // A right press on the slider: Show Automation (the Generator lane under this track).
  bool sliderMenu(Vec2 pos) {
    const std::optional<doc::ParamRef> r = generatorRef();
    if (!r) return false;
    ViewContext* ctx = &ctx_;
    const doc::TrackId track = track_;
    const doc::ParamRef ref = *r;
    std::vector<ui::MenuItem> items;
    items.push_back(ui::MenuItem::item("Show Automation", [ctx, track, ref] { ctx->showAutomation(track, ref); }));
    appendMidiLearnItems(items, ctx_, ref);  // MM.1: the hardness slider maps (as the generator)
    (void)ui::openContextMenu(*circle_, pos, std::move(items));
    return true;
  }

  // The circle, the name and the EDO entry from the draft (no document change). BR.AO: an automated Generator shows
  // the lane's value at the playhead (the slider follows the automation as it plays).
  void showDraft() {
    doc::TuningDef shown = draft_;
    shownLaneGen_ = automatedGenerator();
    if (shownLaneGen_)
      if (auto* m = std::get_if<tu::MosParams>(&shown.system)) tu::setMosGenerator(*m, *shownLaneGen_);
    MosChartConfig cfg = configFor(shown);
    if (const tu::MosParams* m = shown.mos()) cfg.maxSize = std::max(circle_->config().maxSize, std::clamp(m->n, 2, 64));
    else cfg.maxSize = std::max(cfg.maxSize, circle_->config().maxSize);  // (regions only grow: a size once shown stays)
    circle_->setConfig(cfg);
    if (const tu::MosParams* m = shown.mos()) {
      circle_->setSelection(selectionOf(*circle_, *m));
      circle_->setModmos(m->modmos);
      edo_->setText({});
    } else if (const tu::Edo* e = draft_.edo()) {
      circle_->setSelection(edoSelection(*circle_, *e));
      circle_->setModmos({});
      edo_->setText(std::to_string(e->n()));
    } else {
      circle_->setSelection(std::nullopt);
      circle_->setModmos({});
      edo_->setText({});
    }
    syncChart();
    std::string name;
    const doc::Project& p = *ctx_.doc();
    if (const doc::TuningSlot* s = doc::findTuning(p, targetTuningId(p, target_))) name = s->name;
    const std::string sum = tuningSummary(draft_);
    name_->setText(name.empty() ? sum : name + " \xC2\xB7 " + sum);
    markDirty();
  }

  bool apply(doc::TuningDef def, MosGesture g, std::string_view label) {
    applying_ = true;
    const bool ok = edit_.apply(def, g, label).ok();
    applying_ = false;
    if (ok) draft_ = std::move(def);
    return ok;
  }

  // The chart shows what the circle does (its sizes, the selected region; zoomed to it, its row scrolled into view a few
  // rows down).
  void syncChart() {
    if (chart_ == nullptr) return;
    if (!(chart_->config() == circle_->config())) chart_->setConfig(circle_->config());
    if (const std::optional<MosSelection>& sel = circle_->selection();
        sel && chart_->select(sel->perPeriodKey, sel->generatorCents, sel->modeRotation)) {
      focusChartSelection(*chart_);
      chart_->setFirstSize(std::max(2, sel->notesPerPeriod() - 4));
    } else {
      chart_->clearSelection();
    }
  }

  void cancelToDocument() {  // the drag's gesture is undone: show the document again
    edit_.cancel();
    if (const doc::TuningDef* d = targetTuning(*ctx_.doc(), target_)) draft_ = *d;
    showDraft();
  }

  // A click or drag in the wheel's chart: the circle takes its MOS, the track's tuning follows.
  void onChart(const std::optional<MosSelection>& sel, MosGesture g) {
    if (g == MosGesture::Cancel) {
      cancelToDocument();
      return;
    }
    circle_->setSelection(sel);
    if (!sel) return;  // nothing selected: the track keeps its tuning
    fromCircle(g);
  }

  void onCircle(const std::optional<MosSelection>& sel, MosGesture g) {
    if (g == MosGesture::Cancel) {
      cancelToDocument();
      return;
    }
    if (!sel) return;
    if (chart_ != nullptr) (void)chart_->select(sel->perPeriodKey, sel->generatorCents, sel->modeRotation);
    fromCircle(g);
  }

  // The circle's MOS as the track's tuning (live while dragging, one undo step at the commit).
  void fromCircle(MosGesture g) {
    const std::optional<tu::MosParams> p = circle_->params();
    if (!p) return;
    doc::TuningDef d;
    d.system = *p;
    d.referenceHz = draft_.referenceHz;
    (void)apply(std::move(d), g, "Change Tuning");
    if (g == MosGesture::Commit) showDraft();
  }

  bool chooseEdo(int32_t n) {
    Result<tu::Edo> e = Error{ErrorCode::InvalidArgument, "", {}};
    const tu::Edo* old = draft_.edo();
    if (old && old->equaveRatio()) e = tu::Edo::make(static_cast<uint32_t>(n), *old->equaveRatio());
    else if (old) e = tu::Edo::makeCents(static_cast<uint32_t>(n), old->equaveCents());
    else e = tu::Edo::make(static_cast<uint32_t>(n));
    if (!e) return false;
    doc::TuningDef d;
    d.system = *e;
    d.referenceHz = draft_.referenceHz;
    const bool ok = apply(std::move(d), MosGesture::Commit, "Change Tuning");
    showDraft();
    return ok;
  }

  bool chooseTemperament(int32_t index) {
    if (chart_ == nullptr || !selectTemperament(ctx_, *chart_, *circle_, index)) {
      showDraft();
      return false;
    }
    search_->setText(std::string(tu::temperaments()[static_cast<size_t>(index)].name));
    fromCircle(MosGesture::Commit);
    return true;
  }

  void requestScalaFile() {
    FileDialogs* d = ctx_.fileDialogs();
    if (d == nullptr) {
      ctx_.setStatus("Scala: no file dialog available");
      return;
    }
    // The dialog may answer after the block closed (a re-layout replaced this face): the token says whether we exist.
    std::shared_ptr<bool> alive = alive_;
    d->chooseScalaFile([this, alive](std::string path) {
      if (!*alive || path.empty()) return;
      Result<doc::TuningDef> def = readScalaTuning(ctx_, path, draft_.referenceHz);
      if (!def) return;
      (void)apply(std::move(*def), MosGesture::Commit, "Change Tuning");
      showDraft();
    });
  }

  ViewContext& ctx_;
  doc::TrackId track_;
  TuningTarget target_;
  doc::TuningDef draft_;
  TuningEdit edit_;
  MosCircle* circle_ = nullptr;
  MosChart* chart_ = nullptr;        // BR.tuning-outside: the wheel's (null: the circle alone)
  ui::TextEdit* search_ = nullptr;   // … its temperament search
  ui::Label* name_ = nullptr;
  ui::TextEdit* edo_ = nullptr;
  ui::Button* wheel_ = nullptr;
  std::unique_ptr<CircleNotes> notes_;
  std::optional<double> shownLaneGen_;  // BR.AO: the lane value the circle shows (nullopt: the document's)
  ViewContext::Subscription docSub_;
  ViewContext::Subscription mapSub_;  // MM.2: view_change::kMidiMap
  std::string mapLabel_;              // MM.2: mappingLabel() as last painted
  bool applying_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);  // false once destroyed (late dialog / menu callbacks)
};

// GL.2: the hosting (closed plate, opened tree, scale, parking) is TreeFace's (tree_face.h), shared with the groove block.
class TuningFace final : public TreeFace {
public:
  TuningFace(ViewContext& ctx, doc::TrackId track, bool open, bool wheel, Vec2 size) : TreeFace(ctx, track, open, size) {
    if (open_) tuning_ = &emplacePanel<TuningPanel>(ctx, track, wheel);
  }

  TuningPanel* panel() const noexcept { return tuning_; }
  // The Wheel button's rect (world units from the block's top-left; none: closed, not laid out yet).
  std::optional<Rect> wheelButton() const noexcept { return tuning_ != nullptr ? worldRectOf(tuning_->wheelButton()) : std::nullopt; }

protected:
  bool frameWidget(const ui::Widget& w) const override {
    // The headers' empty strips and the TUNING label are the block's (a double-click there closes it).
    for (const std::string_view n : {"header", "name", "wheel-header", "wheel-side", "chart-box", "circle-side"})
      if (w.name() == n) return true;
    return false;
  }
  bool wheelToTree(Vec2 pos) const override {
    // Over the wheel's chart, the chart's (it zooms its cents, Shift scrolls its rows, Ctrl scales them: as in the
    // popover); elsewhere the canvas's (it pans and zooms).
    const MosChart* chart = tuning_ != nullptr ? tuning_->chart() : nullptr;
    return chart != nullptr && chart->rect().contains(pos);
  }
  void startClocks() override {
    if (tuning_ != nullptr) tuning_->startNotes();
  }
  void describeBlock(std::string& title, std::string& body) const override {
    title = "Tuning";
    body = open_ ? "The track's tuning on the MOS circle: drag its slider (collapsed \xE2\x80\x93 equalized \xE2\x80\x93 collapsed, through the MOS "
                   "and its sister), step through its modes, type an EDO; Wheel "
                   "opens the region chart beside it. Its degrees light as the track's notes sound. Double-click the header "
                   "to close it."
                 : "The track's tuning: its notes pass through here to the instrument. Double-click to open its MOS circle.";
  }
  // The closed plate: the track's colour on its cap, T-U-N-I-N-G down it, the tuning's short label under them.
  void paintClosed(ui::FacePainter& p, const ui::Theme& th) override {
    const float W = size_.x;
    const float ly = paintPlate(p, th, "TUNING");
    // Under them (clear of the notes plug on the bottom edge) its tuning's shortest label when it fits ("12", "31").
    const ui::PaintResources* res = hostResources();
    ui::FacePainter q = p.at(p.transform());
    q.setText(res != nullptr ? res->text : nullptr, 1);
    const doc::Project& pr = *ctx_.doc();
    if (doc::findTrackPtr(pr, track_) != nullptr)
      if (const doc::TuningDef* d = targetTuning(pr, TuningTarget::forTrack(track_))) {
        const std::string str = compactTuningLabel(*d);
        if (str.size() <= 3) q.text({W * 0.5f, ly + 1.5f}, str, 5.5f, th.face.ink);
      }
  }

private:
  TuningPanel* tuning_ = nullptr;
};

}  // namespace

// BR.tuning-outside: an opened block wider than the circle's column is grown to the wheel (the model's only reason).
bool tuningWheelShown(const Node& n) noexcept { return n.kind == NodeKind::Tuning && n.expanded && n.w > metrics::kTuningOpenW + 0.5f; }

std::string tuningFacePath(const Node& n) {
  return std::string(kTuningFacePrefix) + (!n.expanded ? "closed" : tuningWheelShown(n) ? "wheel" : "open");
}

std::unique_ptr<Face> makeTuningFace(ProjectPatchView& view, const ProjectPatch& pp, const Node& n) {
  if (n.kind != NodeKind::Tuning || n.band >= pp.bands.size()) return nullptr;
  return std::make_unique<TuningFace>(view.context(), pp.bands[n.band].track, n.expanded, tuningWheelShown(n), Vec2{n.w, n.h});
}

std::optional<Rect> tuningFaceWheelButton(const Face& f) {
  const auto* t = dynamic_cast<const TuningFace*>(&f);
  return t != nullptr ? t->wheelButton() : std::nullopt;
}

MosChart* tuningFaceChart(Face& f) {
  auto* t = dynamic_cast<TuningFace*>(&f);
  return t != nullptr && t->panel() != nullptr && t->layoutScale() > 0.0f ? t->panel()->chart() : nullptr;
}

MosCircle* tuningFaceCircle(Face& f) {
  auto* t = dynamic_cast<TuningFace*>(&f);
  return t != nullptr && t->panel() != nullptr && t->layoutScale() > 0.0f ? &t->panel()->circle() : nullptr;
}

ui::TextEdit* tuningFaceEdo(Face& f) {
  auto* t = dynamic_cast<TuningFace*>(&f);
  return t != nullptr && t->panel() != nullptr && t->layoutScale() > 0.0f ? &t->panel()->edo() : nullptr;
}

}  // namespace pq::views::project_patch
