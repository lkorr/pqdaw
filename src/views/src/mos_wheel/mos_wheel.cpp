// MOS wheel popover and tuning chip (T3.14). See pq/views/mos_wheel/mos_wheel.h.

#include "pq/views/mos_wheel/mos_wheel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <sstream>

#include "../common/paint.h"
#include "circle_notes.h"
#include "ji_pane.h"
#include "tuning_ring.h"
#include "pq/tuning/mos_data.h"
#include "pq/tuning/scala.h"
#include "pq/ui/overlay.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/library_files.h"
#include "pq/document/scala_export.h"
#include "pq/document/pitch_resolve.h"
#include "pq/views/tunings/tunings_panel.h"
#include "pq/core/automation_curve.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/devices/knob_curve_menu.h"

namespace pq::views {

using namespace pq::ui;
namespace tu = pq::tuning;

// --- helpers -------------------------------------------------------------------------------------------------------

namespace {

const doc::NoteClip* findClip(const doc::Project& p, const doc::ClipRef& ref, std::optional<doc::TrackPath>& path) {
  path = doc::findTrack(p, ref.track);
  if (!path) return nullptr;
  const doc::Track& t = doc::trackAt(p, *path);
  const int32_t i = doc::findClipIndex(t, ref.clip);
  return i >= 0 ? t.clips[static_cast<size_t>(i)].clip.get() : nullptr;
}

std::string quoted(std::string_view s) { return "\xE2\x80\x9C" + std::string(s) + "\xE2\x80\x9D"; }

}  // namespace

doc::TuningId targetTuningId(const doc::Project& p, const TuningTarget& t) {
  switch (t.kind) {
    case TuningTarget::Kind::Clip: {
      std::optional<doc::TrackPath> path;
      const doc::NoteClip* c = findClip(p, t.clip, path);
      return c ? doc::effectiveTuningRef(p, *path, c).main : doc::TuningId{};
    }
    case TuningTarget::Kind::Track: {
      const std::optional<doc::TrackPath> path = doc::findTrack(p, t.track);
      return path ? doc::effectiveTuningRef(p, *path, nullptr).main : doc::TuningId{};
    }
    case TuningTarget::Kind::Main: return doc::findTuning(p, t.main) ? t.main : doc::TuningId{};
    case TuningTarget::Kind::Project: return p.defaultTuning;
  }
  return {};
}

const doc::TuningDef* targetTuning(const doc::Project& p, const TuningTarget& t) {
  const doc::TuningSlot* slot = doc::findTuning(p, targetTuningId(p, t));
  return slot ? &slot->def : nullptr;
}

doc::Command tuningCommand(const doc::Project& p, const TuningTarget& t, doc::TuningDef def) {
  return doc::SetTuningDef{targetTuningId(p, t), std::move(def)};
}

std::string tuningTargetLabel(const doc::Project& p, const TuningTarget& t) {
  const doc::TuningSlot* slot = doc::findTuning(p, targetTuningId(p, t));
  const std::string_view name = slot ? std::string_view(slot->name) : std::string_view("?");
  switch (t.kind) {
    case TuningTarget::Kind::Clip: {
      std::optional<doc::TrackPath> path;
      const doc::NoteClip* c = findClip(p, t.clip, path);
      return "Clip " + quoted(c && !c->name.empty() ? std::string_view(c->name) : std::string_view("MIDI Clip")) +
             " \xC2\xB7 " + std::string(name);
    }
    case TuningTarget::Kind::Track: {
      const doc::Track* tr = doc::findTrackPtr(p, t.track);
      return "Track " + quoted(tr ? std::string_view(tr->name) : std::string_view("?")) + " \xC2\xB7 " + std::string(name);
    }
    case TuningTarget::Kind::Main: return "Main tuning " + quoted(name);
    case TuningTarget::Kind::Project: return "Project default \xC2\xB7 " + std::string(name);
  }
  return {};
}

std::string tuningSummary(const doc::TuningDef& def) {
  char buf[96];
  if (const tu::Edo* e = def.edo()) {
    const auto r = e->equaveRatio();
    if (r && *r == tu::Rational{2}) {
      std::snprintf(buf, sizeof buf, "%u-EDO", e->n());
    } else {
      std::snprintf(buf, sizeof buf, "%u-ED %.2f\xC2\xA2", e->n(), e->equaveCents());
    }
    return buf;
  }
  if (const tu::MosParams* m = def.mos()) {
    // The family from the step counts (largest / smallest step classes of the unrotated scale).
    const tu::RegionHint hint = m->region.value_or(tu::RegionHint{});
    const tu::MosScale sc = tu::buildMosScale(m->generator, m->n, m->period, m->region ? &hint : nullptr);
    int32_t nL = 0, nS = 0;
    for (double st : sc.steps) (std::fabs(st - sc.L) < 0.005 ? nL : nS) += 1;
    if (sc.L == sc.s) nS = 0, nL = m->n;
    const int32_t reps = std::max(1, m->periodsPerEquave);
    std::string s = tu::mosDisplayLabel({nL * reps, nS * reps});
    std::snprintf(buf, sizeof buf, " \xC2\xB7 %.2f\xC2\xA2", m->generator);
    s += buf;
    // L18: the circle header's numbering (genchain / brightness order, "Mode 3"), not the step rotation.
    if (m->rotation != 0)
      if (const auto gmn = tu::computeGmn(m->generator, m->n, m->rotation, m->period, m->region ? &hint : nullptr))
        s += " \xC2\xB7 " + tu::gmnLabel(*gmn);
    if (tu::hasModmos(m->modmos)) s += " \xC2\xB7 MODMOS";
    return s;
  }
  if (const doc::ScaleDef* sd = def.scale()) {
    std::string d = sd->scale.descriptionUtf8();
    if (d.empty()) d = std::to_string(sd->scale.pitches.size()) + "-note scale";
    return sd->recipe ? d : "Scala: " + d;
  }
  return "Tuning";
}

TuningTarget defaultTuningTarget(const ViewContext& ctx) {
  const doc::ClipRef& c = ctx.detailClip();
  if (c.clip.valid()) {
    std::optional<doc::TrackPath> path;
    if (findClip(*ctx.doc(), c, path)) return TuningTarget::forClip(c);
  }
  return TuningTarget::forProject();
}

// --- choosing (TU.3) -----------------------------------------------------------------------------------------------

namespace {

std::optional<doc::Command> assignCommand(const TuningTarget& t, doc::TuningId id) {
  const doc::TuningAssignment a = id.valid() ? doc::TuningAssignment::mainTuning(id) : doc::TuningAssignment::inherit();
  switch (t.kind) {
    case TuningTarget::Kind::Clip: return doc::Command{doc::SetClipTuning{t.clip, a}};
    case TuningTarget::Kind::Track: return doc::Command{doc::SetTrackTuning{t.track, a}};
    case TuningTarget::Kind::Project:
      if (id.valid()) return doc::Command{doc::SetDefaultTuning{id}};
      break;
    case TuningTarget::Kind::Main: break;
  }
  return std::nullopt;
}

// The target's own assignment: the clip's / track's (invalid: Inherit), the project's default; nullopt for a main tuning
// or a target that is gone.
std::optional<doc::TuningId> assignedTuning(const doc::Project& p, const TuningTarget& t) {
  auto idOf = [](const doc::TuningAssignment& a) { return a.mode == doc::TuningMode::Main ? a.main : doc::TuningId{}; };
  switch (t.kind) {
    case TuningTarget::Kind::Clip: {
      std::optional<doc::TrackPath> path;
      if (const doc::NoteClip* c = findClip(p, t.clip, path)) return idOf(c->tuning);
      return std::nullopt;
    }
    case TuningTarget::Kind::Track:
      if (const doc::Track* tr = doc::findTrackPtr(p, t.track)) return idOf(tr->tuning);
      return std::nullopt;
    case TuningTarget::Kind::Project: return p.defaultTuning;
    case TuningTarget::Kind::Main: break;
  }
  return std::nullopt;
}

std::string titleOf(std::string_view what, const Error& e) { return std::string(what) + ": " + e.message; }

}  // namespace

Status assignTuning(ViewContext& ctx, const TuningTarget& target, doc::TuningId id) {
  const std::optional<doc::Command> c = assignCommand(target, id);
  if (!c) return Error{ErrorCode::InvalidArgument, "this target chooses no tuning", {}};
  Status s = ctx.store().dispatch(*c);
  if (!s) ctx.setStatus(titleOf("Tuning", s.error()));
  return s;
}

doc::TuningId newTuningFor(const Widget& from, ViewContext& ctx, const TuningTarget& target) {
  const doc::Project& p = *ctx.doc();
  const doc::TuningDef* cur = targetTuning(p, target);
  if (!cur) {
    ctx.setStatus("New Tuning: the clip or track no longer exists");
    return {};
  }
  auto e = doc::ops::addMainTuning(p, ctx.store().ids(), nextTuningName(p), *cur, nextTuningColour(from, p));
  if (!e) {
    ctx.setStatus(titleOf("New Tuning", e.error()));
    return {};
  }
  const doc::TuningId id = e->tunings.front();
  doc::Batch b{"New Tuning", {e->command}};
  if (std::optional<doc::Command> a = assignCommand(target, id)) b.commands.push_back(std::move(*a));
  if (Status s = ctx.store().dispatch(doc::Command{std::move(b)}); !s) {
    ctx.setStatus(titleOf("New Tuning", s.error()));
    return {};
  }
  return id;
}

std::vector<MenuItem> tuningMenuItems(Widget& from, ViewContext& ctx, const TuningTarget& target, bool projectDefault) {
  const doc::Project& p = *ctx.doc();
  ViewContext* c = &ctx;
  Widget* w = &from;
  auto swatchOf = [](const doc::TuningSlot& s) {
    return rgba((s.colour.rgb >> 16) & 0xFFu, (s.colour.rgb >> 8) & 0xFFu, s.colour.rgb & 0xFFu);
  };
  // One item per project tuning: the dot, its name, its summary on the right (where a shortcut goes).
  auto tuningItems = [&](const TuningTarget& t, std::optional<doc::TuningId> checked) {
    std::vector<MenuItem> out;
    for (const doc::TuningSlotPtr& slot : *p.tunings) {
      const doc::TuningId id = slot->id;
      MenuItem m = MenuItem::item(slot->name, [c, t, id] { (void)assignTuning(*c, t, id); });
      if (const std::string sum = tuningSummary(slot->def); sum != slot->name) m.shortcut = sum;
      m.swatch = swatchOf(*slot);
      m.checked = checked && *checked == id;
      out.push_back(std::move(m));
    }
    return out;
  };
  std::vector<MenuItem> items;
  const std::optional<doc::TuningId> assigned = assignedTuning(p, target);
  if (target.kind == TuningTarget::Kind::Main) {
    const doc::TuningId id = target.main;
    MenuItem d = MenuItem::item("Set as Project Default", [c, id] { (void)assignTuning(*c, TuningTarget::forProject(), id); });
    d.checked = p.defaultTuning == id;
    items.push_back(std::move(d));
  } else {
    if (target.kind == TuningTarget::Kind::Clip || target.kind == TuningTarget::Kind::Track) {
      // Inherit names what it resolves to: the track's (a clip) or the group's / project default's (a track).
      std::string inheritLabel = "Inherit";
      if (const std::optional<doc::TrackPath> path = doc::findTrack(p, target.track)) {
        doc::TuningId up;
        if (target.kind == TuningTarget::Kind::Clip) {
          up = doc::effectiveTuningRef(p, *path, nullptr).main;
        } else if (const doc::Track* parent = doc::parentOf(p, *path)) {
          up = doc::effectiveTuningRef(p, *doc::findTrack(p, parent->id), nullptr).main;
        } else {
          up = p.defaultTuning;
        }
        if (const doc::TuningSlot* s = doc::findTuning(p, up)) inheritLabel += " (" + s->name + ")";
      }
      MenuItem inh = MenuItem::item(std::move(inheritLabel), [c, target] { (void)assignTuning(*c, target, {}); });
      inh.checked = assigned && !assigned->valid();
      items.push_back(std::move(inh));
    }
    for (MenuItem& m : tuningItems(target, assigned)) items.push_back(std::move(m));
  }
  items.push_back(MenuItem::item("New Tuning", [c, w, target] { (void)newTuningFor(*w, *c, target); }));
  if (projectDefault && target.kind != TuningTarget::Kind::Project)
    items.push_back(MenuItem::sub("Project Default", tuningItems(TuningTarget::forProject(), p.defaultTuning)));
  items.push_back(MenuItem::sep());
  items.push_back(MenuItem::item("MOS Wheel\xE2\x80\xA6", [c, w, target] { (void)openMosWheel(*w, *c, target, w->rect()); }));
  items.push_back(MenuItem::item("Save to Library", [c, target] {
    auto r = saveTuningToLibrary(*c, target);
    c->setStatus(r ? "Tuning saved: " + *r : "Save to Library: " + r.error().message);
  }));
  items.push_back(MenuItem::item("Hot-Swap Tuning\xE2\x80\xA6", [c, target] {
    HotSwapTarget t;
    t.kind = HotSwapTarget::Kind::Tuning;
    t.tuning = target;
    t.label = tuningTargetLabel(*c->doc(), target);
    if (!c->library().requestHotSwap(t)) c->setStatus("Hot-Swap needs the browser");
  }));
  return items;
}

void openTuningMenu(Widget& from, ViewContext& ctx, const TuningTarget& target, Vec2 at, bool projectDefault) {
  (void)openContextMenu(from, at, tuningMenuItems(from, ctx, target, projectDefault));
}

// --- live edits (TU.1) ---------------------------------------------------------------------------------------------

namespace {

// For a main tuning: the generator `def` differs from `current` by, when nothing else changes but what
// SetTuningParam(MosGenerator) changes with it (tuning::setMosGenerator: the mode, carried by transferModeRotation, and
// the region hint moved into the sister region past the equalized end) and a region hint that is not needed (the
// generator is not at an end of the hint's region, where only the hint decides the degenerate side).
std::optional<double> generatorOnly(const doc::TuningDef& current, const doc::TuningDef& def) {
  const tu::MosParams* a = current.mos();
  const tu::MosParams* b = def.mos();
  if (!a || !b || current.referenceHz != def.referenceHz || a->generator == b->generator) return std::nullopt;
  doc::TuningDef c = current;
  tu::MosParams& m = std::get<tu::MosParams>(c.system);
  tu::setMosGenerator(m, b->generator);
  if (c == def) return b->generator;
  if (b->region) {
    constexpr double kEdge = 1e-6;  // buildMOSScale's degenerate window is 1e-6/q ¢: at an end of the hint's region
    if (std::fabs(b->generator - b->region->lowCents) < kEdge || std::fabs(b->generator - b->region->highCents) < kEdge)
      return std::nullopt;
  }
  m.region = b->region;
  if (c == def) return b->generator;
  m.region = a->region;
  if (c == def) return b->generator;
  return std::nullopt;
}

}  // namespace

doc::Command TuningEdit::command(const doc::TuningDef& current, const doc::TuningDef& def) const {
  const doc::TuningId id = targetTuningId(*ctx_.doc(), target_);  // TU.3: always the shared named tuning
  if (const std::optional<double> g = generatorOnly(current, def)) return doc::SetTuningParam{id, doc::ParamKind::MosGenerator, *g};
  return doc::SetTuningDef{id, def};
}

Status TuningEdit::apply(const doc::TuningDef& def, MosGesture g, std::string_view label) {
  doc::DocumentStore& st = ctx_.store();
  if (g == MosGesture::Cancel) {
    cancel();
    return Ok{};
  }
  const doc::TuningDef* cur = targetTuning(*ctx_.doc(), target_);
  if (!cur) {
    finish();
    ctx_.setStatus("Tuning: the clip or track no longer exists");
    return Error{ErrorCode::NotFound, "tuning target not found", {}};
  }
  const doc::TuningId id = targetTuningId(*ctx_.doc(), target_);
  if (g == MosGesture::Live && !gesture_ && !st.inGesture()) {
    gesture_ = st.beginGesture(std::string(label)).ok();
    if (gesture_) notes_.beginGesture(*ctx_.doc(), id);
  }
  Status s = Ok{};
  const doc::Snapshot now = ctx_.doc();  // (kept: the dispatch below replaces the document)
  cur = targetTuning(*now, target_);
  if (cur != nullptr && !(*cur == def)) {
    // TW.1: with the notes, when they have to move; else the one command (a generator alone stays a param write).
    Result<doc::ops::Edit> e = notes_.change(*now, id, def, ctx_.tuningNotesRule(), label);
    if (!e) s = std::move(e).error();
    else s = st.dispatch(e->batch().commands.size() == 1 ? command(*cur, def) : e->command);
    if (s) notes_.applied(*ctx_.doc());
  }
  if (!s) ctx_.setStatus("Tuning: " + s.error().message);
  if (g == MosGesture::Commit) finish();
  return s;
}

void TuningEdit::cancel() {
  if (!gesture_) return;
  gesture_ = false;
  if (ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
  notes_.cancelGesture();
}

void TuningEdit::finish() {
  if (!gesture_) return;
  gesture_ = false;
  if (ctx_.store().inGesture()) (void)ctx_.store().commitGesture();
  notes_.commitGesture(*ctx_.doc());
}

// --- popover -------------------------------------------------------------------------------------------------------

MosWheelPopover::MosWheelPopover(ViewContext& ctx, const TuningTarget& target)
    : FloatingWindow("mos-wheel", "MOS Wheel", kCompactWidth, kCompactHeight), ctx_(ctx), target_(target),
      edit_(std::make_unique<TuningEdit>(ctx, target)) {
  setGeometry({0.0f, 0.0f, kWidth, kHeight});
  closeButton().setTooltip("Close the MOS wheel (every change is already applied)");
  // BR21.F: the title bar's fold button: the circle alone, or the whole wheel.
  collapse_ = &add<Button>("collapse", "\xE2\x80\x93");  // –
  collapse_->setFocusable(false);
  collapse_->setTooltip("Fold to the circle");
  collapse_->setInfo("Fold", "Folds the wheel to its circle alone (the chart, the header and the footer hidden); + opens it again.");
  collapse_->onClick = [this] { setCollapsed(!collapsed_); };
  if (const doc::TuningDef* d = targetTuning(*ctx_.doc(), target_)) original_ = *d;
  draft_ = original_;

  MosChartConfig cfg;
  if (const tu::MosParams* m = original_.mos()) {
    cfg.period = m->period;
    cfg.periodsPerEquave = std::max(1, m->periodsPerEquave);
    cfg.octaveStretch = m->octaveStretch;
  }

  // Header: title, EDO entry, Scala, the temperament search.
  auto& header = add<Widget>("header");
  header_ = &header;
  header.setLayout(LayoutKind::Row);
  header.setHeight(Length::fixed(24));
  header.setGap(6);
  header.setAlign(Align::Start, Align::Center);
  title_ = &header.add<Label>("title", tuningTargetLabel(*ctx_.doc(), target_), FontRoleId::Title, TextTone::Primary);
  title_->setWidth(Length::flex(1));
  ji_ = original_.scale() != nullptr;
  auto& ways = header.add<Choices>("ways");
  ways.setLayout(LayoutKind::Row);
  ways.setSize(Length::fixed(84), Length::fixed(20));
  for (const bool ji : {false, true}) {
    auto& t = ways.add<Toggle>(ji ? "ji" : "mos", ji ? "JI" : "MOS", ToggleStyle::Choice, ji == ji_);
    t.setSize(Length::flex(1), Length::fixed(20));
    t.setFocusable(false);
    t.setInfo("MOS or JI", "What makes the tuning: a MOS from the chart, or just intonation (harmonics, primodal scales, fifths, ratios). "
                           "Changing over keeps the tuning until something is chosen.");
    t.onToggle = [this, ji](bool) { showJi(ji); };
    ways_[ji ? 1 : 0] = &t;
  }
  auto& edoLabel = header.add<Label>("edo-label", "EDO", FontRoleId::Small, TextTone::Secondary, TextAlign::Right);
  edoLabel.setWidth(Length::fixed(28));
  edo_ = &header.add<TextEdit>("edo");
  edo_->setSize(Length::fixed(44), Length::fixed(20));
  edo_->setPlaceholder("n");
  edo_->selectAllOnClick = true;
  edo_->setInfo("EDO", "Type a number of equal divisions of the octave and press Enter: sounding notes retune at once.");
  edo_->onCommit = [this](const std::string& t) {
    int32_t n = 0;
    if (std::sscanf(t.c_str(), "%d", &n) == 1 && n >= 1 && n <= 9999) chooseEdo(n);
  };
  auto& scala = header.add<Button>("scala", "Scala\xE2\x80\xA6");
  scala.setSize(Length::fixed(60), Length::fixed(20));
  scala.setFocusable(false);
  scala.setInfo("Scala File", "Imports a Scala scale (.scl) as this tuning.");
  scala.onClick = [this] { requestScalaFile(); };
  auto& exp = header.add<Button>("export-scala", "Export…");
  exp.setSize(Length::fixed(60), Length::fixed(20));
  exp.setFocusable(false);
  exp.setInfo("Export Scala", "Saves this tuning as a Scala scale (.scl) and keyboard mapping (.kbm) beside it.");
  exp.onClick = [this] { exportScalaTuning(ctx_, target_); };
  search_ = &header.add<TextEdit>("temperament");
  search_->setSize(Length::fixed(150), Length::fixed(20));
  search_->setPlaceholder("Temperament\xE2\x80\xA6");
  search_->setInfo("Find Temperament", "Type part of a temperament's name (meantone, porcupine, magic\xE2\x80\xA6) and press "
                                       "Enter: its MOS at the middle of its generator range. Several matches open a short list.");
  search_->onCommit = [this](const std::string& t) {
    if (!t.empty() && !findTemperament(t)) ctx_.setStatus("Temperament: no name contains \xE2\x80\x9C" + t + "\xE2\x80\x9D");
  };

  // Body: the chart and the circle.
  auto& body = add<Widget>("body");
  body_ = &body;
  body.setLayout(LayoutKind::Row);
  body.setGap(8);
  body.setHeight(Length::flex(1));
  chart_ = &body.add<MosChart>("chart", cfg);
  pane_ = &body.add<JiPane>("ji");
  circle_ = &body.add<MosCircle>("circle", cfg);
  circle_->setWidth(Length::fixed(kCircleWidth));
  ring_ = &body.add<TuningRing>("ring");
  ring_->setWidth(Length::fixed(kCircleWidth));
  ring_->onAudition = [this](double hz, float ms) { ctx_.transport().auditionHz(static_cast<float>(hz), 100.0f, ms); };
  ring_->onHover = [this](int32_t degree) { pane_->setHighlight(degree); };
  pane_->onHover = [this](int32_t degree) { ring_->setHighlight(degree); };
  pane_->onHear = [this](double cents, int32_t degree) {
    if (degree >= 0 && ring_->visible()) ring_->sound(degree);
    else ctx_.transport().auditionHz(static_cast<float>(draft_.referenceHz * std::exp2(cents / 1200.0)), 100.0f, TuningRing::kClickMs);
  };
  pane_->onChange = [this](doc::ScaleDef scale, MosGesture g) {
    if (g == MosGesture::Cancel) return setDraft(draft_, g);
    // An imported keyboard mapping is for a number of notes.
    if (const doc::ScaleDef* was = draft_.scale(); was != nullptr && was->mapping && was->scale.pitches.size() == scale.scale.pitches.size())
      scale.mapping = was->mapping;
    doc::TuningDef d;
    d.system = std::move(scale);
    d.referenceHz = draft_.referenceHz;
    if (!setDraft(std::move(d), g)) return false;
    showDraft();  // (the chart and the circle let go of their MOS)
    return true;
  };
  chart_->setOnChange([this](const std::optional<MosSelection>& s, MosGesture g) { onChart(s, g); });
  circle_->setOnChange([this](const std::optional<MosSelection>& s, std::span<const double> mm, MosGesture g) { onCircle(s, mm, g); });
  circle_->onAudition = [this](double cents) {
    const double hz = draft_.referenceHz * std::exp2(cents / 1200.0);
    ctx_.transport().auditionHz(static_cast<float>(hz), 100.0f, 400.0f);
    circle_->noteOn(CircleNotes::auditionId(0), 0, hz, 0.4);  // TU.2: the tonic lights as it sounds
  };
  // BR21.F: the slider maps and automates (the Generator) as the tuning block's does: in MIDI Map mode a press picks it
  // (no move); a right-click offers Show Automation and MIDI Learn.
  circle_->onSliderMenu = [this](Vec2 pos) { return sliderMenu(pos); };
  circle_->onSliderPress = [this](Vec2) {
    if (!ctx_.midiMapMode()) return false;
    if (const std::optional<doc::ParamRef> r = generatorRef()) ctx_.setMidiMapTarget(ViewContext::MidiMapTarget{*r, {}});
    return true;
  };
  mapSub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & view_change::kMidiMap) markDirty();
  });
  // BR21.F: follows the document while nothing here is dragged (a controller, a lane's edit, another view).
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    if (applying_ || done_ || circle_->dragging() || chart_->dragging() || pane_->dragging()) return;
    markDirty();  // (a mapping made or removed: the slider's mark)
    if (!TuningChip::tuningMayChange(e)) {
      if (automatedGenerator() != shownLaneGen_) showDraft();
      return;
    }
    const doc::TuningDef* d = targetTuning(*ctx_.doc(), target_);
    if (d == nullptr || *d == draft_) return;
    draft_ = *d;
    showDraft();
    moved_->setText({});  // (what the wheel's own step did to the notes is no longer what is there)
  });

  // Footer: what the target plays now, what becomes of the notes (TW.1), Done.
  auto& footer = add<Widget>("footer");
  footer_ = &footer;
  footer.setLayout(LayoutKind::Row);
  footer.setHeight(Length::fixed(22));
  footer.setGap(6);
  footer.setAlign(Align::Start, Align::Center);
  summary_ = &footer.add<Label>("summary", tuningSummary(draft_), FontRoleId::Small, TextTone::Secondary);
  summary_->setWidth(Length::flex(1));
  auto& notesLabel = footer.add<Label>("notes-label", "Notes:", FontRoleId::Small, TextTone::Secondary, TextAlign::Right);
  notesLabel.setWidth(Length::fixed(40));
  rule_ = &footer.add<Dropdown>("notes", std::vector<std::string>{"Keep pitch", "Keep number"},
                                ctx_.tuningNotesRule() == doc::NotesRule::KeepNumber ? 1 : 0);
  rule_->setSize(Length::fixed(96), Length::fixed(20));
  rule_->setInfo("Notes", "What the notes do when the tuning gets another number of notes. Keep pitch: each goes to the nearest "
                          "pitch, counted from where it was when this window opened. Keep number: each keeps its number and "
                          "sounds where that is now. With the same number of notes they always keep their numbers.");
  rule_->onChange = [this](int32_t i) {
    ctx_.setTuningNotesRule(i == 1 ? doc::NotesRule::KeepNumber : doc::NotesRule::KeepPitch);
  };
  moved_ = &footer.add<Label>("moved", "", FontRoleId::Small, TextTone::Secondary);
  moved_->setWidth(Length::flex(1));
  auto& doneBtn = footer.add<Button>("done", "Done");
  doneBtn.setSize(Length::fixed(64), Length::fixed(20));
  doneBtn.setFocusable(false);
  doneBtn.setInfo("Done", "Closes the wheel. Every change is already applied (Ctrl+Z undoes one drag or click at a time).");
  doneBtn.onClick = [this] { apply(); };

  showDraft();
}

