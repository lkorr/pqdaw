// VS.31: visualizer_clips.h describes it.
#include "visualizer_clips.h"

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <utility>

#include "pq/dsp/print_store.h"

namespace pq::app {

namespace {

// So far beside a clip its sound may be printed: half a long window of the analysis, and what its attack smears.
constexpr Ticks kBeside = 16 * dsp::PrintStore::kColumnTicks;
constexpr Ticks kRings = 64 * kPpq;  // a tail is looked for so far behind its clip
constexpr Ticks kNever = std::numeric_limits<Ticks>::max() / 2;

using Tracks = std::unordered_map<uint32_t, const doc::Track*>;
Tracks tracksOf(const doc::Project& p) {
  Tracks out;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { out.emplace(t.id.value, &t); });
  return out;
}
const doc::Track* find(const Tracks& tracks, uint32_t id) {
  const auto it = tracks.find(id);
  return it != tracks.end() ? it->second : nullptr;
}
template <class F>
void sounding(const doc::Track* t, F&& f) {
  if (t == nullptr || !t->active) return;
  for (const doc::ClipSlot& c : doc::playedClips(*t))
    if (c.active()) f(c);
}

// `track` and all it is heard in, or (`up`) all that are heard in it.
std::vector<uint32_t> through(const RevisionTracker::Edges& edges, uint32_t track, bool up) {
  std::vector<uint32_t> out{track};
  for (size_t i = 0; i < out.size(); ++i)
    for (const auto& [from, to] : edges)
      if (const uint32_t next = up ? from : to; (up ? to : from) == out[i] && std::find(out.begin(), out.end(), next) == out.end()) out.push_back(next);
  return out;
}

// Where a print has active clips, by any track that is heard in it: sorted, apart from each other.
using Spans = std::vector<std::pair<Ticks, Ticks>>;
class Cover {
public:
  Cover(const Tracks& tracks, const RevisionTracker::Edges& edges) : tracks_(tracks), edges_(edges) {}
  const Spans& of(uint32_t print) {
    const auto [it, fresh] = spans_.try_emplace(print);
    if (!fresh) return it->second;
    Spans all;
    for (const uint32_t t : through(edges_, print, true)) sounding(find(tracks_, t), [&](const doc::ClipSlot& c) { all.push_back({c.start(), c.end()}); });
    std::sort(all.begin(), all.end());
    Spans& out = it->second;
    for (const auto& s : all)
      if (out.empty() || s.first > out.back().second) out.push_back(s);
      else out.back().second = std::max(out.back().second, s.second);
    return out;
  }

private:
  const Tracks& tracks_;
  const RevisionTracker::Edges& edges_;
  std::unordered_map<uint32_t, Spans> spans_;
};

}  // namespace

uint32_t ClipPrints::idOf(const Place& p, bool gone) {
  const auto it = std::find_if(known_.rbegin(), known_.rend(), [&](const Known& k) { return k.place == p; });
  if (it != known_.rend()) {
    it->gone = gone;
    return it->id;
  }
  if (known_.size() == kMostKnown) known_.erase(known_.begin());
  known_.push_back({next_, p, gone});
  return next_++;
}

void ClipPrints::forget(uint32_t id) {
  std::erase_if(known_, [&](const Known& k) { return k.id == id && k.gone; });  // (it may be back)
}

