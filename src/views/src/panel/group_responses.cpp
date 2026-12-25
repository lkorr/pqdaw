// EQ.4: groups' analytic responses for the displays (pq/views/panel/group_responses.h).

#include "pq/views/panel/group_responses.h"

#include <algorithm>

#include "pq/document/devices.h"
#include "pq/views/panel/element.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace {
doc::TrackId ownerOf(const doc::Project& p, doc::DeviceId device) {
  const doc::Track* t = doc::findDevice(p, device).track;
  return t != nullptr ? t->id : doc::TrackId{};
}

// VS.53: whether frozen tracks have in `now` the blocks, the automation and the cables they had in an earlier snapshot. The snapshots
// share what an edit did not touch, so that is asked by address: what was made anew counts as changed. What else a track holds (clips,
// mixer) is in no group's response. A track and a snapshot are looked at once; the cables of a snapshot too.
class FrozenSince {
public:
  explicit FrozenSince(doc::Snapshot now) : now_(std::move(now)) {}
  bool same(doc::TrackId track, const doc::Snapshot& since) {
    if (!now_ || !since || !track.valid()) return false;
    for (const Asked& a : asked_)
      if (a.track == track && a.since == since.get()) return a.same;
    const doc::Track* t = doc::findTrackPtr(*now_, track);
    const doc::Track* was = t != nullptr && t->frozen ? doc::findTrackPtr(*since, track) : nullptr;
    const bool same = was != nullptr && (was == t || (was->devices == t->devices && sameAutomation(*was, *t))) && sameCables(*t, *since);
    asked_.push_back({track, since.get(), same});
    return same;
  }

private:
  static bool sameAutomation(const doc::Track& a, const doc::Track& b) {
    const auto next = [](const doc::Track& t, size_t i) {
      while (i < t.lanes.size() && !doc::isDeviceParamKind(t.lanes[i]->param.kind)) ++i;
      return i;
    };
    size_t i = next(a, 0), j = next(b, 0);
    for (; i < a.lanes.size() && j < b.lanes.size(); i = next(a, i + 1), j = next(b, j + 1))
      if (a.lanes[i] != b.lanes[j]) return false;
    return i == a.lanes.size() && j == b.lanes.size();
  }
  bool sameCables(const doc::Track& t, const doc::Project& since) {
    if (since.wires == now_->wires) return true;
    if (!walked_ || since.wires != from_) {
      walked_ = true;
      from_ = since.wires;
      moved_.clear();
      const doc::WireList &a = doc::wiresOf(since), &b = doc::wiresOf(*now_);
      auto x = a.begin(), y = b.begin();
      while (x != a.end() || y != b.end()) {
        if (y == b.end() || (x != a.end() && x->id < y->id)) moved_.push_back(&*x), ++x;
        else if (x == a.end() || y->id < x->id) moved_.push_back(&*y), ++y;
        else {
          if (&*x != &*y && !(*x == *y)) moved_.push_back(&*x), moved_.push_back(&*y);
          ++x, ++y;
        }
      }
    }
    return std::none_of(moved_.begin(), moved_.end(), [&](const doc::Wire* w) { return doc::ownedByFrozen(t, *w); });
  }

  struct Asked {
    doc::TrackId track;
    const doc::Project* since;
    bool same;
  };
  doc::Snapshot now_;
  std::vector<Asked> asked_;
  bool walked_ = false;
  std::shared_ptr<const doc::WireList> from_;  // whose cables moved_ compares with now_'s
  std::vector<const doc::Wire*> moved_;        // new, gone or changed
};
}  // namespace

GroupResponses::GroupResponses(ViewContext& ctx) : ctx_(ctx) {}
GroupResponses::~GroupResponses() = default;

const doc::Snapshot& GroupResponses::doc() const { return ctx_.doc(); }
double GroupResponses::sampleRate() const noexcept { return ctx_.sampleRate(); }
std::span<const doc::ParamRef> GroupResponses::overrides() const noexcept { return ctx_.automationOverrides(); }
const std::vector<doc::PaintEq>& GroupResponses::paintEqs(doc::TrackId track) const { return ctx_.paintEqs(track); }