void MosWheelPopover::opened() {
  if (notes_) return;
  if (ring_->visible()) notes_ = std::make_unique<CircleNotes>(ctx_, target_, *ring_, *this);
  else notes_ = std::make_unique<CircleNotes>(ctx_, target_, *circle_, *this);
}

void MosWheelPopover::onTimer(uint32_t id) {
  if (!notes_ || !notes_->onTimer(id, tree()->now())) {
    FloatingWindow::onTimer(id);
    return;
  }
  // BR21.F: an automated Generator moves the slider as it plays (polled while the transport plays: CircleNotes).
  if (!circle_->dragging() && !chart_->dragging() && automatedGenerator() != shownLaneGen_) showDraft();
}

std::optional<doc::ParamRef> MosWheelPopover::generatorRef() const {
  if (draft_.mos() == nullptr || !ctx_.doc()) return std::nullopt;
  const doc::TuningId id = targetTuningId(*ctx_.doc(), target_);
  if (!id.valid()) return std::nullopt;
  return doc::ParamRef::tuning(doc::ParamKind::MosGenerator, id);
}

std::optional<double> MosWheelPopover::automatedGenerator() const {
  const std::optional<doc::ParamRef> r = generatorRef();
  if (!r) return std::nullopt;
  const LaneLookup l = findAutomationLane(*ctx_.doc(), *r);
  if (l.lane == nullptr || l.lane->points.empty()) return std::nullopt;
  return evalAutomation(std::span<const doc::Breakpoint>(l.lane->points), static_cast<double>(ctx_.transport().shownPlayhead().tick),
                        draft_.mos()->generator);
}

