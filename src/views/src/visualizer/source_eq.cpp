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

bool SourceEqs::readNow(const doc::Project& p, const EqsOf& eqsOf, doc::TrackId track, double rate, const LaneTime& time, bool again, Entry& e) const {
  const doc::Track* t = doc::findTrackPtr(p, track);
  if (e.rate != rate || !(e.time == time)) e = {}, e.rate = rate, e.time = time, again = true;
  if (!again && t == e.track) return false;
  e.track = t;
  Shapes is;
  std::vector<RowGainPtr> gains, marks;
  const std::shared_ptr<const doc::TrackEqs> read = eqsOf(track);
  e.beyond = read->beyond;
  std::vector<doc::PaintEq> played;  // … by the knobs that are overridden
  if (!overridden_.empty()) played = read->eqs, doc::playKnobs(played, overridden_);
  for (const doc::PaintEq& eq : overridden_.empty() ? read->eqs : played) {
    const auto among = [&](const Shapes& list) -> const Shape* {
      for (const Shape& x : list)
        if (same(x.eq, eq)) return &x;
      return nullptr;
    };
    // (back to what it was once, an undo: that one's object)
    const Shape* had = among(e.is);
    if (had == nullptr) had = among(e.known);
    is.push_back(had != nullptr ? *had : shapeOf(std::make_shared<const doc::PaintEq>(eq), rate, time));
    Shape& now = is.back();
    if (now.mark == nullptr && now.eq->form == doc::EqForm::Plain) now.mark = std::make_shared<const EqShape>(*now.eq, rate);
    gains.push_back(now.gain), marks.push_back(now.mark);
  }
  const doc::PaintMixer mixer = doc::paintMixer(p, track, overridden_);
  const bool edited = is.size() != e.is.size() || !std::equal(is.begin(), is.end(), e.is.begin(), [](const Shape& a, const Shape& b) { return a.eq == b.eq; });
  if (!edited && mixer == e.mixer) return false;
  if (edited) {
    e.is = std::move(is);
    e.eqs = gainProduct(std::move(gains)), e.marks = gainProduct(std::move(marks));
  }
  if (!(mixer == e.mixer)) {
    // (back to what it was: that one's object)
    const auto had = std::find_if(e.faders.begin(), e.faders.end(), [&](const auto& x) { return x.first == mixer; });
    e.fader = had != e.faders.end() ? had->second : gainFlat(mixer.sides());
    e.mixer = mixer;
  }
  e.now = gainProduct({e.eqs, e.fader});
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
  std::vector<std::pair<doc::PaintMixer, RowGainPtr>> faders;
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
    // What cannot be brought back is left as it was printed: as if the volume or the pan had been where it is now. (To nothing it can be turned down.)
    const doc::PaintMixer was = state.mixer.comparable(e.mixer);
    RowGainPtr fader = was == state.mixer || e.mixer.power() > 0.0 ? e.fader : nullptr;
    if (!(was == e.mixer)) {
      const auto one = [&](const auto& x) { return x.first == was; };
      if (const auto here = std::find_if(faders.begin(), faders.end(), one); here != faders.end()) {
        fader = here->second;
      } else {
        const auto had = std::find_if(e.faders.begin(), e.faders.end(), one);
        fader = had != e.faders.end() ? had->second : gainFlat(was.sides());
        faders.push_back({was, fader});
      }
    }
    if (fader != nullptr) parts.push_back(std::move(fader));
    // (the same as in the last look: the same object, so that nothing made of it is made again)
    const size_t i = all.size();
    const bool kept = e.then != nullptr && i < e.parts.size() && e.parts[i] == parts;
    then->push_back({state.revision, kept ? (*e.then)[i].gain : gainProduct(parts)});
    all.push_back(std::move(parts));
  }
  e.known = std::move(known);
  if (e.fader != nullptr && std::none_of(faders.begin(), faders.end(), [&](const auto& x) { return x.first == e.mixer; })) faders.push_back({e.mixer, e.fader});
  e.faders = std::move(faders);
  e.parts = std::move(all);
  if (e.then == nullptr || *e.then != *then) e.then = std::move(then);
}