void GroupResponses::sync() {
  const uint64_t rev = ctx_.structuralRevision();
  if (ctx_.loweringProvided()) {
    // EQ.4b: the app's compile lowers; its lowering of the current structure, once it is here, replaces what was
    // prepared. Until then (a structural edit the compile has not caught up with) the entries prepared before stay:
    // the displays keep their curves (their controls still follow the document), groups new in the edit wait.
    doc::Snapshot from;
    std::shared_ptr<const doc::LoweredProject> low = ctx_.currentLowering(&from);
    if (!low) {
      waiting_ = revision_ != rev || !lowered_;
      return;
    }
    if (low == lowered_) return;
    // Another compile at the same structure (new tables, sends) changes no response: kept, unless some were not
    // prepared (an error: tried again with it).
    const bool errors = std::any_of(entries_.begin(), entries_.end(), [](const Entry& e) { return !e.error.empty(); }) ||
                        std::any_of(transfers_.begin(), transfers_.end(), [](const TransferEntry& e) { return !e.error.empty(); });
    if (revision_ == rev && lowered_ && !waiting_ && !errors) {
      lowered_ = std::move(low);
      return;
    }
    revision_ = rev;
    lowered_ = std::move(low);
    lowerError_.clear();
    waiting_ = false;
    clear();
    return;
  }
  // No app (tests, scenes): one lowering of the document here, once per structural revision a display asks at.
  waiting_ = false;
  if (revision_ == rev) return;
  revision_ = rev;
  lowered_.reset();
  lowerError_.clear();
  lowerTried_ = false;
  clear();
}

void GroupResponses::clear() {
  // VS.53: a frozen track that plays its render is not in the app's lowering, and nothing in it can change: what was prepared of it
  // while it was, or by itself (want), stays.
  FrozenSince frozen(ctx_.loweringProvided() ? doc() : nullptr);
  const auto keep = [&](auto& list) {
    for (auto& e : list) e.of = frozen.same(e.track, e.of) ? doc() : nullptr;  // (asked again after the next edit, it is one step away)
    std::erase_if(list, [](const auto& e) { return e.of == nullptr; });
  };
  std::erase_if(entries_, [](const Entry& e) { return !e.error.empty(); });
  std::erase_if(transfers_, [](const TransferEntry& e) { return !e.error.empty(); });
  keep(entries_);
  keep(transfers_);
  keep(alone_);
  series_.clear();
}

const doc::LoweredProject* GroupResponses::aloneOf(doc::TrackId track) {
  const doc::Snapshot& now = doc();
  const doc::Track* t = ctx_.loweringProvided() && now && track.valid() ? doc::findTrackPtr(*now, track) : nullptr;
  if (t == nullptr || !t->frozen) return nullptr;
  // (clear() has looked at it for the structure there is now)
  const auto a = std::find_if(alone_.begin(), alone_.end(), [&](const Alone& x) { return x.track == track; });
  if (a != alone_.end()) return a->lowered.get();
  if (!askTrack_) return nullptr;
  alone_.push_back({track, now, now, nullptr});
  askTrack_(now, track);
  return nullptr;
}

void GroupResponses::setTrackLowering(const doc::Snapshot& of, doc::TrackId track, std::shared_ptr<const doc::LoweredProject> lowered) {
  const auto a = std::find_if(alone_.begin(), alone_.end(), [&](const Alone& x) { return x.track == track && x.asked != nullptr && x.asked == of; });
  if (a == alone_.end()) return;  // (it was unfrozen meanwhile)
  a->asked = nullptr;
  a->lowered = std::move(lowered);
  if (a->lowered != nullptr) {  // what was not prepared is, when it is drawn
    const auto its = [&](const auto& e) { return !e.error.empty() && e.track == track; };
    std::erase_if(entries_, its);
    std::erase_if(transfers_, its);
  }
  series_.clear();  // (a band not known then was waited for: now it is there, or left out)
  ctx_.responsesArrived();
}

