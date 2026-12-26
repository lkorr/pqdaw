// SS.8b: pq/core/id_map.h against the std containers it stands in for.
#include <doctest/doctest.h>

#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "pq/core/id_map.h"

using pq::IdMap;
using pq::IdSet;

TEST_CASE("SS.8b IdMap: what std::unordered_map says, for runs of ids, spread ones and the ends of the range") {
  std::mt19937 rng(7);
  for (const uint32_t span : {40u, 3000u, 0xFFFFFFFFu}) {
    IdMap<uint32_t> a;
    std::unordered_map<uint32_t, uint32_t> b;
    std::vector<uint32_t> order;
    for (uint32_t i = 0; i < 4000; ++i) {
      const uint32_t key = i % 3 == 0 ? i : span == 0xFFFFFFFFu ? rng() : rng() % span;
      const auto x = a.emplace(key, i);
      const auto y = b.emplace(key, i);
      REQUIRE(x.second == y.second);
      REQUIRE(x.first->first == key);
      REQUIRE(x.first->second == y.first->second);
      if (y.second) order.push_back(key);
      if (i % 5 == 0) a[key] += 1, b[key] += 1;
    }
    for (const uint32_t key : {0u, 0xFFFFFFFFu}) a[key] = key, b[key] = key;
    CHECK(a.size() == b.size());
    for (const auto& [k, v] : b) {
      REQUIRE(a.count(k) == 1);
      REQUIRE(a.at(k) == v);
    }
    for (uint32_t i = 0; i < 4000; ++i) {
      const uint32_t key = rng();
      REQUIRE((a.find(key) != a.end()) == (b.find(key) != b.end()));
    }
    // It lists its entries as they came.
    for (size_t i = 0; i < order.size(); ++i) REQUIRE((a.begin() + static_cast<std::ptrdiff_t>(i))->first == order[i]);
    a.clear();
    CHECK(a.empty());
    CHECK(a.find(3) == a.end());
    CHECK(a.emplace(3, 9u).second);
    CHECK(a.at(3) == 9u);
  }
  CHECK(IdMap<int>().find(0) == IdMap<int>().end());
  CHECK_THROWS_AS(IdMap<int>().at(1), std::out_of_range);
}

TEST_CASE("SS.8b IdMap: values that own memory move with it, and stay put within what was reserved") {
  IdMap<std::unique_ptr<std::string>> a;
  for (uint32_t i = 0; i < 500; ++i) CHECK(a.try_emplace(i * 7, std::make_unique<std::string>(std::to_string(i))).second);
  for (uint32_t i = 0; i < 500; ++i) REQUIRE(*a.at(i * 7) == std::to_string(i));
  const IdMap<std::unique_ptr<std::string>> moved = std::move(a);
  CHECK(*moved.at(70) == "10");

  IdMap<std::vector<int>> v;
  v.reserve(100);
  std::vector<int>& first = v[5];
  for (uint32_t i = 100; i < 199; ++i) v[i].push_back(static_cast<int>(i));
  first.push_back(1);
  CHECK(v.at(5).size() == 1);
  const IdMap<std::vector<int>> copy = v;
  CHECK(copy.at(150) == v.at(150));
}

TEST_CASE("SS.8b IdSet: what std::unordered_set says") {
  std::mt19937 rng(11);
  IdSet a{4, 4, 0};
  std::unordered_set<uint32_t> b{4, 0};
  for (uint32_t i = 0; i < 5000; ++i) {
    const uint32_t id = i % 2 == 0 ? rng() % 3000 : rng();
    REQUIRE(a.insert(id).second == b.insert(id).second);
  }
  CHECK(a.size() == b.size());
  for (const uint32_t id : b) REQUIRE(a.contains(id));
  for (const uint32_t id : a) REQUIRE(b.count(id) == 1);
  for (uint32_t i = 0; i < 5000; ++i) {
    const uint32_t id = rng() % 6000;
    REQUIRE(a.count(id) == b.count(id));
  }
}