bool MosWheelPopover::sliderMenu(Vec2 pos) {
  const std::optional<doc::ParamRef> r = generatorRef();
  if (!r) return false;
  ViewContext* ctx = &ctx_;
  // The lane goes under the target's track (a clip's or a track's), else the selected one.
  const doc::TrackId track = target_.track.valid() ? target_.track : ctx_.selectedTrack();
  const doc::ParamRef ref = *r;
  std::vector<MenuItem> items;
  if (track.valid()) items.push_back(MenuItem::item("Show Automation", [ctx, track, ref] { ctx->showAutomation(track, ref); }));
  appendMidiLearnItems(items, ctx_, ref);
  (void)openContextMenu(*circle_, pos, std::move(items));
  return true;
}

void MosWheelPopover::setCollapsed(bool on) {
  if (on == collapsed_) return;
  collapsed_ = on;
  Geometry g = geometry();
  if (on) {
    expanded_ = g;
    g.w = kCompactWidth;
    g.h = kCompactHeight;
  } else {
    g.w = expanded_.w > 0.0f ? expanded_.w : kWidth;
    g.h = expanded_.h > 0.0f ? expanded_.h : kHeight;
  }
  header_->setVisible(!on);
  footer_->setVisible(!on);
  syncShown();
  collapse_->setText(on ? "+" : "\xE2\x80\x93");
  collapse_->setTooltip(on ? "Open the whole MOS wheel" : "Fold to the circle");
  setGeometry(g);
  invalidateArrange();
  markDirty();
}

