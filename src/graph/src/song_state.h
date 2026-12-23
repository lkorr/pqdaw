#pragma once

// AF.1: what an atom's state means for songPosition (pq/graph/song_position.h, "What each node means").

#include <cstdint>

#include "pq/graph/atoms.h"

namespace pq::graph::detail {

enum class SongState : uint8_t {
  None,     // stateless, or a source of the song
  Fades,    // forgets by itself
  Phase,    // runs on until its reset
  Held,     // keeps a value until an event
  Counts,   // never forgets
  Noise, Plugin, Live,
  Missing,  // a stateful atom the table does not name: never proven
};
SongState songStateOf(AtomId atom);

}  // namespace pq::graph::detail
