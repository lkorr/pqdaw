// QZ.1: quantizing audio clips: see pq/views/audio_clip/clip_quantize.h.

#include "pq/views/audio_clip/clip_quantize.h"

#include <cmath>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

#include "../common/transport_keys.h"
#include "pq/document/edit_clips.h"
#include "pq/views/audio_clip/clip_edits.h"
#include "pq/views/sample_analysis.h"

namespace pq::views {

using ui::RadialBinding;
using ui::RadialChoice;
using ui::RadialItem;
using ui::RadialPlace;

namespace {

struct Settings {
  int32_t division = 0;
  int32_t amount = 100;
};

Settings settingsOf(const ViewContext& ctx) { return {ctx.viewPrefs().audioQuantizeDivision, ctx.viewPrefs().audioQuantizeAmount}; }

// The clips with their samples' transients.
struct Job {
  std::vector<media::TransientsPtr> transients;  // (held: the targets' onsets)
  std::vector<doc::ops::AudioQuantizeTarget> targets;
};

std::optional<Job> jobOf(ViewContext& ctx, const ClipQuantize& what) {
  Job j;
  for (const doc::ClipRef& r : what.clips) {
    const doc::AudioClip* c = clip_edits::findAudioClip(*ctx.doc(), r);
    if (c == nullptr) continue;
    const SampleAnalysisResult* an = ctx.sampleAnalysis().get(c->sample);
    if (an == nullptr || !an->transients) {
      ctx.setStatus("Quantize: the sample's transients are not found yet (or its file is missing)");
      return std::nullopt;
    }
    j.transients.push_back(an->transients);
    j.targets.push_back({r, j.transients.back()->onsets});
  }
  if (j.targets.empty()) return std::nullopt;
  return j;
}

// The lines: the user's grid at the display's zoom, or `division` per beat.
Grid gridOf(const ViewContext& ctx, const doc::Project& p, int32_t division, double pxPerTick) {
  if (division <= 0) return Grid(ctx.grid(), p.timeline->sigMap, pxPerTick);
  GridSpec s;
  s.mode = GridMode::Fixed;
  s.tuplet = division % 3 == 0 ? uint8_t{3} : uint8_t{1};  // 3 a beat: 1/8T, 6: 1/16T
  int32_t straight = s.tuplet == 3 ? division / 3 * 2 : division;
  for (s.fixedExp = 2; straight > 1; straight /= 2) ++s.fixedExp;  // 1 a beat: 1/4
  return Grid(s, p.timeline->sigMap, 0.0);
}

doc::ops::EditResult editOf(ViewContext& ctx, const doc::Project& p, const Job& j, const ClipQuantize& what, const Settings& s) {
  return doc::ops::quantizeAudioClips(p, j.targets, gridOf(ctx, p, s.division, what.pxPerTick), s.amount, what.part, ctx.viewPrefs().defaultWarpMode);
}

// The popover: its settings, the store gesture its previews run in, the document they are made from.
struct Session {
  Session(ViewContext& c, ClipQuantize w, Job j) : ctx(c), what(std::move(w)), job(std::move(j)), set(settingsOf(c)) {}
  ViewContext& ctx;
  ClipQuantize what;
  Job job;
  Settings set;
  doc::Snapshot base;
  std::string note;  // why nothing moves

  bool begin() {
    base = ctx.store().current();
    if (const Status s = ctx.store().beginGesture("Quantize"); !s) {
      ctx.setStatus("Quantize: " + s.error().message);
      return false;
    }
    return true;
  }
  void preview() {
    const doc::ops::EditResult e = editOf(ctx, *base, job, what, set);
    note = e ? std::string() : e.error().message;
    const Status s = ctx.store().dispatchReplacing(e ? e->command : doc::Command{doc::Batch{"Quantize", {}}});
    if (!s) note = s.error().message;
  }
  void end(bool apply) {
    if (ctx.store().inGesture()) (void)(apply ? ctx.store().commitGesture() : ctx.store().cancelGesture());
    if (!apply) return;
    ViewPrefs p = ctx.viewPrefs();
    p.audioQuantizeDivision = set.division, p.audioQuantizeAmount = set.amount;
    ctx.setViewPrefs(p);
  }
};

RadialBinding valueOf(const std::shared_ptr<Session>& s, int32_t Settings::*field) {
  RadialBinding b;
  b.get = [s, field] { return static_cast<double>(s->set.*field); };
  b.set = [s, field](double v) {
    const auto n = static_cast<int32_t>(std::lround(v));
    if (s->set.*field == n) return;
    s->set.*field = n;
    s->preview();
  };
  return b;
}

}  // namespace

bool quantizeClips(ViewContext& ctx, const ClipQuantize& what) {
  const std::optional<Job> j = jobOf(ctx, what);
  if (!j) return false;
  const doc::ops::EditResult e = editOf(ctx, *ctx.doc(), *j, what, settingsOf(ctx));
  if (!e) {
    ctx.setStatus("Quantize: " + e.error().message);
    return false;
  }
  if (e->empty()) {
    ctx.setStatus("Quantize: already on the grid");
    return false;
  }
  if (const Status s = ctx.store().dispatch(e->command); !s) {
    ctx.setStatus("Quantize: " + s.error().message);
    return false;
  }
  return true;
}

ui::RadialMenu* openQuantizeSettings(ViewContext& ctx, ui::Widget& from, const ui::IRect& around, float atX, ClipQuantize what) {
  std::optional<Job> j = jobOf(ctx, what);
  if (!j) return nullptr;
  auto s = std::make_shared<Session>(ctx, std::move(what), std::move(*j));
  if (!s->begin()) return nullptr;
  std::vector<RadialItem> items;
  static constexpr const char* kLabels[] = {"Grid", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"};
  static_assert(std::size(kLabels) == std::size(ViewPrefs::kAudioQuantizeDivisions));
  std::vector<RadialChoice> lines;
  for (size_t i = 0; i < std::size(kLabels); ++i) lines.push_back({kLabels[i], ViewPrefs::kAudioQuantizeDivisions[i], {}});
  items.push_back(RadialItem::chips("grid", std::move(lines), valueOf(s, &Settings::division), RadialPlace::above(0)));
  ui::ValueSpec amount;
  amount.min = 0.0, amount.max = 100.0, amount.def = 100.0;
  amount.step = amount.keyStep = 1.0;
  amount.decimals = 0;
  amount.dragPixels = 200.0;
  amount.unit = "%";
  items.push_back(RadialItem::knob("amount", "Amount", std::move(amount), valueOf(s, &Settings::amount), RadialPlace::above(1)));
  for (const auto& [key, label] : {std::pair{"apply", "Apply Quantize"}, std::pair{"cancel", "Cancel"}}) {
    items.push_back(RadialItem::leaf(key, label));
    items.back().place = RadialPlace::above(2);
  }
  ui::RadialMenuOptions o;
  o.layout = ui::RadialLayout::Bands;
  o.bandX = atX;
  o.enterKey = "apply";
  o.keyHook = transportKeys(ctx);
  o.note = [s] { return s->note; };
  auto menu = std::make_shared<ui::RadialMenu*>(nullptr);
  o.onClosed = [s, menu] { s->end(*menu != nullptr && (*menu)->pickedKey() == "apply"); };
  ui::RadialMenu* m = ui::openRadialMenu(from, around, std::move(items), std::move(o));
  if (m == nullptr) {
    s->end(false);
    return nullptr;
  }
  *menu = m;
  s->preview();  // it shows at once
  m->refresh();
  return m;
}

}  // namespace pq::views