void SourceEqs::apply(const doc::Snapshot& p, const EqsOf& eqsOf, double sampleRate, std::span<const doc::ParamRef> overridden, std::span<const VisualizerSource> all,
                      std::span<const uint32_t> which, doc::TrackId container, std::span<PrintPicture::Source> out) {
  const bool every = doc_ == nullptr || !std::equal(overridden.begin(), overridden.end(), overridden_.begin(), overridden_.end());
  // (VS.27: a stroke that makes a band, or a depth, moves cables of one track. The EQs of the others are what they were.)
  const doc::MovedCables cables(every ? *p : *doc_, *p);
  const auto again = [&](doc::TrackId track, const Entry& e) {
    const doc::Track* const t = every ? nullptr : doc::findTrackPtr(*p, track);
    return t == nullptr || cables.at(*t, e.beyond);
  };
  overridden_.assign(overridden.begin(), overridden.end());
  std::unordered_map<uint32_t, Entry> next;
  for (size_t i = 0; i < which.size(); ++i) {
    const VisualizerSource& s = all[which[i]];
    if (s.paint == nullptr) continue;
    const auto was = of_.find(s.track.value);
    Entry e = was != of_.end() ? std::move(was->second) : Entry{};
    const bool others = readNow(*p, eqsOf, s.track, sampleRate, LaneTime(p->timeline, s.late), again(s.track, e) || was == of_.end(), e);
    if (others || e.log != s.paint || e.then == nullptr) readThen(*s.paint, e), e.log = s.paint;
    out[i].now = e.now, out[i].then = e.then;
    next.emplace(s.track.value, std::move(e));
  }
  of_ = std::move(next);
  faders_ = doc::groupFaders(*p, container, overridden_);
  for (size_t i = 0; i < which.size(); ++i) out[i].over = faders_.of(all[which[i]].track);
  if (container != whole_) container_ = {};
  whole_ = container;
  containerMoved_ = container.valid() && readNow(*p, eqsOf, container, sampleRate, {}, again(container, container_), container_);
  doc_ = p;
}

RowGainPtr SourceEqs::marked(doc::TrackId track) const noexcept {
  if (track == whole_) return container_.marks;
  const auto e = of_.find(track.value);
  return e != of_.end() ? e->second.marks : nullptr;
}

bool SourceEqs::behindEqs(doc::TrackId track, RowGainPtr& out) const noexcept {
  const auto e = of_.find(track.value);
  if (e == of_.end() || !e->second.mixer.known) return false;
  doc::PaintMixer centre = e->second.mixer;
  centre.pan = 0.0f, centre.law = doc::PanMode::Balance, centre.panKnown = true;
  if (!e->second.mixer.tells(centre)) return false;
  out = e->second.eqs;
  return true;
}

void SourceEqs::applyThen(std::shared_ptr<const PaintLog> heard) {
  const bool in = heard != nullptr;  // (then the container's own fader is in what is shown)
  if (!in) container_.log = nullptr, container_.then = nullptr;
  else if (containerMoved_ || container_.log != heard || container_.then == nullptr) readThen(*heard, container_), container_.log = std::move(heard);
  // (the same numbers: the same objects, or whoever has them would begin anew)
  over_ = in ? faders_.above : faders_.above * faders_.own;
  const doc::SideGains both = over_.lean() == 0.0f ? over_ : doc::SideGains{};
  const bool moved = !(both == (outside_ != nullptr ? *outside_->flat() : doc::SideGains{}));
  if (moved) outside_ = gainFlat(both);
  const RowGainPtr eqs = in ? nullptr : container_.eqs;
  if (moved || eqs != eqsIn_) together_ = gainProduct({eqs, outside_}), eqsIn_ = eqs;
}

bool SourceEqs::moved(const doc::Project& p, std::span<const doc::ParamRef> overridden) const noexcept {
  if (doc_ == nullptr || (of_.empty() && !whole_.valid())) return false;
  if (!std::equal(overridden.begin(), overridden.end(), overridden_.begin(), overridden_.end())) return true;
  if (doc_->wires != p.wires) return true;
  if (doc_->timeline != p.timeline && (!container_.time.none() || std::any_of(of_.begin(), of_.end(), [](const auto& x) { return !x.second.time.none(); }))) return true;  // (a tempo)
  if (whole_.valid() && doc::findTrackPtr(p, whole_) != container_.track) return true;
  if ((doc_->tracks != p.tracks || doc_->master != p.master) && doc::groupFaders(p, whole_, overridden) != faders_) return true;
  return std::any_of(of_.begin(), of_.end(), [&](const auto& x) { return doc::findTrackPtr(p, doc::TrackId{x.first}) != x.second.track; });
}

}  // namespace pq::views::visualizer
