#include "source_eq.h"

#include <algorithm>
#include <utility>

#include "eq_shape.h"

namespace pq::views::visualizer {

namespace {
bool same(const std::shared_ptr<const doc::PaintEq>& a, const doc::PaintEq& b) noexcept { return a->id == b.id && *a == b; }

// `was`, a state of `is`, as it is divided out of a print to which `is` is applied: what is unknown now is left out of it (it is
// left out of `is` too), and what was unknown then is what it is now (so it cancels out). Itself where that changes nothing.
std::shared_ptr<const doc::PaintEq> comparable(const std::shared_ptr<const doc::PaintEq>& was, const doc::PaintEq& is) {
  if (!was->active || !is.active) return was;  // (one of them does nothing at all: that is known)
  std::shared_ptr<doc::PaintEq> out;
  const auto mine = [&]() -> doc::PaintEq& {
    if (out == nullptr) out = std::make_shared<doc::PaintEq>(*was);
    return *out;
  };
  if (was->outputKnown != is.outputKnown) {
    doc::PaintEq& o = mine();
    o.outputKnown = is.outputKnown, o.outputDb = is.outputDb;
  }
  if (was->mixKnown != is.mixKnown) {
    doc::PaintEq& o = mine();
    o.mixKnown = is.mixKnown, o.mix = is.mix;
  }
  for (size_t i = 0; i < was->bands.size(); ++i) {
    const auto now = std::find_if(is.bands.begin(), is.bands.end(), [&](const doc::PaintBand& b) { return b.id == was->bands[i].id; });
    if (now != is.bands.end() && now->known != was->bands[i].known) mine().bands[i] = *now;
  }
  if (out == nullptr) return was;
  return out;
}
}  // namespace

SourceEqs::Shape SourceEqs::shapeOf(std::shared_ptr<const doc::PaintEq> eq, double rate, const LaneTime& time) {
  Shape out{std::move(eq), nullptr, nullptr};
  if (!out.eq->tells()) return out;
  auto shape = std::make_shared<const EqShape>(*out.eq, rate);
  if (!shape->acts().empty()) out.gain = gainHeard(shape, time);
  if (out.eq->form == doc::EqForm::Plain) out.mark = std::move(shape);
  return out;
}

bool SourceEqs::readNow(const doc::Project& p, doc::TrackId track, double rate, const LaneTime& time, bool again, Entry& e) const {
  const doc::Track* t = doc::findTrackPtr(p, track);
  if (e.rate != rate || !(e.time == time)) e = {}, e.rate = rate, e.time = time, again = true;
  if (!again && t == e.track) return false;
  e.track = t;
  Shapes is;
  std::vector<RowGainPtr> gains, marks;
  std::vector<doc::PaintEq> eqs = doc::paintEqs(p, track);
  doc::playKnobs(eqs, overridden_);
  for (doc::PaintEq& eq : eqs) {
    const auto among = [&](const Shapes& list) -> const Shape* {
      for (const Shape& x : list)
        if (same(x.eq, eq)) return &x;
      return nullptr;
    };
    // (back to what it was once, an undo: that one's object)
    const Shape* had = among(e.is);
    if (had == nullptr) had = among(e.known);
    is.push_back(had != nullptr ? *had : shapeOf(std::make_shared<const doc::PaintEq>(std::move(eq)), rate, time));
    Shape& now = is.back();
    if (now.mark == nullptr && now.eq->form == doc::EqForm::Plain) now.mark = std::make_shared<const EqShape>(*now.eq, rate);
    gains.push_back(now.gain), marks.push_back(now.mark);
  }
  if (is.size() == e.is.size() && std::equal(is.begin(), is.end(), e.is.begin(), [](const Shape& a, const Shape& b) { return a.eq == b.eq; })) return false;
  e.is = std::move(is);
  e.now = gainProduct(std::move(gains)), e.marks = gainProduct(std::move(marks));
  return true;
}

// `then` of every state in the log. An EQ that could not be told at all then or cannot be now is what it is now in both.
void SourceEqs::readThen(const PaintLog& log, Entry& e) {
  const auto find = [](const Shapes& list, doc::DeviceId id) -> const Shape* {
    for (const Shape& x : list)
      if (x.eq->id == id) return &x;
    return nullptr;
  };
  Shapes known;
  std::vector<std::vector<RowGainPtr>> all;
  auto then = std::make_shared<PrintedGains>();
  for (const PaintState& state : log) {
    std::vector<RowGainPtr> parts;
    for (const std::shared_ptr<const doc::PaintEq>& heard : state.eqs) {
      const Shape* is = find(e.is, heard->id);
      if (is != nullptr && !is->eq->tells()) continue;
      if (is != nullptr && !heard->tells()) {
        if (is->gain != nullptr) parts.push_back(is->gain);
        continue;
      }
      const std::shared_ptr<const doc::PaintEq> eq = is != nullptr ? comparable(heard, *is->eq) : heard;
      const Shape* s = nullptr;
      for (const Shapes* list : {&known, &e.known, &e.is})
        for (const Shape& x : *list)
          if (s == nullptr && (x.eq == eq || ((list == &e.is || eq != heard) && same(x.eq, *eq)))) s = &x;
      const Shape shape = s != nullptr ? *s : shapeOf(eq, e.rate, e.time);
      if (shape.gain != nullptr) parts.push_back(shape.gain);
      if (std::none_of(known.begin(), known.end(), [&](const Shape& x) { return x.eq == eq || x.eq == shape.eq; }))
        known.push_back({s != nullptr && eq != heard ? s->eq : eq, shape.gain, shape.mark});
    }
    // (the same as in the last look: the same object, so that nothing made of it is made again)
    const size_t i = all.size();
    const bool kept = e.then != nullptr && i < e.parts.size() && e.parts[i] == parts;
    then->push_back({state.revision, kept ? (*e.then)[i].gain : gainProduct(parts)});
    all.push_back(std::move(parts));
  }
  e.known = std::move(known);
  e.parts = std::move(all);
  if (e.then == nullptr || *e.then != *then) e.then = std::move(then);
}

void SourceEqs::apply(const doc::Snapshot& p, double sampleRate, std::span<const doc::ParamRef> overridden, std::span<const VisualizerSource> all,
                      std::span<const uint32_t> which, doc::TrackId container, std::span<PrintPicture::Source> out) {
  const bool again = doc_ == nullptr || doc_->wires != p->wires || !std::equal(overridden.begin(), overridden.end(), overridden_.begin(), overridden_.end());
  overridden_.assign(overridden.begin(), overridden.end());
  std::unordered_map<uint32_t, Entry> next;
  for (size_t i = 0; i < which.size(); ++i) {
    const VisualizerSource& s = all[which[i]];
    if (s.paint == nullptr) continue;
    const auto was = of_.find(s.track.value);
    Entry e = was != of_.end() ? std::move(was->second) : Entry{};
    const bool others = readNow(*p, s.track, sampleRate, LaneTime(p->timeline, s.late), again || was == of_.end(), e);
    if (others || e.log != s.paint || e.then == nullptr) readThen(*s.paint, e), e.log = s.paint;
    out[i].now = e.now, out[i].then = e.then;
    next.emplace(s.track.value, std::move(e));
  }
  of_ = std::move(next);
  if (container != whole_) container_ = {};
  whole_ = container;
  containerMoved_ = container.valid() && readNow(*p, container, sampleRate, {}, again, container_);
  doc_ = p;
}

RowGainPtr SourceEqs::marked(doc::TrackId track) const noexcept {
  if (track == whole_) return container_.marks;
  const auto e = of_.find(track.value);
  return e != of_.end() ? e->second.marks : nullptr;
}

void SourceEqs::applyThen(std::shared_ptr<const PaintLog> heard) {
  if (heard == nullptr) {
    container_.log = nullptr, container_.then = nullptr;
    return;
  }
  if (containerMoved_ || container_.log != heard || container_.then == nullptr) readThen(*heard, container_), container_.log = std::move(heard);
}

bool SourceEqs::moved(const doc::Project& p, std::span<const doc::ParamRef> overridden) const noexcept {
  if (doc_ == nullptr || (of_.empty() && !whole_.valid())) return false;
  if (!std::equal(overridden.begin(), overridden.end(), overridden_.begin(), overridden_.end())) return true;
  if (doc_->wires != p.wires) return true;
  if (doc_->timeline != p.timeline && (!container_.time.none() || std::any_of(of_.begin(), of_.end(), [](const auto& x) { return !x.second.time.none(); }))) return true;  // (a tempo)
  if (whole_.valid() && doc::findTrackPtr(p, whole_) != container_.track) return true;
  return std::any_of(of_.begin(), of_.end(), [&](const auto& x) { return doc::findTrackPtr(p, doc::TrackId{x.first}) != x.second.track; });
}

}  // namespace pq::views::visualizer