bool GroupResponses::lowerHere() {
  const doc::Snapshot& snap = ctx_.doc();
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  if (!ctx_.loweringProvided() && !lowerTried_ && snap && lib != nullptr) {
    lowerTried_ = true;
    doc::LowerOptions lo;
    lo.library = &lib->library();
    lo.devices = lib;
    lo.clipSlotOf = [](doc::TrackId) { return 0u; };
    auto low = doc::lower(*snap, lo);
    ++lowerings_;
    if (low) lowered_ = std::make_shared<const doc::LoweredProject>(std::move(*low));
    else lowerError_ = low.error().message;
  }
  return lowered_ && lib != nullptr && snap;
}

GroupResponses::Entry* GroupResponses::find(doc::DeviceId g) noexcept {
  for (Entry& e : entries_)
    if (e.group == g) return &e;
  return nullptr;
}

bool GroupResponses::mayPrepare() noexcept {
  if (pace_ == Pace::All || (pace_ == Pace::Portion && (portion_ == 0 || portionMs_ < portionMax_))) return true;
  ++putOffs_;
  ++uses_;  // (SW.P7: who asked is drawn afresh)
  return false;
}

bool GroupResponses::want(std::span<const doc::DeviceId> groups) {
  sync();
  std::vector<doc::DeviceId>& missing = scratchMissing_;
  missing.clear();
  for (const doc::DeviceId g : groups)
    if (g.valid() && find(g) == nullptr && std::find(missing.begin(), missing.end(), g) == missing.end()) missing.push_back(g);
  if (missing.empty() || waiting_) return true;  // (waiting: prepared once the compile of the new structure is here)
  if (!mayPrepare()) return false;
  const Prepared timed(*this);
  const bool lowered = lowerHere();
  const doc::Snapshot& snap = ctx_.doc();
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  const size_t first = entries_.size();
  for (const doc::DeviceId g : missing) {
    Entry e;
    e.group = g;
    if (snap) e.track = ownerOf(*snap, g);
    e.response = std::make_unique<doc::GroupResponse>();
    entries_.push_back(std::move(e));
  }
  if (!lowered) {
    for (size_t k = first; k < entries_.size(); ++k)
      entries_[k].error = lowerError_.empty() ? std::string("no document or device library") : lowerError_;
    return true;
  }
  std::vector<doc::GroupEvaluator*> out;
  out.reserve(missing.size());
  for (size_t k = first; k < entries_.size(); ++k) out.push_back(entries_[k].response.get());
  const std::vector<Status> st = doc::GroupResponse::prepareMany(*snap, *lowered_, *lib, missing, out);
  for (size_t k = 0; k < st.size(); ++k) {
    Entry& e = entries_[first + k];
    if (!st[k]) e.error = st[k].error().message;
    else e.updated = e.of = snap;  // (prepare read the controls of this snapshot)
  }
  // VS.53: those of frozen tracks, each track once (one inference for all of its groups).
  std::vector<doc::TrackId> seen;
  for (size_t k = first; k < entries_.size(); ++k) {
    const doc::TrackId track = entries_[k].track;
    if (entries_[k].error.empty() || std::find(seen.begin(), seen.end(), track) != seen.end()) continue;
    seen.push_back(track);
    const doc::LoweredProject* alone = aloneOf(track);
    if (alone == nullptr) continue;
    std::vector<Entry*> own;
    std::vector<doc::DeviceId> ids;
    out.clear();
    for (size_t j = k; j < entries_.size(); ++j)
      if (Entry& e = entries_[j]; !e.error.empty() && e.track == track) own.push_back(&e), ids.push_back(e.group), out.push_back(e.response.get());
    const std::vector<Status> theirs = doc::GroupResponse::prepareMany(*snap, *alone, *lib, ids, out);
    for (size_t j = 0; j < own.size(); ++j)
      if (theirs[j]) own[j]->error.clear(), own[j]->updated = own[j]->of = snap;
  }
  return true;
}