std::vector<ClipStep> ClipPrints::changed(const doc::Snapshot& before, const doc::Snapshot& now, const RevisionTracker::Edges& edges) {
  std::vector<ClipStep> out;
  const RevisionTracker::Edges old = std::exchange(edges_, edges);
  if (before == nullptr || now == nullptr) return out;
  const Tracks was = tracksOf(*before), is = tracksOf(*now);

  // Nearly every edit leaves the clips alone, and one that does not moves a few of a track's.
  const std::vector<doc::ClipSlot> none;
  std::vector<Place> left, came;
  const auto differ = [&](uint32_t id, const doc::Track* a, const doc::Track* b) {
    const std::vector<doc::ClipSlot>&x = a != nullptr && a->active ? doc::playedClips(*a) : none, &y = b != nullptr && b->active ? doc::playedClips(*b) : none;
    const auto same = [](const doc::ClipSlot& c, const doc::ClipSlot& d) { return c.id == d.id && c.clip == d.clip && c.audio == d.audio; };
    size_t head = 0, tail = 0;
    const size_t most = std::min(x.size(), y.size());
    while (head < most && same(x[head], y[head])) ++head;
    while (tail < most - head && same(x[x.size() - 1 - tail], y[y.size() - 1 - tail])) ++tail;
    const auto places = [&](const std::vector<doc::ClipSlot>& v) {
      std::vector<Place> all;
      for (size_t i = head; i < v.size() - tail; ++i)
        if (v[i].active() && v[i].length() > 0) all.push_back({id, v[i].id, v[i].start(), v[i].end()});
      return all;
    };
    const std::vector<Place> p = places(x), q = places(y);
    for (const Place& c : p)
      if (std::find(q.begin(), q.end(), c) == q.end()) left.push_back(c);
    for (const Place& c : q)
      if (std::find(p.begin(), p.end(), c) == p.end()) came.push_back(c);
  };
  for (const auto& [id, t] : was) differ(id, t, find(is, id));
  for (const auto& [id, t] : is)
    if (find(was, id) == nullptr) differ(id, nullptr, t);
  if (left.empty() && came.empty()) return out;

  Cover then(was, old), there(is, edges);
  const auto leaves = [&](uint32_t id, const Place& g, uint32_t uncovered, Ticks lo, Ticks hi, bool first) {
    std::vector<uint32_t> prints = through(old, g.track, false);
    if (!first)
      for (const uint32_t t : through(edges, g.track, false))
        if (std::find(prints.begin(), prints.end(), t) == prints.end()) prints.push_back(t);
    const std::vector<uint32_t> hears = through(edges, g.track, false);
    for (const uint32_t print : prints) {
      ClipStep s;
      s.left = true, s.track = print, s.clipTrack = g.track, s.id = id, s.uncovered = uncovered, s.first = first;
      s.start = g.start, s.end = g.end;
      if (print != g.track)
        for (const uint32_t t : through(edges, print, true))
          if (t != print && std::find(prints.begin(), prints.end(), t) == prints.end() && std::find(hears.begin(), hears.end(), t) == hears.end()) s.others.push_back(t);
      const Spans &now1 = there.of(print), &then1 = then.of(print);
      const auto ends = [](const std::pair<Ticks, Ticks>& a, Ticks t) { return a.second <= t; };
      auto next = std::lower_bound(now1.begin(), now1.end(), lo, ends);
      bool any = false;
      if (lo == hi && (next == now1.end() || next->first > lo)) {
        s.tail = any = true;
        s.early = s.from = s.to = lo, s.until = next != now1.end() ? next->first : kNever;
        out.push_back(s);
      }
      for (Ticks at = lo; at < hi;) {
        if (next != now1.end() && next->first <= at) {
          at = (next++)->second;
          continue;
        }
        const Ticks free = next != now1.end() ? next->first : kNever, last = next != now1.begin() ? std::prev(next)->second : 0;
        s.from = at, s.to = std::min(free, hi);
        s.cutLeft = at > 0 && last == at, s.cutRight = free <= hi;
        s.early = at == g.start ? std::max({at - kBeside, last, Ticks{0}}) : at;
        s.until = s.to == g.end ? free : s.to;
        const auto by = std::lower_bound(then1.begin(), then1.end(), std::max<Ticks>(at - kBeside, 0), ends);
        s.joined = at != g.start || (by != then1.end() && by->first < at);  // (else it goes on itself from before `at`)
        out.push_back(s);
        s.first = false, any = true;  // (once in a print)
        at = free;
      }
      if (!any && first) {
        s.from = s.to = s.early = s.until = lo;
        out.push_back(s);
      }
    }
  };
  std::vector<std::pair<uint32_t, Place>> gone;
  for (const Place& p : left) gone.push_back({idOf(p, true), p});
  for (const auto& [id, p] : gone) leaves(id, p, id, p.start, p.end, true);
  // What lay under it: a clip that went from there before, printed then, and seen until now as one from before that edit.
  for (const auto& [over, p] : gone)
    for (const Known& k : known_) {
      if (!k.gone || std::any_of(gone.begin(), gone.end(), [&](const auto& g) { return g.first == k.id; })) continue;
      if (const Ticks lo = std::max(p.start, k.place.start), hi = std::min(p.end, k.place.end); lo < hi) leaves(k.id, k.place, over, lo, hi, false);
      else if (p.start >= k.place.end && p.start - k.place.end < kRings) leaves(k.id, k.place, over, p.start, p.start, false);
    }
  std::unordered_map<uint32_t, size_t> depth;
  for (const ClipStep& s : out)
    if (const auto [it, fresh] = depth.try_emplace(s.track); fresh) it->second = through(edges, s.track, true).size();
  std::stable_sort(out.begin(), out.end(), [&](const ClipStep& a, const ClipStep& b) { return depth[a.track] < depth[b.track]; });

  for (const Place& p : came) {
    ClipStep s;
    s.clipTrack = p.track, s.id = idOf(p, false);
    for (const uint32_t t : through(edges, p.track, false)) s.track = t, out.push_back(s);
  }
  return out;
}

}  // namespace pq::app
