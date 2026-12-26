#pragma once

// EQ.7: a module's strip of items (pq/document/item_strip.h: an EQ's bands) shows one of them until the user opens it. For tests of the others.

#include <doctest/doctest.h>

#include <span>

#include "pq/document/edit_panels.h"
#include "pq/document/store.h"

namespace test_blocks {

// The strip on `group`'s panel opened, as a click on its button does it (one undo step).
inline void openStrip(pq::doc::DocumentStore& s, pq::doc::DeviceId group) {
  const auto e = pq::doc::ops::foldItems(*s.current(), std::span(&group, 1), true);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
}

}  // namespace test_blocks