doc::GroupResponse* GroupResponses::get(doc::DeviceId group) {
  ++uses_;  // SW.P7
  sync();
  Entry* e = find(group);
  if (e == nullptr) {
    want(std::span<const doc::DeviceId>(&group, 1));
    e = find(group);
  }
  if (e == nullptr || !e->error.empty()) return nullptr;
  const doc::Snapshot& snap = ctx_.doc();
  if (snap && e->updated != snap) {
    e->response->update(*snap);
    e->updated = snap;
    if (!waiting_) e->of = snap;  // (its values moved; a structure the compile is behind of may be another than it was prepared from)
  }
  holdDriven(*e->response);
  return e->response.get();
}

void GroupResponses::holdDriven(doc::GroupEvaluator& e) noexcept {
  const std::span<const doc::Binding> driven = e.driven();
  for (uint32_t i = 0; i < driven.size(); ++i) {
    const std::optional<double> g = positions_ != nullptr ? positions_->ghostPosition(driven[i]) : std::nullopt;
    sawGhost_ = sawGhost_ || g.has_value();
    // BR.A: at the knob means where the target SHOWS it (an automated control at its envelope's value while playing, a
    // macro-mapped one at its macro's), not the stored value: the solid curve follows automation as the knob does.
    const double shown = positions_ != nullptr ? std::clamp(positions_->position(driven[i]), 0.0, 1.0) : -1.0;
    (void)e.setLive(i, ghost_ && g ? *g : shown);
  }
}

namespace {
bool isDiagonal(const GroupResponses::Curve& c) noexcept {
  if (c.in != c.out) return false;
  const size_t w = c.in, ww = w * w, n = c.h.size() / ww;
  for (size_t k = 0; k < n; ++k)
    for (size_t i = 0; i < w; ++i)
      for (size_t j = 0; j < w; ++j)
        if (i != j && c.h[k * ww + i * w + j] != std::complex<double>(0.0)) return false;
  return true;
}
}  // namespace

void GroupResponses::fitSections(doc::GroupResponse& r, std::span<const double> hz, double rate, Cached& c) noexcept {
  using Cx = std::complex<double>;
  c.fit = Fit::None;
  const size_t in = c.curve.in, out = c.curve.out, per = in * out;
  if (per > kFitEntries || hz.size() < 64) return;
  // Eight of the caller's frequencies: five the section is made from (they come first), three it is checked at.
  constexpr uint32_t kMade = 5, kSpread = graph::kFitPoints;
  constexpr uint32_t kOrder[kSpread] = {0, 2, 3, 5, 7, 1, 4, 6};
  double at[kSpread];
  graph::FitPoint p[kSpread];
  Cx h[kSpread * kFitEntries], one[kSpread];
  for (uint32_t i = 0; i < kSpread; ++i) {
    at[i] = hz[(2 * kOrder[i] + 1) * hz.size() / (2 * kSpread)];
    p[i] = graph::fitPoint(at[i], rate);
  }
  c.curve.kind = r.evaluate(at, rate, h);
  solved_ += kSpread;
  if (c.curve.kind == graph::ResponseKind::Unavailable) return;
  double peaks[3 * kFitEntries];
  uint32_t numPeaks = 0;
  for (size_t e = 0; e < per; ++e) {
    for (uint32_t i = 0; i < kSpread; ++i) one[i] = h[i * per + e];
    // (a stereo band's two channels are one section)
    size_t same = 0;
    for (; same < e; ++same) {
      uint32_t i = 0;
      while (i < kSpread && h[i * per + same] == one[i]) ++i;
      if (i == kSpread) break;
    }
    c.same[e] = static_cast<uint8_t>(same);
    if (same < e) {
      c.sections[e] = c.sections[same];
      continue;
    }
    const std::optional<graph::SecondOrder> f = graph::fitSecondOrder(std::span(p, kMade), std::span<const Cx>(one, kMade));
    if (!f || !graph::matches(*f, std::span(p + kMade, kSpread - kMade), std::span<const Cx>(one + kMade, kSpread - kMade))) return;
    c.sections[e] = *f;
    double sharp[3];
    const uint32_t n = f->peak(rate, sharp);
    std::copy_n(sharp, n, peaks + numPeaks);
    numPeaks += n;
  }
  // … and where it is sharpest, which none of those may be near.
  if (numPeaks != 0) {
    Cx hp[3 * kFitEntries * kFitEntries];
    if (r.evaluate(std::span<const double>(peaks, numPeaks), rate, hp) == graph::ResponseKind::Unavailable) return;
    solved_ += numPeaks;
    for (uint32_t i = 0; i < numPeaks; ++i) {
      const graph::FitPoint q = graph::fitPoint(peaks[i], rate);
      for (size_t e = 0; e < per; ++e)
        if (!graph::matches(c.sections[e], std::span(&q, 1), std::span<const Cx>(hp + i * per + e, 1))) return;
    }
  }
  c.fit = Fit::Found;
}

