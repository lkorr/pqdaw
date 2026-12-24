// VS.34: paint_mixer.h describes it.
#include "pq/document/paint_mixer.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "pq/document/model.h"

namespace pq::doc {

namespace {
const LanePtr* laneOf(const Track& t, ParamKind kind) {
  const auto l = std::find_if(t.lanes.begin(), t.lanes.end(), [&](const LanePtr& x) { return x->param == ParamRef::track(kind, t.id) && !x->points.empty(); });
  return l != t.lanes.end() ? &*l : nullptr;
}

bool mixes(const PanMatrix& g) noexcept { return g.lr != 0.0 || g.rl != 0.0; }

// By how many dB the pan of `now` lets more of a side through than that of `was` did; nothing: what was printed at the one cannot be made the other's.
std::optional<double> panRaise(const PaintMixer& was, const PaintMixer& now) noexcept {
  if (was.panKnown != now.panKnown) return std::nullopt;
  if (was.law == now.law && was.pan == now.pan) return 0.0;
  if (!was.panKnown) return std::nullopt;  // (a lane, by another law)
  const PanMatrix a = panMatrix(was.law, was.pan), b = panMatrix(now.law, now.pan);
  if (a.ll == b.ll && a.rl == b.rl && a.lr == b.lr && a.rr == b.rr) return 0.0;  // (at the centre Balance and True Stereo are the same)
  if (mixes(a) || mixes(b)) return std::nullopt;
  const double quiet = std::min(a.ll, a.rr), loud = std::max(a.ll, a.rr), quietNow = a.ll < a.rr ? b.ll : b.rr, loudNow = a.ll < a.rr ? b.rr : b.ll;
  static const double kUnder = std::pow(10.0, -PaintMixer::kMostUnderDb / 20.0);
  constexpr double kNothing = 1e-6;  // (−120 dB; hard over is not quite 0 by a cosine)
  if (quiet < kUnder * loud && quietNow * loud > quiet * loudNow + kNothing * loud * loudNow) return std::nullopt;
  return 20.0 * std::log10(std::max({loudNow / loud, quiet > kNothing * loud ? quietNow / quiet : 0.0, 1e-9}));
}
}  // namespace

float SideGains::lean() const noexcept {
  const float more = right - left, both = right + left;
  return std::fabs(more) > 1e-5f * both ? more / both : 0.0f;  // (what rounding leaves of two equal ones is none)
}

SideGains SideGains::without(const SideGains& was) const noexcept {
  const bool l = was.left > 0.0f, r = was.right > 0.0f;
  if (!l && !r) return *this;
  const float a = l ? left / was.left : right / was.right;
  return {a, r ? right / was.right : a};
}

double PaintMixer::power() const noexcept { return mute || !(volumeDb > kMinVolumeDb) ? 0.0 : std::pow(10.0, 0.1 * static_cast<double>(std::min(volumeDb, kMaxVolumeDb))); }

SideGains PaintMixer::sides() const noexcept {
  const double p = power();
  const PanMatrix g = panKnown ? panMatrix(law, pan) : PanMatrix{};
  if (mixes(g)) return {static_cast<float>(p), static_cast<float>(p)};
  const auto side = [&](double by) { return by * by > 1e-12 ? static_cast<float>(p * by * by) : 0.0f; };  // (kNothing)
  return {side(g.ll), side(g.rr)};
}

bool PaintMixer::tells(const PaintMixer& now) const noexcept {
  if (now.known && now.power() == 0.0) return true;
  double raise = 0.0;
  if (volumeDb != now.volumeDb || mute != now.mute || known != now.known) {
    if (!now.known || !known || !(power() > 0.0)) return false;
    raise = double{std::min(now.volumeDb, kMaxVolumeDb)} - double{std::min(volumeDb, kMaxVolumeDb)};
  }
  const std::optional<double> pans = panRaise(*this, now);
  return pans && raise + *pans <= kMostRaiseDb;
}

PaintMixer PaintMixer::comparable(const PaintMixer& now) const noexcept {
  PaintMixer out = *this;
  if (!known || !now.known || !(power() > 0.0)) out.volumeDb = now.volumeDb, out.mute = now.mute, out.known = now.known;
  if (!panRaise(*this, now)) out.pan = now.pan, out.law = now.law, out.panKnown = now.panKnown;
  return out;
}

PaintMixer paintMixer(const Project& p, TrackId track, std::span<const ParamRef> overridden) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return {};
  PaintMixer m{t->mixer.volumeDb, t->mixer.mute, true, std::clamp(t->mixer.pan, -1.0f, 1.0f), t->mixer.panMode, true};
  const auto played = [&](ParamKind kind) {
    return laneOf(*t, kind) != nullptr && !std::binary_search(overridden.begin(), overridden.end(), ParamRef::track(kind, track));
  };
  if (played(ParamKind::TrackVolume)) m.volumeDb = 0.0f, m.known = false;
  if (played(ParamKind::TrackMute)) m.mute = false, m.known = false;
  else if (m.mute) m.known = true;  // (whatever plays the volume)
  if (played(ParamKind::TrackPan)) m.pan = 0.0f, m.panKnown = false;
  return m;
}

