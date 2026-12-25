#pragma once

// Edit builders (what they are, their rules: edit_core.h): where things stand in the circuit view's layouts (IS.7,
// circuit_places.h). A drag is one SetCircuitPlaces, dispatched when it is let go.

#include "pq/document/circuit_places.h"
#include "pq/document/edit_core.h"

namespace pq::doc::ops {

// Reset Layout in one layout: `island` (a track, a group) back where the app puts it, and all that is in it arranged afresh;
// the master, or none given: everything. One undo step.
EditResult resetCircuitLayout(const Project& p, CircuitLayout layout, TrackId island = {});

// `e`, and then these places, in the same undo step: a track dragged into a group's island (moveTracks), a block dropped
// where another track is.
Edit withPlaces(Edit e, SetCircuitPlaces places);

}  // namespace pq::doc::ops