void GroupResponses::drawSections(std::span<const double> hz, uint64_t key, double rate, Cached& c) {
  FitGrid* g = nullptr;
  for (FitGrid& x : fitGrids_)
    if (x.key == key && x.rate == rate && x.points.size() == hz.size() && x.first == hz.front() && x.last == hz.back()) g = &x;
  if (g == nullptr) {
    g = &fitGrids_[nextFitGrid_++ % fitGrids_.size()];
    g->key = key;
    g->rate = rate;
    g->first = hz.front();
    g->last = hz.back();
    g->points.resize(hz.size());
    for (size_t k = 0; k < hz.size(); ++k) g->points[k] = graph::fitPoint(hz[k], rate);
  }
  const size_t per = static_cast<size_t>(c.curve.in) * c.curve.out;
  bool crossed = false;
  for (size_t e = 0; e < per; ++e) {
    const graph::SecondOrder f = c.sections[e];
    std::complex<double>* h = c.curve.h.data() + e;
    const std::ptrdiff_t back = static_cast<std::ptrdiff_t>(e) - c.same[e];  // (stereo: right is left, and nothing crosses)
    crossed = crossed || (!f.zero() && e / c.curve.out != e % c.curve.out);
    if (f.zero())
      for (size_t k = 0; k < g->points.size(); ++k, h += per) *h = 0.0;
    else if (back != 0)
      for (size_t k = 0; k < g->points.size(); ++k, h += per) *h = h[-back];
    else
      for (size_t k = 0; k < g->points.size(); ++k, h += per) *h = f.at(g->points[k]);
  }
  c.curve.diagonal = c.curve.in == c.curve.out && !crossed;
}

const GroupResponses::Curve* GroupResponses::curve(doc::DeviceId group, std::span<const double> hz, uint64_t key) {
  doc::GroupResponse* r = get(group);
  if (r == nullptr) return nullptr;
  Entry& e = *find(group);
  const double rate = sampleRate();
  // The slot of this key at these values (bug-mod-ghost: the stamp holds the live positions by value, so the knob's
  // curve and the ghost's are two slots of one key, and a group no ghost moves shares one), else the least recently
  // used one.
  const uint64_t stamp = r->stamp();
  Cached* c = &e.cached[0];
  for (Cached& x : e.cached)
    if (x.curve.version != 0 && x.key == key && x.stamp == stamp && x.points == hz.size() && x.rate == rate) {
      x.used = ++uses_;
      return &x.curve;
    } else if (x.used < c->used) {
      c = &x;
    }
  c->used = ++uses_;
  Curve& out = c->curve;
  out.in = std::max<uint16_t>(1, r->inChannels());
  out.out = std::max<uint16_t>(1, r->outChannels());
  out.h.resize(hz.size() * out.in * out.out);
  // VS.45: one section per channel pair? Another grid at these values knows already.
  const Cached* known = nullptr;
  for (const Cached& x : e.cached)
    if (&x != c && x.fit != Fit::Untried && x.curve.version != 0 && x.stamp == stamp && x.rate == rate) known = &x;
  if (known != nullptr) {
    c->fit = known->fit;
    c->sections = known->sections;
    c->same = known->same;
    out.kind = known->curve.kind;
  } else {
    fitSections(*r, hz, rate, *c);
  }
  if (c->fit == Fit::Found) {
    drawSections(hz, key, rate, *c);
  } else {
    out.kind = r->evaluate(hz, rate, out.h);
    solved_ += hz.size();
    out.diagonal = isDiagonal(out);
  }
  ++evaluations_;
  out.version = ++versions_;
  c->stamp = r->stamp();
  c->key = key;
  c->points = hz.size();
  c->rate = rate;
  return &out;
}