Project withoutPaintMixer(Project p, TrackId track) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return p;
  const Mixer made;
  if (t->mixer.volumeDb == made.volumeDb && t->mixer.mute == made.mute && t->mixer.pan == made.pan && t->mixer.panMode == made.panMode) return p;
  auto next = std::make_shared<Track>(*t);
  next->mixer.volumeDb = made.volumeDb, next->mixer.mute = made.mute, next->mixer.pan = made.pan, next->mixer.panMode = made.panMode;
  const auto put = [&](auto&& self, std::vector<TrackPtr>& list) -> bool {
    for (TrackPtr& x : list) {
      if (x->id == track) {
        x = next;
        return true;
      }
      if (x->children.empty()) continue;
      std::vector<TrackPtr> children = x->children;
      if (!self(self, children)) continue;
      auto g = std::make_shared<Track>(*x);
      g->children = std::move(children);
      x = std::move(g);
      return true;
    }
    return false;
  };
  if (!put(put, p.tracks) && !put(put, p.returns) && p.master && p.master->id == track) p.master = next;
  return p;
}

bool dimsMembers(const Track& t) noexcept { return t.kind == TrackKind::Group; }

SideGains GroupFaders::of(TrackId track) const noexcept {
  const auto x = std::find_if(under.begin(), under.end(), [&](const auto& u) { return u.first == track; });
  return x != under.end() ? x->second : SideGains{};
}

GroupFaders groupFaders(const Project& p, TrackId container, std::span<const ParamRef> overridden) {
  GroupFaders out;
  const auto fader = [&](const Track& t) { return dimsMembers(t) ? paintMixer(p, t.id, overridden).sides() : SideGains{}; };
  SideGains master;
  if (p.master != nullptr) {
    master = fader(*p.master);
    if (p.master->id == container) out.own = std::exchange(master, SideGains{});
  }
  const auto walk = [&](auto&& self, const std::vector<TrackPtr>& list, TrackId parent, const SideGains& into) -> void {
    for (const TrackPtr& t : list) {
      const Output& o = t->mixer.output;
      const bool in = o.kind == OutputKind::Default || (o.kind == OutputKind::Track && o.track == parent);
      const SideGains heard = in || !parent.valid() ? into : master;
      if (!heard.one()) out.under.push_back({t->id, heard});
      if (t->children.empty()) continue;
      SideGains inside = heard * fader(*t);
      if (t->id == container) out.own = fader(*t), out.above = heard, inside = {};
      self(self, t->children, t->id, inside);
    }
  };
  walk(walk, p.tracks, {}, master);
  walk(walk, p.returns, {}, master);
  return out;
}

}  // namespace pq::doc
