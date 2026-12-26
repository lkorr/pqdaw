#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/chunk_list.h"
#include "pq/document/model.h"

using namespace pq::doc;

namespace {

Wire wire(uint32_t id, double amount = 0.0) {
  Wire w;
  w.id = WireId{id};
  w.from = DeviceId{id * 2 + 100000};
  w.port = "a_port_name_longer_than_a_small_string_" + std::to_string(id);
  w.to = DeviceId{id * 2 + 100001};
  w.param = "x";
  w.law = WireLaw::Depth;
  w.amount = amount;
  return w;
}

WireVec wires(uint32_t n, uint32_t step = 1) {
  WireVec v;
  for (uint32_t i = 0; i < n; ++i) v.push_back(wire((i + 1) * step));
  return v;
}

std::vector<const Wire*> addresses(const WireList& l) {
  std::vector<const Wire*> out;
  for (const Wire& w : l) out.push_back(&w);
  return out;
}

// The chunks of `b` that are not one of `a`'s.
size_t newChunks(const WireList& a, const WireList& b) {
  std::unordered_set<const Wire*> had;
  for (const WireList::Chunk& c : a.chunks()) had.insert(c.items.get());
  size_t n = 0;
  for (const WireList::Chunk& c : b.chunks()) n += had.count(c.items.get()) == 0 ? 1 : 0;
  return n;
}

// The list reads as `v` in every way there is to read it, and its chunks are as the header says.
void checkSame(const WireList& l, const WireVec& v) {
  REQUIRE(l.size() == v.size());
  REQUIRE(l.empty() == v.empty());
  REQUIRE(std::equal(l.begin(), l.end(), v.begin(), v.end()));
  REQUIRE(l.vec() == v);
  bool ok = true;
  const std::vector<const Wire*> at = addresses(l);
  for (size_t i = 0; i < v.size(); ++i) ok = ok && &l[i] == at[i] && l.find(v[i].id) == at[i];
  REQUIRE(ok);
  if (!v.empty()) {
    REQUIRE(&l.front() == at.front());
    REQUIRE(&l.back() == at.back());
  }
  size_t first = 0;
  const auto chunks = l.chunks();
  for (size_t c = 0; c < chunks.size(); ++c) {
    ok = ok && chunks[c].first == first && chunks[c].count >= 1 && chunks[c].count <= WireList::kMaxChunk;
    if (c > 0) {
      const uint32_t a = chunks[c - 1].count, b = chunks[c].count;
      ok = ok && !(std::min(a, b) < WireList::kMinChunk && a + b <= WireList::kMaxChunk);
    }
    first += chunks[c].count;
  }
  REQUIRE(ok);
  REQUIRE(first == v.size());
  REQUIRE(chunks.size() <= v.size() / WireList::kMinChunk + 1);
}

}  // namespace

TEST_CASE("chunk_list: empty, and made from a working list in the order given") {
  const WireList none;
  checkSame(none, {});
  CHECK(none.begin() == none.end());
  CHECK(none.find(WireId{1}) == nullptr);
  CHECK(none == WireList(WireVec{}));
  CHECK(none.without([](const Wire&) { return true; }).empty());
  for (const uint32_t n : {1u, 7u, 31u, 32u, 33u, 64u, 65u, 1000u}) {
    CAPTURE(n);
    const WireList l(wires(n, 3));
    checkSame(l, wires(n, 3));
    CHECK(l.chunks().size() == (n + 31) / 32);  // full ones: an index is one lookup
    CHECK(l.find(WireId{1}) == nullptr);
    CHECK(l.find(WireId{n * 3 + 1}) == nullptr);
  }
  WireVec unsorted{wire(5), wire(2), wire(9)};
  const WireList l(unsorted);
  CHECK(std::equal(l.begin(), l.end(), unsorted.begin(), unsorted.end()));
}

