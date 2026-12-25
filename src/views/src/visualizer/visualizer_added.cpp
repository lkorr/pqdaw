// VS.52: hearing only what the effects add (added_sign.h), and the window.
//   which        the chain whose After is on screen: container_. Another group, After off, or nobody looking: it ends.
//   and solos    one hears the one or the other: Added's S ends what the card had soloed, and whoever solos a track, or lets one go, ends
//                Added's. What the mixer had soloed before stays: then it is what the effects add to that.
//   seen too     (ViewPrefs::visualizerSoloShows) Added is shown alone, as by a click on its name, until it ends.
// It is no edit: nothing to undo, nothing to save.
#include <algorithm>
#include <optional>
#include <utility>

#include "visualizer_window.h"

namespace pq::views::visualizer {

void VisualizerWindow::addAdded() {
  sign_ = &add<AddedSign>();
  sign_->onEnd = [this] { hearAdded(false); };
  bar_->onAdded = readout_->onAdded = [this](bool on) { hearAdded(on); };
}

void VisualizerWindow::hearAdded(bool on) {
  if (on) {
    readout_->endSolo();  // (the pictures come back from it: what they show is what is asked for)
    if (after_ && container_.valid()) port_.hearAdded(container_);
    addedAmong_ = readout_->solo().now();
  } else {
    port_.hearAdded({});
  }
  tellAdded();
  followAdded();
  if (port_.addedHeard().valid()) ctx_.setStatus(sign_->text());
  else if (!on) ctx_.setStatus(readout_->solo().now().empty() ? "The whole mix is heard again" : "What the effects add is no longer heard alone");
}

// The signs of it: the chip, both S.
void VisualizerWindow::tellAdded() {
  const doc::TrackId heard = port_.addedHeard();
  const doc::Track* const t = heard.valid() ? doc::findTrackPtr(*ctx_.doc(), heard) : nullptr;
  std::string text = t != nullptr ? "Only what " + t->name + " adds is heard" : std::string();
  if (text != sign_->text()) {
    sign_->set(std::move(text));
    invalidateArrange();
  }
  const bool shows = ctx_.viewPrefs().visualizerSoloShows;
  bar_->setAdded(t != nullptr, shows);
  readout_->setAdded(t != nullptr);
}

// "Show only soloed", or its end.
void VisualizerWindow::followAdded() {
  const bool wanted = port_.addedHeard().valid() && ctx_.viewPrefs().visualizerSoloShows;
  if (wanted == addedShown_.has_value()) return;
  if (wanted) {
    addedShown_ = std::pair{pick_, addedOnly_};
    if (pick_.only().valid()) pick_.toggleOnly(pick_.only());
    addedOnly_ = true;
  } else {
    const auto was = *std::exchange(addedShown_, std::nullopt);
    if (!addedOnly_) return;  // (something else was picked since)
    pick_ = was.first, addedOnly_ = was.second;
  }
  hovered_ = {};
  refresh();
}

// Another chain is on screen than the one that is heard, or none: it ends. True: what is shown is another thing with that (it was Added alone
// only because of it). `into`: where what is shown goes. The same as before (After was switched off): who was looked at alone is again.
bool VisualizerWindow::leaveAdded(doc::TrackId into) {
  const doc::TrackId heard = port_.addedHeard();
  if (!heard.valid() || (after_ && container_ == heard)) return false;
  port_.hearAdded({});
  const auto was = std::exchange(addedShown_, std::nullopt);
  if (!was || !addedOnly_ || was->second) return false;
  addedOnly_ = false;
  const std::span<const VisualizerSource> all = port_.sources();
  const doc::TrackId one = was->first.only();
  if (into == heard && std::any_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return all[i].track == one; })) pick_ = was->first;
  return true;
}

// It ended by itself: another audio device, nobody looks.
void VisualizerWindow::settleAdded() {
  if (port_.addedHeard().valid() || sign_->text().empty()) return;
  tellAdded();
  followAdded();
}

}  // namespace pq::views::visualizer
