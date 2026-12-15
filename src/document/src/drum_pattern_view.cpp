// DR.4: the Drum Sequencer's bar for its panel (pq/document/note_pattern.h drumPattern).
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/core/meter_grouping.h"
#include "pq/document/drum_kit.h"
#include "pq/document/lower.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_pattern.h"
#include "pq/document/region_groove.h"
#include "pq/engine/drum_seq.h"

namespace pq::doc {

namespace {

// The rows top to bottom: cymbals, keepers, percussion, toms (high → low), snare, kick.
struct DrumRowSpec {
  engine::DrumRole role;
  const char* name;
};
constexpr DrumRowSpec kDrumRows[] = {
    {engine::DrumRole::Crash, "Crash"},  {engine::DrumRole::Ride, "Ride"},   {engine::DrumRole::Bell, "Bell"},
    {engine::DrumRole::OpenHat, "Open"}, {engine::DrumRole::Hat, "Hat"},     {engine::DrumRole::Shaker, "Shaker"},
    {engine::DrumRole::Perc2, "Perc 2"}, {engine::DrumRole::Perc, "Perc 1"}, {engine::DrumRole::Tom, "Tom"},
    {engine::DrumRole::Snare, "Snare"},  {engine::DrumRole::Kick, "Kick"},
};

}  // namespace

DrumPattern drumPattern(const Project& p, DeviceId device, Ticks at, int32_t barInPhrase, float gateVelocity, double bpm,
                        const RegionWarps* warps) {
  DrumPattern out;
  const DeviceLoc loc = findDevice(p, device);
  if (loc.device == nullptr || loc.track == nullptr) return out;
  const NoteDeviceType* type = noteDeviceTypeOf(*loc.device);
  if (type == nullptr || type->stage != NoteStageKind::DrumSequencer) return out;
  out.valid = true;
  engine::DrumSeqParams params;
  for (size_t k = 0; k < type->params.size() && k < static_cast<size_t>(engine::DrumSeqParamId::Count); ++k)
    engine::setDrumSeqStageParam(params, static_cast<engine::DrumSeqParamId>(k),
                                 static_cast<float>(noteDeviceValue(*loc.device, type->params[k])));
  params.pattern = engine::sanitized(params.pattern);
  out.phrase = std::max(params.pattern.phrase, 1);
  out.bar = ((barInPhrase % out.phrase) + out.phrase) % out.phrase;
  // What the stage plays from: the image (the kit, the groove's figures), the bar's cycle at `at`, its steps' played
  // places through the track's warp (pq/engine/drum_seq.h: the same functions).
  const std::shared_ptr<const engine::DrumSeqImage> image = drumSeqImage(p, loc.track->id, device);
  const engine::DrumSeqKit& kit = image->kit;
  out.kit = !kit.empty();
  engine::DrumCycleShape shape;
  engine::drumCycleAt(*image, p.timeline ? &p.timeline->sigMap : nullptr, at, shape);
  // DF.2: the caller's compile (cached per groove version), else the track's groove alone compiled here
  RegionWarps own;
  if (warps == nullptr) {
    const RegionWarps::Key key = RegionWarps::keyOfTrack(p, loc.track->id);
    if (!key.users.empty()) own = RegionWarps(key);
  }
  const RegionWarps& regions = warps != nullptr ? *warps : own;
  // GL.1: per Follow (Both, Bar, Beat) the steps' played ticks; the figure is Both's, each hit sits on its drum's
  using Steps = std::array<double, engine::kDrumMaxSteps + 1>;
  std::array<Steps, kWarpFollowCount> stepsOf{};
  for (int32_t f = 0; f < kWarpFollowCount; ++f) {
    const TimeWarp warp = regions.noteWarp(loc.track->id, static_cast<WarpFollow>(f));
    Steps& st = stepsOf[static_cast<size_t>(f)];
    for (int32_t k = 0; k < shape.n; ++k)
      st[static_cast<size_t>(k)] = engine::drumStepTick(shape, warp, shape.start + shape.src[static_cast<size_t>(k)]);
    st[static_cast<size_t>(shape.n)] = engine::drumStepTick(shape, warp, shape.start + shape.length);
  }
  const Steps& stepAt = stepsOf[0];
  const double t0 = stepAt[0], t1 = stepAt[static_cast<size_t>(shape.n)];
  if (!(t1 > t0)) return out;
  out.beats = shape.beats;
  bool classes = false;
  for (int32_t k = 0; k < shape.n; ++k) {
    out.steps.push_back(static_cast<float>((stepAt[static_cast<size_t>(k)] - t0) / (t1 - t0)));
    out.cls.push_back(shape.cls[static_cast<size_t>(k)]);
    classes = classes || shape.cls[static_cast<size_t>(k)] != 0;
  }
  out.figure = std::to_string(shape.n) + (classes ? " steps, long + short" : " steps");
  // GL.6: the frame the bar plays (its groups, the grouping inside the beats) and the meter in the figure line
  const engine::DrumFrame frame =
      engine::drumSeqFrame(shape.beats, shape.sub, shape.compound, shape.n, params, barInPhrase, 1000.0);
  out.sub = frame.sub > 1 ? frame.sub : 1;
  for (int32_t k = 0; k < frame.groups.count; ++k) out.groups.push_back(frame.groups.size[static_cast<size_t>(k)]);
  for (int32_t k = 0; k < frame.subGroups.count; ++k) out.subGroups.push_back(frame.subGroups.size[static_cast<size_t>(k)]);
  // DF.2: the beats where they play — the grid's own steps, else the written beat through the same warp as the steps
  {
    const int32_t beats = std::max(out.beats, 1);
    const bool grid = static_cast<int32_t>(out.steps.size()) == beats * out.sub;
    const TimeWarp both = regions.noteWarp(loc.track->id, WarpFollow::Both);
    out.beatAt.resize(static_cast<size_t>(beats) + 1);
    for (int32_t b = 0; b < beats; ++b) {
      float x = static_cast<float>(b) / static_cast<float>(beats);
      if (grid) x = out.steps[static_cast<size_t>(b * out.sub)];
      else if (!shape.straight)
        x = static_cast<float>((engine::drumStepTick(shape, both, shape.start + shape.length * b / beats) - t0) / (t1 - t0));
      out.beatAt[static_cast<size_t>(b)] = std::clamp(x, 0.0f, 1.0f);
    }
    out.beatAt.back() = 1.0f;
  }
  if (!shape.straight) {
    std::string meter = std::to_string(shape.beats);
    if (out.sub > 1) meter += " \xC3\x97 " + std::to_string(out.sub);  // ×
    bool twos = true;  // (all twos says nothing the beat count does not: as grooveMeterLabel)
    for (int32_t k = 0; k < frame.groups.count; ++k) twos = twos && frame.groups.size[static_cast<size_t>(k)] == 2;
    if (frame.groups.count >= 2 && !twos) {
      MeterGrouping g;
      g.count = frame.groups.count;
      for (int32_t k = 0; k < g.count; ++k) g.size[static_cast<size_t>(k)] = frame.groups.size[static_cast<size_t>(k)];
      char buf[64];
      meter += " \xC2\xB7 " + std::string(buf, formatGrouping(g, buf));  // ·
    }
    out.figure += " \xC2\xB7 " + meter;
  }
  out.beatsCapped = shape.capped;
  if (shape.capped)  // said, not silent: the pattern's beat grid is not the bar's
    out.figure += ", bar has more than " + std::to_string(engine::kDrumMaxBeats) + " beats: read as " + std::to_string(shape.beats);
  const double barMs = static_cast<double>(shape.length) / static_cast<double>(kPpq) * 60000.0 / std::max(bpm, 1.0);
  // The rows: the roles that have a pad (each Tom pad its own row, the highest first).
  struct RowAt {
    engine::DrumRole role;
    uint8_t tom;
  };
  std::vector<RowAt> rowOf;
  for (const DrumRowSpec& r : kDrumRows) {
    if (r.role == engine::DrumRole::Tom) {
      for (uint8_t t = 0; t < kit.toms && t < engine::kDrumSeqMaxToms; ++t) {
        out.rows.push_back({kit.toms > 1 ? "Tom " + std::to_string(t + 1) : std::string("Tom"), kit.tomKey[t], {}, static_cast<int32_t>(r.role)});
        rowOf.push_back({r.role, t});
      }
    } else if (kit.key[static_cast<size_t>(r.role)] >= 0) {
      out.rows.push_back({r.name, kit.key[static_cast<size_t>(r.role)], {}, static_cast<int32_t>(r.role)});
      rowOf.push_back({r.role, 0});
    }
  }
  if (!out.kit) return out;
  // The bar: the phrase's bars up to it (what one bar tells the next: a fill's landing, a tied crash), each the
  // stage's own bar function.
  auto fig = std::make_unique<engine::DrumFigure>();
  auto bar = std::make_unique<engine::DrumBar>();
  engine::DrumCarry carry;
  for (int32_t b = 0; b <= out.bar; ++b)
    if (!engine::drumSeqBar(shape, stepAt.data(), barMs, params, gateVelocity, kit, b, carry, *fig, *bar)) return out;
  out.fill = bar->fill;
  const uint8_t lastTom = kit.toms > 0 ? static_cast<uint8_t>(std::min<uint32_t>(kit.toms, engine::kDrumSeqMaxToms) - 1) : uint8_t{0};
  for (int32_t i = 0; i < bar->count; ++i) {
    const engine::DrumEvent& e = bar->events[static_cast<size_t>(i)];
    size_t row = rowOf.size();
    for (size_t r = 0; r < rowOf.size(); ++r)
      if (rowOf[r].role == e.role && (e.role != engine::DrumRole::Tom || rowOf[r].tom == std::min(e.tomIndex, lastTom))) row = r;
    if (row == rowOf.size()) continue;  // the role has no pad
    const auto ps = static_cast<size_t>(std::clamp<int32_t>(e.step >= 0 ? e.step : e.parentStep, 0, shape.n - 1));
    const Steps& on = stepsOf[static_cast<size_t>(params.follow[static_cast<size_t>(e.role)])];
    double nominal = on[ps];
    if (e.step < 0) nominal += static_cast<double>(std::clamp(e.parentFrac, 0.0f, 1.0f)) * (on[ps + 1] - nominal);
    DrumPatternHit h;
    const auto role = static_cast<size_t>(e.role);  // DS.2: the drum's Nudge and Level, as the stage plays them
    h.x = static_cast<float>(std::clamp((nominal - t0) / (t1 - t0) + static_cast<double>(e.offsetMs + params.nudgeMs[role]) / barMs, 0.0, 1.0));
    h.velocity = std::clamp(e.velocity * params.level[role], 0.0f, 1.0f);
    h.step = e.step;
    h.fill = (e.flags & engine::kDrumEventFill) != 0;
    h.ghost = (e.flags & (engine::kDrumEventGhost | engine::kDrumEventKeeperGhost)) != 0;
    if (h.fill) out.fillFrom = out.fillFrom < 0.0f ? h.x : std::min(out.fillFrom, h.x);
    out.rows[row].hits.push_back(h);
    ++out.count;
  }
  return out;
}

std::vector<std::string> drumGroupingChoices(const Project& p, DeviceId device) {
  std::vector<std::string> out;
  const DeviceLoc loc = findDevice(p, device);
  if (loc.device == nullptr || loc.track == nullptr) return out;
  const NoteDeviceType* type = noteDeviceTypeOf(*loc.device);
  if (type == nullptr || type->stage != NoteStageKind::DrumSequencer) return out;
  Ticks at = 0;
  if (const GrooveSlot* gs = trackGroove(p, loc.track->id); gs != nullptr && gs->enabled && !gs->sections.empty())
    at = gs->sections.front().range.start;
  const std::shared_ptr<const engine::DrumSeqImage> image = drumSeqImage(p, loc.track->id, device);
  engine::DrumCycleShape shape;
  engine::drumCycleAt(*image, p.timeline ? &p.timeline->sigMap : nullptr, at, shape);
  auto text = [](const MeterGrouping& g) {
    char buf[64];
    return std::string(buf, formatGrouping(g, buf));
  };
  const int32_t n = shape.beats;
  out.push_back("Auto \xC2\xB7 " + text(grouping(n, groupingDefault(n, false, shape.compound))));
  out.push_back("Vary");
  for (int32_t i = 0; i < groupingCount(n) && i < kMaxGroupingChoices; ++i) out.push_back(text(grouping(n, i)));
  return out;
}

}  // namespace pq::doc