void GroupResponses::multiplyRested(Series& s, std::span<const Curve* const> cs, std::span<const uint64_t> vs, size_t size) {
  using Cx = std::complex<double>;
  // cs holds the members with a curve: where each stands in vs.
  scratchPlace_.clear();
  for (uint32_t i = 0; i < vs.size(); ++i)
    if (vs[i] != 0) scratchPlace_.push_back(i);
  const size_t w = s.curve.in, ww = w * w;
  // Good while everything in it still is what it was. It is made again when something in it moved, or when enough came to rest beside it.
  bool good = s.resting.size() == vs.size() && s.rest.size() == size;
  uint32_t rested = 0, beside = 0;
  for (size_t i = 0; i < vs.size(); ++i) {
    rested += scratchRested_[i];
    if (!good) continue;
    if (s.resting[i] != 0) good = s.resting[i] == vs[i];
    else beside += scratchRested_[i];
  }
  if (!good || beside >= kRestAgain) {
    s.resting.assign(vs.size(), 0);
    if (rested >= 2) {
      s.rest.assign(size, Cx(0.0));
      for (size_t k = 0; k < size; k += ww)
        for (size_t i = 0; i < ww; i += w + 1) s.rest[k + i] = 1.0;
      for (size_t m = 0; m < cs.size(); ++m) {
        if (scratchRested_[scratchPlace_[m]] == 0) continue;
        s.resting[scratchPlace_[m]] = vs[scratchPlace_[m]];
        const Cx* h = cs[m]->h.data();
        for (size_t k = 0; k < size; k += ww)
          for (size_t i = 0; i < ww; i += w + 1) s.rest[k + i] *= h[k + i];
      }
    } else {
      s.rest.clear();  // (nearly all move: nothing to keep)
    }
  }
  if (!s.rest.empty()) {
    std::copy(s.rest.begin(), s.rest.end(), s.curve.h.begin());
    return;
  }
  std::fill(s.curve.h.begin(), s.curve.h.end(), Cx(0.0));
  for (size_t k = 0; k < size; k += ww)
    for (size_t i = 0; i < ww; i += w + 1) s.curve.h[k + i] = 1.0;
}