void MosWheelPopover::arrangeBody(LayoutPass& pass, const IRect& b) {
  // The fold button left of ×, in the title bar.
  const IRect r = rect();
  const int32_t th = pass.px(kTitleH), bs = pass.px(18.0f);
  pass.place(*collapse_, {closeButton().rect().x - pass.px(4.0f) - bs, r.y + (th - bs) / 2, bs, bs});
  const int32_t l = pass.px(12.0f), t = pass.px(8.0f), rt = pass.px(12.0f), bt = pass.px(10.0f), gap = pass.px(8.0f);
  const IRect in{b.x + l, b.y + t, std::max(0, b.w - l - rt), std::max(0, b.h - t - bt)};
  if (collapsed_) {  // the circle (a scale: the ring) alone
    const int32_t cw = std::min(in.w, pass.px(kCircleWidth));
    pass.place(*body_, {in.x + (in.w - cw) / 2, in.y, cw, in.h});
    pass.place(ring_->visible() ? static_cast<Widget&>(*ring_) : *circle_, {in.x + (in.w - cw) / 2, in.y, cw, in.h});
    return;
  }
  const int32_t hh = pass.px(24.0f), fh = pass.px(22.0f);
  pass.place(*header_, {in.x, in.y, in.w, hh});
  pass.place(*footer_, {in.x, in.bottom() - fh, in.w, fh});
  pass.place(*body_, {in.x, in.y + hh + gap, in.w, std::max(0, in.h - hh - fh - 2 * gap)});
}

