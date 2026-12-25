// VS.19: a solo that is made in the highlight's card (card_solo.h), and the window. As it is set (ViewPrefs::visualizerSoloShows):
//   heard only   the pictures, the names and the card stay as they are. While the song plays, the stereo image has the sound of
//                now; who is silent because of this solo is drawn, and counted, as he is printed (StereoPane::setSilenced,
//                HighlightReadout::Source::silenced).
//   seen too     the pictures and the names follow, as with any other solo. The card does not: its rows are how one gets from one
//                track to the next. With the end of the solo everything is as it was (Kept), the tool in hand too, unless the user took another.
// What is printed is no matter of this: no solo prints over what it silences, nor over a sum it is missing in (VisualizerService::solo).
#include <algorithm>
#include <utility>

#include "visualizer_window.h"

namespace pq::views::visualizer {

bool VisualizerWindow::followSolo() {
  const CardSolo& card = readout_->solo();
  if (port_.addedHeard().valid() && card.now() != addedAmong_) hearAdded(false);  // VS.52
  followAdded(), tellAdded();
  const auto show = [this] { refresh(); };  // (what is drawn on may be another EQ: the tool)
  if (card.on() && ctx_.viewPrefs().visualizerSoloShows) {
    if (kept_ != nullptr && solo_ == card.now()) return true;
    if (kept_ == nullptr) {
      kept_ = std::make_unique<Kept>();
      kept_->pick = pick_, kept_->solo = solo_, kept_->addedOnly = addedOnly_, kept_->master = master_;
      kept_->tool = kept_->left = tools_->mode(), kept_->put = put_;
      kept_->barH = bar_->rect().h, kept_->toolsH = tools_->rect().h;
      kept_->within = readout_->within();
      kept_->after = after_, kept_->summing = summing_, kept_->container = container_, kept_->chain = chain_;
    }
    const bool own = tools_->mode() == kept_->left;
    pick_ = {}, addedOnly_ = false;
    picked();
    show();
    if (own) kept_->left = tools_->mode();
    return true;
  }
  if (kept_ == nullptr) {
    if (soloed() != solo_) return false;
    if (silenced() != silenced_) refresh();
    return true;
  }
  // It is over, or not to be seen any more.
  const std::unique_ptr<Kept> was = std::exchange(kept_, nullptr);
  if (card.before() != was->solo) return false;
  picked();
  pick_ = was->pick, addedOnly_ = was->addedOnly, master_ = was->master;
  if (tools_->mode() != was->left) {
    show();
    return true;
  }
  refresh();
  tools_->setMode(was->tool);
  put_ = was->put;
  return true;
}

std::vector<uint32_t> VisualizerWindow::silenced() const {
  std::vector<uint32_t> out;
  const CardSolo& card = readout_->solo();
  if (!card.on() || card.now().empty()) return out;
  const std::span<const VisualizerSource> all = port_.sources();
  for (const VisualizerSource& s : all) {
    bool heard = card.soloed(s.track);  // or in one that is
    for (doc::TrackId up = s.parent; up.valid() && !heard;) {
      heard = card.soloed(up);
      const auto at = std::find_if(all.begin(), all.end(), [&](const VisualizerSource& g) { return g.track == up; });
      up = at != all.end() ? at->parent : doc::TrackId{};
    }
    if (!heard) out.push_back(s.source);
  }
  return out;
}

bool VisualizerWindow::Kept::goesIn(const VisualizerSource& s) const noexcept {
  return !container.valid() || std::find(chain.members.begin(), chain.members.end(), s.source) != chain.members.end();
}

bool VisualizerWindow::eqsMoved() const {
  const doc::Snapshot p = pictured();
  const auto moved = [&](const SourceEqs& of) { return of.moved(*p, ctx_.automationOverrides()); };
  return listed() && (moved(eqs_) || (kept_ != nullptr && moved(kept_->eqs)));
}

bool VisualizerWindow::showBeside(doc::TrackId t) {
  if (kept_ == nullptr || std::find(shownTracks_.begin(), shownTracks_.end(), t) != shownTracks_.end()) return false;
  picked();
  addedOnly_ = false, hovered_ = {};
  if (pick_.reveal(port_.sources(), soloed(), t)) refresh();
  return true;
}

std::vector<Oklch> VisualizerWindow::colourAll(std::span<const uint32_t> named) {
  const std::span<const VisualizerSource> all = port_.sources();
  // What the card keeps and who has a name in the bar are on the screen with it: a track has one colour in all of them.
  std::vector<uint32_t> together = shown_;
  const auto join = [&](uint32_t i) {
    if (std::find(together.begin(), together.end(), i) == together.end()) together.push_back(i);
  };
  if (kept_ != nullptr) {
    Kept& k = *kept_;
    k.pick.prune(all);
    k.shown = shownSources(all, k.solo, k.pick, &k.cut);
    for (const uint32_t i : k.shown) join(i);
  }
  for (const uint32_t i : named) join(i);
  std::vector<SourceColours::Source> tracks;
  for (const uint32_t i : together) tracks.push_back({all[i].track, all[i].rgb});
  shownColours_ = colours_.assign(tracks);
  const auto of = [&](std::span<const uint32_t> some) {
    std::vector<Oklch> out;
    for (const uint32_t i : some) out.push_back(shownColours_[static_cast<size_t>(std::find(together.begin(), together.end(), i) - together.begin())]);
    return out;
  };
  if (kept_ != nullptr) kept_->colours = of(kept_->shown);
  std::vector<Oklch> theirs = of(named);
  shownColours_.resize(shown_.size());
  return theirs;
}

void VisualizerWindow::tellCard() {
  const std::span<const VisualizerSource> all = port_.sources();
  Kept& k = *kept_;
  if (const VisualizerChain* c = k.container.valid() ? port_.chain(k.container, k.after) : nullptr; c != nullptr) k.chain = *c;  // (it may have been edited)
  std::vector<HighlightReadout::Source> rows;
  for (size_t i = 0; i < k.shown.size(); ++i) {
    const VisualizerSource& s = all[k.shown[i]];
    if (!k.goesIn(s)) continue;
    rows.push_back({s.source, s.revision, s.track, s.name, k.colours[i], s.still, std::find(silenced_.begin(), silenced_.end(), s.source) != silenced_.end()});
  }
  if (k.after) rows.push_back({k.chain.added, k.chain.afterRevision, kAddedTrack, kAddedName, kAddedColour, k.chain.afterStill});
  // Lit as the one alone: who was, or whom the user picked since.
  readout_->setSources(std::move(rows), pick_.only().valid() ? pick_.only() : k.addedOnly ? kAddedTrack : k.pick.only(), k.within, k.cut);
}

void VisualizerWindow::weighCard() {
  const std::span<const VisualizerSource> all = port_.sources();
  Kept& k = *kept_;
  if (std::any_of(k.shown.begin(), k.shown.end(), [&](uint32_t i) { return i >= all.size(); })) return;  // (as applySources())
  std::vector<PrintPicture::Source> whole(k.shown.size()), rows;
  for (size_t i = 0; i < k.shown.size(); ++i) whole[i].number = all[k.shown[i]].source;
  const doc::Snapshot of = pictured();
  k.eqs.apply(of, [&](doc::TrackId t) { return ctx_.trackEqs(*of, t); }, ctx_.sampleRate(), ctx_.automationOverrides(), all, k.shown, k.after ? k.container : chainOf(paintedOn(all, k.shown, k.master)), whole);
  k.eqs.applyThen(k.after ? k.chain.paint : nullptr);
  for (size_t i = 0; i < k.shown.size(); ++i)
    if (k.goesIn(all[k.shown[i]])) rows.push_back(std::move(whole[i]));
  PrintPicture::Chain chain;
  if (k.after) {
    PrintPicture::Source added;
    chain = through(k.chain, k.eqs, k.summing ? timeOf(k.container) : LaneTime{}, added);
    rows.push_back(std::move(added));
  }
  chain.sides = k.eqs.panned();
  readout_->setGains(rows, k.after ? k.eqs.outside() : k.eqs.together(), chain);
}

}  // namespace pq::views::visualizer