TEST_CASE("chunk_list: one element changed, added or taken out copies one chunk and shares the rest") {
  const WireList l(wires(4000, 2));
  REQUIRE(l.chunks().size() == 125);
  const std::vector<const Wire*> was = addresses(l);

  const WireList moved = l.with(wire(4000, 0.25));  // (a depth drag's step)
  CHECK(moved.size() == l.size());
  CHECK(newChunks(l, moved) == 1);
  CHECK(moved.find(WireId{4000})->amount == 0.25);
  CHECK(l.find(WireId{4000})->amount == 0.0);
  size_t same = 0;
  const std::vector<const Wire*> now = addresses(moved);
  for (size_t i = 0; i < now.size(); ++i) same += now[i] == was[i] ? 1 : 0;
  CHECK(same == 4000 - 32);

  const WireList added = l.with(wire(9000));  // a new wire: the highest id, after a full chunk
  CHECK(added.size() == 4001);
  CHECK(newChunks(l, added) == 1);
  CHECK(added.chunks().back().count == 1);
  const WireList more = added.with(wire(9001));  // it fills up
  CHECK(more.chunks().size() == 126);
  CHECK(newChunks(added, more) == 1);

  const WireList between = l.with(wire(4001));  // into a full chunk: two of it
  CHECK(newChunks(l, between) == 2);
  CHECK(between.find(WireId{4001}) != nullptr);

  const WireList less = l.without([](const Wire& w) { return w.id == WireId{4000}; });
  CHECK(less.size() == 3999);
  CHECK(newChunks(l, less) == 1);
  CHECK(newChunks(l, l.without([](const Wire&) { return false; })) == 0);

  CHECK(addresses(l) == was);  // the version the edits started from
  checkSame(l, wires(4000, 2));
}

TEST_CASE("chunk_list: an element's address holds while any list with its chunk lives") {
  auto first = std::make_unique<WireList>(wires(100));
  const Wire* const a = first->find(WireId{70});
  const WireList second = first->with(wire(5, 1.0));
  first.reset();
  CHECK(second.find(WireId{70}) == a);
  CHECK(a->id == WireId{70});
  const WireList copy = second;  // a copy and a move share it too
  CHECK(copy.find(WireId{70}) == a);
}

TEST_CASE("chunk_list: `gone` is asked once per element, in order") {
  const WireList l(wires(100));
  std::vector<uint32_t> asked;
  const WireList rest = l.without([&](const Wire& w) {
    asked.push_back(w.id.value);
    return w.id.value % 2 == 0;
  });
  REQUIRE(asked.size() == 100);
  CHECK(std::is_sorted(asked.begin(), asked.end()));
  CHECK(std::adjacent_find(asked.begin(), asked.end()) == asked.end());
  CHECK(rest.size() == 50);
}

TEST_CASE("chunk_list: a comparison skips the chunks both share") {
  const WireList l(wires(4000));
  const WireList moved = l.with(wire(2000, 0.5));
  size_t asked = 0;
  CHECK(WireList::equal(l, moved, [&](const Wire& a, const Wire& b) { return ++asked, a.id == b.id; }));
  CHECK(asked == 32);
  CHECK(!(l == moved));
  CHECK(l == moved.with(wire(2000, 0.0)));
  CHECK(l == WireList(wires(4000)));  // no chunk shared: compared by content
  // Out of step: the shared chunks lie at other places.
  const WireList shifted = l.without([](const Wire& w) { return w.id == WireId{1}; }).with(wire(5000));
  CHECK(shifted.size() == l.size());
  CHECK(!(l == shifted));
}