void MosWheelPopover::paintOver(PaintContext& ctx) {
  FloatingWindow::paintOver(ctx);
  // BR21.F: the slider's MIDI Map mark (pq/views/devices/knob_curve_menu.h paintMidiMapMark), as the tuning block's.
  const std::optional<doc::ParamRef> r = generatorRef();
  if (!r) return;
  const bool mode = ctx_.midiMapMode();
  const doc::ControlMapping* m = doc::findControlMapping(*ctx_.doc(), *r);
  if (!mode && m == nullptr) return;
  const std::optional<ViewContext::MidiMapTarget>& picked = ctx_.midiMapTarget();
  paintMidiMapMark(ctx, circle_->geometry().slider, mode, m, picked && picked->ref == *r);
}

MosWheelPopover::~MosWheelPopover() {
  *alive_ = false;
  done_ = true;
  edit_->finish();
}

// The chart, circle and fields showing the draft (no document change).
void MosWheelPopover::showDraft() {
  // BR21.F: an automated Generator shows the lane's value at the playhead (the slider follows the automation).
  doc::TuningDef shown = draft_;
  shownLaneGen_ = automatedGenerator();
  if (shownLaneGen_)
    if (auto* sm = std::get_if<tu::MosParams>(&shown.system)) tu::setMosGenerator(*sm, *shownLaneGen_);
  if (const tu::MosParams* m = shown.mos()) {
    // The region of n notes per period containing the generator (the stored region hint first).
    const tu::MosRegionSet& rs = chart_->regionSet();
    const tu::MosRegion* best = nullptr;
    for (const tu::MosRegion& r : rs.regions) {
      if (r.perPeriodSize != m->n || m->generator < r.lowCents || m->generator > r.highCents) continue;
      if (m->region && std::fabs(r.lowCents - m->region->lowCents) < 0.01 && std::fabs(r.highCents - m->region->highCents) < 0.01) {
        best = &r;
        break;
      }
      if (!best) best = &r;
    }
    if (best && chart_->select(best->perPeriodKey, m->generator, m->rotation)) {
      // select() clamps into the region and reduces; the circle takes the chart's selection with the exact value.
      std::optional<MosSelection> sel = chart_->selection();
      if (sel) sel->generatorCents = std::clamp(m->generator, sel->regionLow, sel->regionHigh);
      circle_->setSelection(sel);
      circle_->setModmos(m->modmos);
      focusChart();
    }
    edo_->setText({});
  } else {
    // BR23.A (ticket 2026-12-22_17-19-12): an EDO is where the two MOS of its size meet (12: the line between 5L 7s and
    // 7L 5s), as the tuning block shows it, instead of an empty wheel: both regions in view (select scrolls their row in).
    std::optional<MosSelection> sel;
    if (draft_.edo() != nullptr) sel = edoSelection(*circle_, *draft_.edo());
    if (sel && chart_->select(sel->perPeriodKey, sel->generatorCents, sel->modeRotation)) {
      const double half = 3.0 * (sel->regionHigh - sel->regionLow);
      chart_->setView(sel->generatorCents - half, sel->generatorCents + half);
    } else {
      sel.reset();
      chart_->clearSelection();
    }
    circle_->setSelection(sel);
    circle_->setModmos({});
    edo_->setText(draft_.edo() ? std::to_string(draft_.edo()->n()) : std::string());
  }
  syncShown();
  syncFooter();
}

void MosWheelPopover::syncShown() {
  bool ring = false;
  if (const doc::ScaleDef* s = draft_.scale())
    if (const Result<tu::Tuning> t = doc::buildTuning(draft_)) {
      const bool primodal = s->recipe && s->recipe->kind == tu::JiKind::Primodal;
      const size_t n = s->scale.pitches.size();
      ring_->setTuning(*t, primodal ? "/" + std::to_string(s->recipe->primodal.denominator) : std::to_string(n) + (n == 1 ? " note" : " notes"));
      ring = true;
    }
  pane_->setTuning(draft_);
  if (!ring) ring_->stopScale();
  ring_->setVisible(ring);
  circle_->setVisible(!ring);
  chart_->setVisible(!ji_ && !collapsed_);
  pane_->setVisible(ji_ && !collapsed_);
  ways_[0]->setOn(!ji_);
  ways_[1]->setOn(ji_);
  if (!notes_) return;
  if (ring) notes_->setLights(*ring_);
  else notes_->setLights(*circle_);
}

void MosWheelPopover::showJi(bool on) {
  pane_->flush();
  ji_ = on;
  syncShown();
}

bool MosWheelPopover::chooseJust(const tu::JiRecipe& recipe) { return pane_->choose(recipe); }

void MosWheelPopover::syncFooter() {
  summary_->setText(tuningSummary(draft_));
}

void MosWheelPopover::showMoved() { moved_->setText(notesMovedText(edit_->report())); }

std::string notesMovedText(const doc::NotesReport& r) {
  if (r.notes == 0) return {};
  if (r.moved == 0) return "No note moved";
  char buf[96];
  std::snprintf(buf, sizeof buf, "%u %s moved, at most %.*f \xC2\xA2", r.moved, r.moved == 1 ? "note" : "notes", r.maxCents < 9.95 ? 1 : 0, r.maxCents);
  std::string s = buf;
  if (r.shared > 0) s += " \xC2\xB7 " + std::to_string(r.shared) + (r.shared == 1 ? " doubles another" : " double another");
  return s;
}

std::optional<MosSelection> mosSelectionOf(const MosCircle& c, const tu::MosParams& m, bool moreLarge) {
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
      if (std::optional<MosSelection> s = mosSelectionOf(c, m, true)) return s;
    }
  return std::nullopt;
}

void focusChartSelection(MosChart& chart) {
  const std::optional<MosSelection>& sel = chart.selection();
  if (!sel) return;
  const double w = sel->regionHigh - sel->regionLow;
  chart.setView(sel->regionLow - 1.5 * w, sel->regionHigh + 1.5 * w);
}