const GroupResponses::Curve* GroupResponses::series(doc::DeviceId name, std::span<const doc::DeviceId> members,
                                                    std::span<const uint8_t> passes, std::span<const double> hz, uint64_t key) {
  std::vector<const Curve*>& cs = scratchCurves_;
  std::vector<uint64_t>& vs = scratchVersions_;
  cs.clear();
  vs.clear();
  bool unknown = false;
  for (size_t i = 0; i < members.size(); ++i) {
    const Curve* c = curve(members[i], hz, key);
    if (c != nullptr && c->kind == graph::ResponseKind::Unavailable) c = nullptr;
    // EQ.4b: a member new in a structural edit the compile has not caught up with passes through until it is here (the
    // others' knobs still move the curve). VS.53: one whose response is not known is left out, and the rest is Approximate.
    if (c == nullptr && !waiting() && !(i < passes.size() && passes[i] != 0)) unknown = true;
    if (c != nullptr) cs.push_back(c);
    vs.push_back(c != nullptr ? c->version : 0);
  }
  if ((waiting() || unknown) && cs.empty() && !members.empty()) return nullptr;  // (nothing prepared yet, or known: no curve, not a flat one)
  for (size_t i = 0; i + 1 < cs.size(); ++i)
    if (cs[i]->out != cs[i + 1]->in) return nullptr;
  Series* s = nullptr;  // (looked for now: the first member may have found a new structure, and nothing prepared before it is left)
  const uint64_t skey = modeKey(key);  // bug-mod-ghost
  for (Series& x : series_)
    if (x.name == name && x.key == skey) s = &x;
  if (s == nullptr) {
    series_.push_back({});
    s = &series_.back();
    s->name = name;
    s->key = skey;
  }
  Curve& out = s->curve;
  if (out.version != 0 && s->versions == vs && out.h.size() == hz.size() * out.in * out.out) return &out;
  scratchRested_.assign(vs.size(), 0);  // (which members are as they were the last time)
  if (s->versions.size() == vs.size())
    for (size_t i = 0; i < vs.size(); ++i) scratchRested_[i] = vs[i] != 0 && vs[i] == s->versions[i] ? 1 : 0;
  s->versions = vs;
  out.in = cs.empty() ? 1 : cs.front()->in;
  out.out = cs.empty() ? 1 : cs.back()->out;
  out.diagonal = false;
  out.kind = unknown ? graph::ResponseKind::Approximate : graph::ResponseKind::Exact;
  for (const Curve* c : cs)
    if (c->kind == graph::ResponseKind::Approximate) out.kind = graph::ResponseKind::Approximate;
  const size_t n = hz.size();
  out.h.resize(n * out.in * out.out);  // (every branch below writes all of it)
  using Cx = std::complex<double>;
  if (cs.empty()) {
    for (size_t k = 0; k < n; ++k) out.h[k] = 1.0;  // (nothing in the series: In = Out)
  } else if (std::all_of(cs.begin(), cs.end(), [&](const Curve* c) { return c->in == out.in && c->out == out.in; }) && out.in <= 4) {
    // The usual chain: every member W × W (W = 1: mono, 2: stereo). In place, member after member, points inner.
    const size_t w = out.in, ww = w * w;
    // SW.P4: every member diagonal (independent channels): the product is the diagonals' (w multiplies a point, not
    // w³ multiply-adds; a stereo chain's product was ~half of a 32-band EQ's drag frame).
    const bool diagonal = std::all_of(cs.begin(), cs.end(), [](const Curve* c) { return c->diagonal; });
    out.diagonal = diagonal;
    if (diagonal) multiplyRested(*s, cs, vs, n * ww);
    else std::copy(cs.front()->h.begin(), cs.front()->h.begin() + static_cast<std::ptrdiff_t>(n * ww), out.h.begin());
    for (size_t m = diagonal ? 0 : 1; m < cs.size(); ++m) {
      if (diagonal && s->resting[scratchPlace_[m]] != 0) continue;  // (in the product already)
      const Cx* hm = cs[m]->h.data();
      Cx* acc = out.h.data();
      if (w == 1) {
        for (size_t k = 0; k < n; ++k) acc[k] *= hm[k];
        continue;
      }
      if (diagonal) {
        for (size_t k = 0; k < n; ++k, acc += ww, hm += ww)
          for (size_t i = 0; i < ww; i += w + 1) acc[i] *= hm[i];
        continue;
      }
      for (size_t k = 0; k < n; ++k, acc += ww, hm += ww)
        for (size_t i = 0; i < w; ++i) {
          Cx row[4];
          for (size_t j = 0; j < w; ++j) {
            Cx sum = acc[i * w] * hm[j];
            for (size_t x = 1; x < w; ++x) sum += acc[i * w + x] * hm[x * w + j];
            row[j] = sum;
          }
          for (size_t j = 0; j < w; ++j) acc[i * w + j] = row[j];
        }
    }
  } else {
    // Any channel counts that chain: per point acc (in × width) · H (width × out'), member after member.
    std::vector<Cx>& acc = scratchH_;
    std::vector<Cx>& next = scratchNext_;
    for (size_t k = 0; k < n; ++k) {
      const Curve& c0 = *cs.front();
      acc.assign(c0.h.begin() + static_cast<std::ptrdiff_t>(k * c0.in * c0.out), c0.h.begin() + static_cast<std::ptrdiff_t>((k + 1) * c0.in * c0.out));
      size_t width = c0.out;
      for (size_t m = 1; m < cs.size(); ++m) {
        const Curve& c = *cs[m];
        next.resize(static_cast<size_t>(out.in) * c.out);
        for (size_t i = 0; i < out.in; ++i)
          for (size_t j = 0; j < c.out; ++j) {
            Cx sum = 0.0;
            for (size_t x = 0; x < width; ++x) sum += acc[i * width + x] * c.at(k, static_cast<uint16_t>(x), static_cast<uint16_t>(j));
            next[i * c.out + j] = sum;
          }
        width = c.out;
        acc.swap(next);
      }
      std::copy(acc.begin(), acc.end(), out.h.begin() + static_cast<std::ptrdiff_t>(k * out.in * out.out));
    }
  }
  out.version = ++versions_;
  return &out;
}