TEST_CASE("chunk_list: random edits against a plain vector; every older version stays as it was") {
  std::mt19937 rng(26);
  const auto below = [&](size_t n) { return static_cast<size_t>(rng() % n); };
  for (int round = 0; round < 12; ++round) {
    CAPTURE(round);
    WireVec v = wires(static_cast<uint32_t>(below(400)), 5);
    WireList l(v);
    std::vector<std::pair<WireList, WireVec>> versions;
    for (int step = 0; step < 150; ++step) {
      const size_t before = l.chunks().size();
      const WireList was = l;
      size_t touched = 0;
      switch (below(5)) {
        case 0: {  // one changed
          if (v.empty()) break;
          Wire& w = v[below(v.size())];
          w.amount = static_cast<double>(below(1000)) / 1000.0;
          l = l.with(w);
          touched = 1;
          break;
        }
        case 1: {  // several put, new and old, in any order
          WireVec put;
          std::unordered_set<uint32_t> ids;
          for (size_t n = below(below(8) == 0 ? 120 : 6) + 1; n > 0; --n) {
            const auto id = static_cast<uint32_t>(below(2200) + 1);
            if (ids.insert(id).second) put.push_back(wire(id, 0.75));
          }
          for (const Wire& w : put) {
            const auto it = std::lower_bound(v.begin(), v.end(), w.id, [](const Wire& a, WireId b) { return a.id < b; });
            if (it != v.end() && it->id == w.id) *it = w;
            else v.insert(it, w);
          }
          touched = put.size();
          l = l.with(std::move(put));
          break;
        }
        case 2: {  // a run gone
          if (v.empty()) break;
          const uint32_t from = v[below(v.size())].id.value, to = from + static_cast<uint32_t>(below(300));
          const auto gone = [&](const Wire& w) { return w.id.value >= from && w.id.value < to; };
          touched = static_cast<size_t>(std::count_if(v.begin(), v.end(), gone));
          std::erase_if(v, gone);
          l = l.without(gone);
          break;
        }
        case 3: {  // many gone, here and there
          const uint32_t keep = static_cast<uint32_t>(below(6)) + 2;
          const auto gone = [&](const Wire& w) { return w.id.value % keep == 0; };
          touched = v.size();
          std::erase_if(v, gone);
          l = l.without(gone);
          break;
        }
        default: {  // one new at the end
          const uint32_t id = v.empty() ? 1 : v.back().id.value + 1;
          v.push_back(wire(id));
          l = l.with(v.back());
          touched = 1;
          break;
        }
      }
      checkSame(l, v);
      REQUIRE(l == WireList(v));
      {  // OPT H3: what changed between two versions, as by looking every id up in both
        std::vector<std::pair<const Wire*, const Wire*>> is, due;
        WireList::changes(was, l, [&](const Wire* x, const Wire* y) { is.emplace_back(x, y); });
        for (const Wire& w : was)
          if (const Wire* y = l.find(w.id); y == nullptr || !(*y == w)) due.emplace_back(&w, y);
        for (const Wire& w : l)
          if (was.find(w.id) == nullptr) due.emplace_back(nullptr, &w);
        const auto idOf = [](const std::pair<const Wire*, const Wire*>& p) { return p.first != nullptr ? p.first->id : p.second->id; };
        std::sort(due.begin(), due.end(), [&](const auto& a, const auto& b) { return idOf(a) < idOf(b); });
        REQUIRE(is == due);
      }
      if (touched == 1 && before > 0) REQUIRE(newChunks(was, l) <= 2);
      if (step % 10 == 0) versions.emplace_back(l, v);
    }
    bool ok = true;
    for (const auto& [list, plain] : versions) ok = ok && list.vec() == plain;
    REQUIRE(ok);
  }
}

// What the undo history keeps of a depth drag, a route, a cable taken out: a chunk of the project's list, not the list.
TEST_CASE("AQ.26: a cable edit shares the project's other wires with the version before it") {
  IdSource ids;
  auto p = std::make_shared<Project>(*makeDefaultProject(ids));
  p->wires = std::make_shared<const WireList>(wires(4000, 2));
  const Snapshot s = p;
  const auto after = [&](Command c) {
    ChangeSet cs;
    pq::Result<Snapshot> r = apply(s, c, cs);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return *r;
  };
  const Snapshot drag = after(SetWireAmount{WireId{4000}, 0.5});
  CHECK(findWire(*drag, WireId{4000})->amount == 0.5);
  CHECK(findWire(*s, WireId{4000})->amount == 0.0);
  CHECK(newChunks(wiresOf(*s), wiresOf(*drag)) == 1);
  CHECK(sameWireEnds(wiresOf(*s), wiresOf(*drag)));

  SetWireRoute route;
  route.wires.push_back({WireId{2000}, {WireRoute{1.0f, 0.0f, 0.0f, 0.0f}}});
  route.wires.push_back({WireId{2002}, {WireRoute{2.0f, 0.0f, 0.0f, 0.0f}}});
  route.wires.push_back({WireId{2000}, {WireRoute{3.0f, 0.0f, 0.0f, 0.0f}}});  // (the later one stands)
  const Snapshot routed = after(route);
  CHECK(findWire(*routed, WireId{2000})->route.front().mid == 3.0f);
  CHECK(findWire(*routed, WireId{2002})->route.front().mid == 2.0f);
  CHECK(newChunks(wiresOf(*s), wiresOf(*routed)) <= 2);

  const Snapshot less = after(RemoveWire{WireId{4000}});
  CHECK(findWire(*less, WireId{4000}) == nullptr);
  CHECK(wiresOf(*less).size() == 3999);
  CHECK(newChunks(wiresOf(*s), wiresOf(*less)) == 1);
}