void MosWheelPopover::focusChart() { focusChartSelection(*chart_); }

bool MosWheelPopover::setDraft(doc::TuningDef def, MosGesture g) {
  applying_ = true;  // (its own edit: the document subscription does not re-show it)
  struct Done {
    bool& f;
    ~Done() { f = false; }
  } done{applying_};
  if (g == MosGesture::Cancel) {  // the drag's gesture is undone: show the document again
    edit_->cancel();
    if (const doc::TuningDef* d = targetTuning(*ctx_.doc(), target_)) draft_ = *d;
    showDraft();
    showMoved();
    return true;
  }
  const bool ok = edit_->apply(def, g).ok();
  if (ok) {
    draft_ = std::move(def);
    syncShown();
  }
  syncFooter();
  if (ok) showMoved();
  return ok;
}

bool MosWheelPopover::draftFromCircle(MosGesture g) {
  const std::optional<tu::MosParams> p = circle_->params();
  if (!p) return false;
  doc::TuningDef d;
  d.system = *p;
  d.referenceHz = draft_.referenceHz;
  return setDraft(std::move(d), g);
}

void MosWheelPopover::onChart(const std::optional<MosSelection>& sel, MosGesture g) {
  if (g == MosGesture::Cancel) {
    (void)setDraft(draft_, g);
    return;
  }
  circle_->setSelection(sel);
  if (!sel) return;  // nothing selected: the target keeps its tuning
  edo_->setText({});
  (void)draftFromCircle(g);
}

void MosWheelPopover::onCircle(const std::optional<MosSelection>& sel, std::span<const double>, MosGesture g) {
  if (g == MosGesture::Cancel) {
    (void)setDraft(draft_, g);
    return;
  }
  if (sel) chart_->select(sel->perPeriodKey, sel->generatorCents, sel->modeRotation);
  (void)draftFromCircle(g);
}

bool MosWheelPopover::chooseEdo(int32_t n) {
  if (n < 1) return false;
  Result<tu::Edo> e = Error{ErrorCode::InvalidArgument, "", {}};
  const tu::Edo* old = draft_.edo();
  if (old && old->equaveRatio()) e = tu::Edo::make(static_cast<uint32_t>(n), *old->equaveRatio());
  else if (old) e = tu::Edo::makeCents(static_cast<uint32_t>(n), old->equaveCents());
  else e = tu::Edo::make(static_cast<uint32_t>(n));
  if (!e) return false;
  doc::TuningDef d;
  d.system = *e;
  d.referenceHz = draft_.referenceHz;
  if (!setDraft(std::move(d), MosGesture::Commit)) return false;
  showDraft();
  return true;
}

Result<doc::TuningDef> readScalaTuning(ViewContext& ctx, std::string_view pathUtf8, double referenceHz) {
  const std::filesystem::path path(std::u8string(reinterpret_cast<const char8_t*>(pathUtf8.data()), pathUtf8.size()));
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    ctx.setStatus("Scala: cannot open " + std::string(pathUtf8));
    return Error{ErrorCode::NotFound, "cannot open " + std::string(pathUtf8), {}};
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const std::u8string leaf = path.filename().u8string();
  Result<tu::ScalaScale> scl = tu::parseScl(text, std::string_view(reinterpret_cast<const char*>(leaf.data()), leaf.size()));
  if (!scl) {
    ctx.setStatus("Scala: " + scl.error().message);
    return std::move(scl).error();
  }
  Result<doc::TuningDef> def = doc::makeScaleDef(std::move(*scl), std::nullopt, referenceHz);
  if (!def) ctx.setStatus("Scala: " + def.error().message);
  return def;
}

Result<std::string> writeScalaTuning(const doc::TuningDef& def, std::string_view description, std::string_view pathUtf8) {
  std::filesystem::path path(std::u8string(reinterpret_cast<const char8_t*>(pathUtf8.data()), pathUtf8.size()));
  if (path.extension().empty()) path += ".scl";
  std::filesystem::path kbmPath = path;
  kbmPath.replace_extension(".kbm");
  const std::u8string leaf = path.filename().u8string();
  const std::string_view leafView(reinterpret_cast<const char*>(leaf.data()), leaf.size());
  Result<doc::ScalaFiles> files = doc::writeScalaFiles(def, description, leafView);
  if (!files) return std::move(files).error();
  auto utf8 = [](const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
  };
  if (Status s = doc::writeTextFileAtomic(utf8(path), files->scl); !s) return std::move(s).error();
  if (Status s = doc::writeTextFileAtomic(utf8(kbmPath), files->kbm); !s) return std::move(s).error();
  const std::u8string kbmLeaf = kbmPath.filename().u8string();
  return "Exported " + std::string(leafView) + " + " + std::string(reinterpret_cast<const char*>(kbmLeaf.data()), kbmLeaf.size());
}

void exportScalaTuning(ViewContext& ctx, const TuningTarget& target) {
  const doc::TuningId id = targetTuningId(*ctx.doc(), target);
  const doc::TuningSlot* slot = doc::findTuning(*ctx.doc(), id);
  if (slot == nullptr) {
    ctx.setStatus("Export Scala: no tuning");
    return;
  }
  FileDialogs* d = ctx.fileDialogs();
  if (d == nullptr) {
    ctx.setStatus("Export Scala: no file dialog available");
    return;
  }
  const std::string name = slot->name.empty() ? std::string("Tuning") : slot->name;
  d->chooseScalaFileToSave(name + ".scl", [&ctx, id](std::string path) {
    if (path.empty()) return;  // cancelled
    const doc::TuningSlot* now = doc::findTuning(*ctx.doc(), id);
    if (now == nullptr) {
      ctx.setStatus("Export Scala: the tuning is gone");
      return;
    }
    const std::string desc = now->name.empty() ? tuningSummary(now->def) : now->name + " · " + tuningSummary(now->def);
    Result<std::string> r = writeScalaTuning(now->def, desc, path);
    ctx.setStatus(r ? *r : "Export Scala: " + r.error().message);
  });
}

Status MosWheelPopover::chooseScalaFile(std::string_view pathUtf8) {
  Result<doc::TuningDef> def = readScalaTuning(ctx_, pathUtf8, draft_.referenceHz);
  if (!def) return std::move(def).error();
  if (!setDraft(std::move(*def), MosGesture::Commit)) return Error{ErrorCode::InvalidArgument, "the tuning was refused", {}};
  showDraft();
  return Ok{};
}

void MosWheelPopover::requestScalaFile() {
  FileDialogs* d = ctx_.fileDialogs();
  if (!d) {
    ctx_.setStatus("Scala: no file dialog available");
    return;
  }
  // The dialog may answer after the popover closed: the token says whether `this` still exists.
  std::shared_ptr<bool> alive = alive_;
  d->chooseScalaFile([this, alive](std::string path) {
    if (*alive && !path.empty()) (void)chooseScalaFile(path);
  });
}

bool MosWheelPopover::chooseMos(tu::MosKey perPeriodKey, double generatorCents, int32_t modeRotation, std::vector<double> modmos) {
  if (!chart_->select(perPeriodKey, generatorCents, modeRotation)) return false;
  circle_->setSelection(chart_->selection());
  circle_->setModmos(std::move(modmos));
  focusChart();
  edo_->setText({});
  return draftFromCircle(MosGesture::Commit);
}