doc::GroupTransfer* GroupResponses::transfer(doc::DeviceId group) {
  ++uses_;  // SW.P7
  sync();
  TransferEntry* e = nullptr;
  for (TransferEntry& x : transfers_)
    if (x.group == group) e = &x;
  if (e == nullptr) {
    if (waiting_ || !group.valid()) return nullptr;  // (prepared once the compile of the new structure is here)
    if (!mayPrepare()) return nullptr;
    const Prepared timed(*this);
    transfers_.push_back({});
    e = &transfers_.back();
    e->group = group;
    if (doc()) e->track = ownerOf(*doc(), group);
    e->transfer = std::make_unique<doc::GroupTransfer>();
    if (!lowerHere()) {
      e->error = lowerError_.empty() ? std::string("no document or device library") : lowerError_;
    } else {
      Status st = e->transfer->prepare(*ctx_.doc(), *lowered_, *ctx_.deviceLibrary(), group);
      if (!st)
        if (const doc::LoweredProject* alone = aloneOf(e->track)) st = e->transfer->prepare(*ctx_.doc(), *alone, *ctx_.deviceLibrary(), group);  // VS.53
      if (!st) e->error = st.error().message;
      else e->updated = e->of = ctx_.doc();  // (prepare read the controls of this snapshot)
    }
  }
  if (!e->error.empty()) return nullptr;
  const doc::Snapshot& snap = ctx_.doc();
  if (snap && e->updated != snap) {
    e->transfer->update(*snap);
    e->updated = snap;
    if (!waiting_) e->of = snap;  // (as in get)
  }
  holdDriven(*e->transfer);
  return e->transfer.get();
}

const GroupResponses::TransferCurve* GroupResponses::transferCurve(doc::DeviceId group, std::span<const float> xs, uint64_t key, bool* late) {
  const uint64_t putOffs = putOffs_;
  doc::GroupTransfer* t = transfer(group);
  if (late != nullptr) *late = putOffs_ != putOffs;
  if (t == nullptr) return nullptr;
  TransferEntry* e = nullptr;
  for (TransferEntry& x : transfers_)
    if (x.group == group) e = &x;
  const double rate = sampleRate();
  TransferEntry::Cached& m = e->cached[ghost_ ? 1 : 0];  // bug-mod-ghost: the knob's and the ghost's apart
  if (m.curve.version != 0 && m.stamp == t->stamp() && m.key == key && m.points == xs.size() && m.rate == rate)
    return &m.curve;
  TransferCurve& c = m.curve;
  c.out = std::max<uint16_t>(1, t->outChannels());
  c.y.resize(xs.size() * c.out);
  c.kind = t->evaluate(xs, rate, c.y);
  c.version = ++versions_;
  ++transferEvaluations_;
  m.stamp = t->stamp();
  m.key = key;
  m.points = xs.size();
  m.rate = rate;
  return &c;
}

std::string GroupResponses::why(doc::DeviceId group) const {
  for (const Entry& e : entries_)
    if (e.group == group) return e.error;
  return waiting() ? "waiting for the compile" : "not asked for";
}

}  // namespace pq::views
