// EQ.4: groups' analytic responses for the displays (pq/views/panel/group_responses.h).

#include "pq/views/panel/group_responses.h"

#include <algorithm>

#include "pq/document/devices.h"
#include "pq/views/panel/element.h"
#include "pq/views/view_context.h"

namespace pq::views {

GroupResponses::GroupResponses(ViewContext& ctx) : ctx_(ctx) {}
GroupResponses::~GroupResponses() = default;

const doc::Snapshot& GroupResponses::doc() const { return ctx_.doc(); }
double GroupResponses::sampleRate() const noexcept { return ctx_.sampleRate(); }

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
  entries_.clear();
  series_.clear();
  transfers_.clear();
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

void GroupResponses::want(std::span<const doc::DeviceId> groups) {
  sync();
  std::vector<doc::DeviceId>& missing = scratchMissing_;
  missing.clear();
  for (const doc::DeviceId g : groups)
    if (g.valid() && find(g) == nullptr && std::find(missing.begin(), missing.end(), g) == missing.end()) missing.push_back(g);
  if (missing.empty() || waiting_) return;  // (waiting: prepared once the compile of the new structure is here)
  const bool lowered = lowerHere();
  const doc::Snapshot& snap = ctx_.doc();
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  const size_t first = entries_.size();
  for (const doc::DeviceId g : missing) {
    Entry e;
    e.group = g;
    e.response = std::make_unique<doc::GroupResponse>();
    entries_.push_back(std::move(e));
  }
  if (!lowered) {
    for (size_t k = first; k < entries_.size(); ++k)
      entries_[k].error = lowerError_.empty() ? std::string("no document or device library") : lowerError_;
    return;
  }
  std::vector<doc::GroupEvaluator*> out;
  out.reserve(missing.size());
  for (size_t k = first; k < entries_.size(); ++k) out.push_back(entries_[k].response.get());
  const std::vector<Status> st = doc::GroupResponse::prepareMany(*snap, *lowered_, *lib, missing, out);
  for (size_t k = 0; k < st.size(); ++k) {
    Entry& e = entries_[first + k];
    if (!st[k]) e.error = st[k].error().message;
    else e.updated = snap;  // (prepare read the controls of this snapshot)
  }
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
  out.kind = r->evaluate(hz, rate, out.h);
  out.diagonal = isDiagonal(out);
  ++evaluations_;
  out.version = ++versions_;
  c->stamp = r->stamp();
  c->key = key;
  c->points = hz.size();
  c->rate = rate;
  return &out;
}

const GroupResponses::Curve* GroupResponses::series(doc::DeviceId name, std::span<const doc::DeviceId> members,
                                                    std::span<const uint8_t> passes, std::span<const double> hz, uint64_t key) {
  std::vector<const Curve*>& cs = scratchCurves_;
  std::vector<uint64_t>& vs = scratchVersions_;
  cs.clear();
  vs.clear();
  Series* s = nullptr;
  const uint64_t skey = modeKey(key);  // bug-mod-ghost
  for (Series& x : series_)
    if (x.name == name && x.key == skey) s = &x;
  for (size_t i = 0; i < members.size(); ++i) {
    const Curve* c = curve(members[i], hz, key);
    if (c == nullptr && !(i < passes.size() && passes[i] != 0)) {
      // EQ.4b: a member new in a structural edit the compile has not caught up with passes through until it is here
      // (the others' knobs still move the curve).
      if (!waiting_) return nullptr;
      vs.push_back(0);
      continue;
    }
    if (c != nullptr) cs.push_back(c);
    vs.push_back(c != nullptr ? c->version : 0);
  }
  if (waiting_ && cs.empty() && !members.empty()) return nullptr;  // (nothing prepared yet: no curve, not a flat one)
  for (size_t i = 0; i + 1 < cs.size(); ++i)
    if (cs[i]->out != cs[i + 1]->in) return nullptr;
  if (s == nullptr) {
    series_.push_back({});
    s = &series_.back();
    s->name = name;
    s->key = skey;
  }
  Curve& out = s->curve;
  if (out.version != 0 && s->versions == vs && out.h.size() == hz.size() * out.in * out.out) return &out;
  s->versions = vs;
  out.in = cs.empty() ? 1 : cs.front()->in;
  out.out = cs.empty() ? 1 : cs.back()->out;
  out.diagonal = false;
  out.kind = graph::ResponseKind::Exact;
  for (const Curve* c : cs)
    if (c->kind == graph::ResponseKind::Unavailable) out.kind = graph::ResponseKind::Unavailable;
    else if (c->kind == graph::ResponseKind::Approximate && out.kind == graph::ResponseKind::Exact) out.kind = graph::ResponseKind::Approximate;
  const size_t n = hz.size();
  out.h.assign(n * out.in * out.out, std::complex<double>(0.0));
  using Cx = std::complex<double>;
  if (cs.empty()) {
    for (size_t k = 0; k < n; ++k) out.h[k] = 1.0;  // (nothing in the series: In = Out)
  } else if (std::all_of(cs.begin(), cs.end(), [&](const Curve* c) { return c->in == out.in && c->out == out.in; }) && out.in <= 4) {
    // The usual chain: every member W × W (W = 1: mono, 2: stereo). In place, member after member, points inner.
    const size_t w = out.in, ww = w * w;
    std::copy(cs.front()->h.begin(), cs.front()->h.begin() + static_cast<std::ptrdiff_t>(n * ww), out.h.begin());
    // SW.P4: every member diagonal (independent channels): the product is the diagonals' (w multiplies a point, not
    // w³ multiply-adds; a stereo chain's product was ~half of a 32-band EQ's drag frame).
    const bool diagonal = std::all_of(cs.begin(), cs.end(), [](const Curve* c) { return c->diagonal; });
    out.diagonal = diagonal;
    for (size_t m = 1; m < cs.size(); ++m) {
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
    transfers_.push_back({});
    e = &transfers_.back();
    e->group = group;
    e->transfer = std::make_unique<doc::GroupTransfer>();
    if (!lowerHere()) {
      e->error = lowerError_.empty() ? std::string("no document or device library") : lowerError_;
    } else {
      const Status st = e->transfer->prepare(*ctx_.doc(), *lowered_, *ctx_.deviceLibrary(), group);
      if (!st) e->error = st.error().message;
      else e->updated = ctx_.doc();  // (prepare read the controls of this snapshot)
    }
  }
  if (!e->error.empty()) return nullptr;
  const doc::Snapshot& snap = ctx_.doc();
  if (snap && e->updated != snap) {
    e->transfer->update(*snap);
    e->updated = snap;
  }
  holdDriven(*e->transfer);
  return e->transfer.get();
}

const GroupResponses::TransferCurve* GroupResponses::transferCurve(doc::DeviceId group, std::span<const float> xs, uint64_t key) {
  doc::GroupTransfer* t = transfer(group);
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
  return waiting_ ? "waiting for the compile" : "not asked for";
}

}  // namespace pq::views