bool selectTemperament(ViewContext& ctx, MosChart& chart, MosCircle& circle, int32_t index) {
  const auto temps = tu::temperaments();
  if (index < 0 || static_cast<size_t>(index) >= temps.size()) return false;
  const tu::Temperament& t = temps[static_cast<size_t>(index)];
  const MosChartConfig before = chart.config(), circleBefore = circle.config();
  MosChartConfig cfg = before;
  const double ratio = 1200.0 / t.period;
  cfg.period = t.period;
  cfg.periodsPerEquave = std::fabs(ratio - std::round(ratio)) < 1e-6 ? std::max(1, static_cast<int32_t>(std::lround(ratio))) : 1;
  chart.setConfig(cfg);
  circle.setConfig(cfg);
  const double mid = (t.genLow + t.genHigh) / 2.0;
  const int32_t reps = cfg.periodsPerEquave;
  for (const tu::MosKey& k : t.mos) {
    // Tagged with whole-scale counts; a multi-period chart takes counts per period.
    for (const tu::MosKey pk : {tu::MosKey{k.nL / reps, k.nS / reps}, k}) {
      if (!(pk.nL * reps == k.nL && pk.nS * reps == k.nS) && !(pk == k)) continue;
      if (pk.size() < 2) continue;
      if (!chart.select(pk, mid, 0)) continue;
      const std::optional<MosSelection>& sel = chart.selection();
      if (!sel || mid < sel->regionLow - 1e-9 || mid > sel->regionHigh + 1e-9) continue;
      circle.setSelection(sel);
      circle.setModmos({});
      focusChartSelection(chart);
      return true;
    }
  }
  chart.setConfig(before);  // back to what the draft is
  circle.setConfig(circleBefore);
  ctx.setStatus("Temperament " + std::string(t.name) + ": no MOS of it within the chart's sizes");
  return false;
}

bool MosWheelPopover::chooseTemperament(int32_t index) {
  if (!selectTemperament(ctx_, *chart_, *circle_, index)) {
    showDraft();
    return false;
  }
  edo_->setText({});
  search_->setText(std::string(tu::temperaments()[static_cast<size_t>(index)].name));
  return draftFromCircle(MosGesture::Commit);
}

std::vector<int32_t> MosWheelPopover::matchTemperaments(std::string_view text, size_t limit) {
  auto lower = [](std::string_view s) {
    std::string r(s);
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
  };
  while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
  while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
  if (text.empty()) return {};
  const std::string q = lower(text);
  std::vector<int32_t> exact, prefix, inside;
  const auto temps = tu::temperaments();
  for (size_t i = 0; i < temps.size(); ++i) {
    if (temps[i].disabled) continue;
    const std::string n = lower(temps[i].name);
    const size_t at = n.find(q);
    if (at == std::string::npos) continue;
    (n == q ? exact : at == 0 ? prefix : inside).push_back(static_cast<int32_t>(i));
  }
  exact.insert(exact.end(), prefix.begin(), prefix.end());
  exact.insert(exact.end(), inside.begin(), inside.end());
  if (exact.size() > limit) exact.resize(limit);
  return exact;
}

bool MosWheelPopover::findTemperament(std::string_view text) {
  std::shared_ptr<bool> alive = alive_;
  return views::findTemperament(*search_, text, [this, alive](int32_t i) {
    if (*alive) (void)chooseTemperament(i);
  });
}

bool findTemperament(Widget& field, std::string_view text, std::function<void(int32_t)> choose) {
  const std::vector<int32_t> found = MosWheelPopover::matchTemperaments(text);
  if (found.empty()) return false;
  const auto temps = tu::temperaments();
  auto sameName = [](std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
             return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
  };
  std::string_view q = text;
  while (!q.empty() && q.front() == ' ') q.remove_prefix(1);
  while (!q.empty() && q.back() == ' ') q.remove_suffix(1);
  if (found.size() == 1 || sameName(temps[static_cast<size_t>(found.front())].name, q)) {
    choose(found.front());
    return true;
  }
  std::vector<MenuItem> items;
  for (const int32_t i : found) items.push_back(MenuItem::item(std::string(temps[static_cast<size_t>(i)].name), [choose, i] { choose(i); }));
  const IRect r = field.rect();
  (void)openContextMenu(field, {static_cast<float>(r.x), static_cast<float>(r.bottom())}, std::move(items));
  return true;
}

void MosWheelPopover::closed() {
  if (done_) return;
  pane_->flush();  // (an overtone just clicked: its pin counts)
  done_ = true;
  edit_->finish();
}

void MosWheelPopover::apply() {
  if (done_) return;
  if (OverlayLayer* layer = OverlayLayer::of(*this); layer && layer->isOpen(*this)) layer->close(*this);  // → closed()
  else closed();
}

void MosWheelPopover::cancel() { apply(); }

bool MosWheelPopover::onKey(const KeyEvent& e) {
  if (!e.down) return false;
  if (e.key == key::kEscape || e.key == key::kReturn) {
    apply();
    return true;
  }
  return false;
}

InfoText MosWheelPopover::info() const {
  return {"MOS Wheel", "Choose a tuning for " + tuningTargetLabel(*ctx_.doc(), target_) +
                           ": a MOS in the chart and the circle, just intonation (JI), an EDO, a Scala file or a temperament. Every change "
                           "applies at once, so sounding notes retune while you drag (one undo step per drag); reset "
                           "intervals takes back the altered ones. A floating window: the app under it "
                           "works; drag its title to move it, \xE2\x80\x93 folds it to the circle. Right-click the "
                           "slider to automate or MIDI-learn the Generator."};
}

namespace {
std::optional<Vec2> gWheelPos;  // logical px; UI thread only (the session's last wheel position)
}  // namespace

MosWheelPopover* openMosWheel(Widget& from, ViewContext& ctx, const TuningTarget& target, IRect anchor) {
  OverlayLayer* layer = OverlayLayer::of(from);
  if (!layer) return nullptr;
  if (MosWheelPopover* open = openMosWheelPopover(from)) open->apply();  // one wheel at a time
  auto pop = std::make_unique<MosWheelPopover>(ctx, target);
  MosWheelPopover* raw = pop.get();
  UiTree* tree = layer->tree();
  const float sc = tree ? tree->scale() : 1.0f;
  FloatingWindow::Geometry g{0.0f, 0.0f, MosWheelPopover::kWidth, MosWheelPopover::kHeight};
  if (const std::optional<Vec2> at = MosWheelPopover::rememberedPosition()) {  // where the user last left it
    g.x = at->x;
    g.y = at->y;
  } else if (anchor.empty()) {  // centred in the panels (below the control bar, above the status bar)
    const Widget* main = tree ? tree->find("main/body") : nullptr;
    const IRect area = main ? main->rect() : layer->rect();
    g.x = std::max(0.0f, (static_cast<float>(area.x) + 0.5f * static_cast<float>(area.w)) / sc - 0.5f * g.w);
    g.y = std::max(static_cast<float>(area.y) / sc, (static_cast<float>(area.y) + 0.5f * static_cast<float>(area.h)) / sc - 0.5f * g.h);
  } else {  // under its chip
    g.x = static_cast<float>(anchor.x) / sc;
    g.y = static_cast<float>(anchor.bottom()) / sc;
  }
  raw->setGeometry(g);
  raw->onGeometry = [](FloatingWindow& w) { gWheelPos = Vec2{w.geometry().x, w.geometry().y}; };
  OverlayOptions o = FloatingWindow::floatingOptions(g, sc);
  // L17: kept inside the panels (below the control bar, above the status bar) wherever it fits.
  if (tree) o.within = tree->find("main/body");
  o.onClosed = [raw] { raw->closed(); };
  layer->open(std::move(pop), std::move(o));
  raw->opened();
  if (tree) tree->setFocus(raw);  // (Esc / Enter close it; a press elsewhere moves the focus and leaves it open)
  return raw;
}

std::optional<Vec2> MosWheelPopover::rememberedPosition() noexcept { return gWheelPos; }
void MosWheelPopover::forgetPosition() noexcept { gWheelPos.reset(); }

