#pragma once

// VS.1: what the playback link tells the Visualizer's service (visualizer_service.h). UI thread, all of it.

#include "pq/document/store.h"

namespace pq::app {

class SourceWatch {
public:
  virtual ~SourceWatch() = default;
  // The document changed. Called before anything of the edit is on its way to the audio thread, with the source slots
  // of the new document already given out (ProjectLink::sourceSlot).
  virtual void onEdit(const doc::StoreEvent& e) = 0;
  // Another engine plays (a new sample rate or block size): the old one's taps are gone.
  virtual void onEngine() = 0;
  // The playhead was read: about once per frame while anything plays.
  virtual void onTurn() = 0;
};

}  // namespace pq::app