MosWheelPopover* openMosWheelPopover(const Widget& w) {
  OverlayLayer* layer = OverlayLayer::of(w);
  if (!layer) return nullptr;
  // BR21.F: a floating window — menus and other popups may be open over it.
  for (size_t i = layer->childCount(); i-- > 0;)
    if (auto* p = dynamic_cast<MosWheelPopover*>(&layer->child(i)); p != nullptr && layer->isOpen(*p)) return p;
  return nullptr;
}

namespace {

// Holds the tuning.openMosWheel handler for the shell's lifetime (a hidden child of the clip detail slot).
class MosWheelHost : public Widget {
public:
  explicit MosWheelHost(Shell& shell) : Widget("mos-wheel-host"), ctx_(shell.context()) {
    setVisible(false);
    ui::OverlayLayer* layer = &shell.overlay();
    ctx_.setViewAction("tuning.openMosWheel", [this, layer] {
      if (MosWheelPopover* open = openMosWheelPopover(*layer)) {
        open->apply();  // the hotkey toggles the wheel
        return;
      }
      (void)openMosWheel(*layer, ctx_, defaultTuningTarget(ctx_));
    });
  }
  ~MosWheelHost() override { ctx_.clearViewAction("tuning.openMosWheel"); }

private:
  ViewContext& ctx_;
};

}  // namespace

void installMosWheel(Shell& shell) { shell.slot(ShellSlot::ClipDetail).add<MosWheelHost>(shell); }

// --- tuning chip ---------------------------------------------------------------------------------------------------

TuningChip::TuningChip(std::string name, ViewContext& ctx) : Control(std::move(name)), ctx_(ctx) {
  setFocusable(false);
  setInfo("Tuning", "The named tuning this follows. Click: the MOS wheel (Shift+W) edits it, and every track and clip "
                    "on it changes too. Right-click: choose another tuning, Inherit, or New Tuning (a copy of this one).");
  // T3.x-fix-paint (M3 review M12a): a chip repaints only when what it shows changed. Most document events cannot
  // change a resolved tuning (a mixer drag is a Param event per frame: before, every chip of every header repainted
  // on each one, so a volume drag cost O(tracks)); the rest re-resolve and compare.
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    if (tuningMayChange(e)) recheck();
  });
}

bool TuningChip::tuningMayChange(const doc::StoreEvent& e) noexcept {
  if (e.kind == doc::StoreEventKind::Reset || e.changes.structural() || !e.changes.tunings.empty()) return true;
  return std::any_of(e.changes.params.begin(), e.changes.params.end(),
                     [](const doc::ParamRef& r) { return r.kind >= doc::ParamKind::TuningReference; });
}

void TuningChip::recheck() {
  const std::string oldText = text_;
  const Rgba oldSwatch = swatch_;
  const bool oldHas = hasSwatch_, wasStale = stale_;
  stale_ = true;
  refresh();
  if (wasStale || text_ != oldText || hasSwatch_ != oldHas || (hasSwatch_ && swatch_ != oldSwatch)) markDirty();
}

void TuningChip::setTarget(std::optional<TuningTarget> target) {
  const bool same = target.has_value() == target_.has_value() &&
                    (!target || (target->kind == target_->kind && target->clip.clip == target_->clip.clip &&
                                 target->clip.track == target_->clip.track && target->track == target_->track && target->main == target_->main));
  if (same) return;
  target_ = target;
  stale_ = true;
  markDirty();
}

void TuningChip::refresh() const {
  if (!stale_) return;
  stale_ = false;
  text_.clear();
  hasSwatch_ = false;
  if (!target_) return;
  const doc::Project& p = *ctx_.doc();
  const doc::TuningSlot* slot = doc::findTuning(p, targetTuningId(p, *target_));
  if (!slot) return;
  compact_ = compactTuningLabel(slot->def);
  text_ = slot->name;
  // TU.3: what an EDO / MOS tuning is, unless its name already says it ("31-EDO", "Tuning B: 22edo"): "Tuning B · 5L 2s"
  // (a Scala scale's name is its own description; a just intonation one's follows its settings: "Tuning B · JI").
  if ((!slot->def.scale() || slot->def.scale()->recipe) && text_.find(compact_) == std::string::npos) text_ += " \xC2\xB7 " + compact_;
  swatch_ = rgba((slot->colour.rgb >> 16) & 0xFFu, (slot->colour.rgb >> 8) & 0xFFu, slot->colour.rgb & 0xFFu);
  hasSwatch_ = true;
}

// "12", "31" (an EDO's size), "5L 2s" (a MOS's family, tuningSummary's first part), "Scala", "JI": what fits a narrow chip.
std::string compactTuningLabel(const doc::TuningDef& def) {
  if (const tu::Edo* e = def.edo()) return std::to_string(e->n());
  if (def.mos()) {
    std::string s = tuningSummary(def);
    if (const size_t dot = s.find(" \xC2\xB7"); dot != std::string::npos) s.resize(dot);
    return s;
  }
  return def.scale() != nullptr && def.scale()->recipe ? "JI" : "Scala";
}

const std::string& TuningChip::text() const {
  refresh();
  return text_;
}

void TuningChip::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th || !target_) return;
  refresh();
  const IRect r = rect();
  const VisualState v = visualState();
  Rgba fill = th->field.fill;
  if (v.pressed) fill = paint::pressOf(fill);
  else if (v.hover) fill = paint::hoverOf(fill);
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), fill, th->field.border);
  int32_t x = r.x + ctx.scale.px(6.0f);
  if (hasSwatch_) {
    const float cr = ctx.scale.exact(3.5f);
    ctx.dl.addCircleFilled({static_cast<float>(x) + cr, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f}, cr, swatch_);
    x += ctx.scale.px(11.0f);
  }
  // A small disclosure triangle on the right.
  const float tx = static_cast<float>(r.right()) - ctx.scale.exact(9.0f), ty = static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f;
  const float h = ctx.scale.exact(3.0f);
  ctx.dl.addTriangleFilled({tx - h, ty - h * 0.6f}, {tx + h, ty - h * 0.6f}, {tx, ty + h * 0.8f}, th->text.secondary);
  if (const ThemeFonts* f = ctx.res.uiFonts) {
    const IRect tr{x, r.y, std::max(0, static_cast<int32_t>(tx - h) - ctx.scale.px(4.0f) - x), r.h};
    // Too narrow for the name (a mixer strip: "12-E…", M3 review L17): its compact form ("12", "5L 2s"), the dot keeps
    // the colour (T3.x-fix-look).
    std::string_view shown = text_;
    if (ctx.res.text && ctx.res.text->measure(f->small, text_) > tr.w) shown = compact_;
    paint::text(ctx, f->small, tr, shown, th->text.primary, TextAlign::Left);
  }
}

bool TuningChip::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Down && e.button == PointerButton::Right && target_) {
    openMenu(e.pos);
    return true;
  }
  if (e.type == PointerType::Down && e.button == PointerButton::Left && target_) {
    setPressed(true);
    return true;
  }
  if (e.type == PointerType::Up && e.button == PointerButton::Left && pressedNow()) {
    setPressed(false);
    if (rect().contains(e.pos)) open();
    return true;
  }
  return false;
}

bool TuningChip::onKey(const KeyEvent& e) {
  if (e.down && (e.key == key::kReturn || e.key == ' ') && target_) {
    open();
    return true;
  }
  return false;
}

void TuningChip::open() {
  if (target_) (void)openMosWheel(*this, ctx_, *target_, rect());
}

void TuningChip::openMenu(Vec2 at) {
  if (target_) openTuningMenu(*this, ctx_, *target_, at, projectDefault_);
}

}  // namespace pq::views
