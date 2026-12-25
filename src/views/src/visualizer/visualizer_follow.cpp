// VS.33: the window and the selection of the arrangement: what is selected there is what is shown here (SourcePick::selected), and the
// names in here select there. So there is one selection, and the names are never about another one.
//   the button Follow off   what is shown stays, and the names pick for themselves (SourcePick), as they did before there was this
//   a hand at work in here  (a button held, a stroke that waits for its fit, a highlight being drawn) the pictures wait for it
//   the tool in hand        stays, also when it reaches further now: it was not the hand that is on the picture that changed it
// A selection in the mixer's sense, a solo, still says what is shown where nothing narrower is selected.
#include <algorithm>
#include <utility>

#include "eq_brush_tool.h"
#include "eq_lines.h"
#include "pq/views/arrangement/arrangement.h"
#include "visualizer_window.h"

namespace pq::views::visualizer {

namespace {
constexpr const char* kNamesFollow =
    "Every track or group by its colour, as it is selected in the arrangement. Click a name to select that track; click it again for all of its group, or for "
    "everything. Shift+click selects all tracks up to that one, Ctrl+click one more. Click a group to see its tracks one by one. All selects the master track: "
    "everything there is; Esc goes up by one. Pointing at a name lights it in the picture. Soloing tracks shows just those, as long as nothing narrower is selected.";
constexpr const char* kNamesPick =
    "Every track or group by its colour. Click a name to see only that one, click it again for all of them. Double-click a "
    "group, or click its arrow, to see its tracks one by one; Esc goes back. Pointing at a name lights it in the picture. "
    "Soloing tracks shows just those; soloing one group shows what is in it.";
}  // namespace

void VisualizerWindow::addFollow() {
  follow_ = &add<ui::Toggle>("follow", kFollowText, ui::ToggleStyle::Accent, ctx_.viewPrefs().visualizerFollow);
  follow_->setInfo(kFollowText,
                   "Shows what is selected in the arrangement: a track alone, the tracks of a group one by one, several tracks together, and everything while the "
                   "master track or nothing is selected. The names at the bottom select there, too. Switched off, what is shown stays, and the names only pick what is seen in here.");
  follow_->setFocusable(false);
  follow_->onToggle = [this](bool on) {
    legend_->setInfo("Sources", on ? kNamesFollow : kNamesPick);
    remember();
    waits_ = false;
    if (on) take();
    else refresh();  // (the way back has another name)
  };
  legend_->setInfo("Sources", follow_->on() ? kNamesFollow : kNamesPick);
  taken_ = ctx_.selectedTracks();
  selectionSub_ = ctx_.observe([this](uint32_t bits) {
    if ((bits & view_change::kSelection) != 0) follow();
  });
}

doc::TrackId VisualizerWindow::masterTrack() const { return ctx_.doc()->master ? ctx_.doc()->master->id : doc::TrackId{}; }

bool VisualizerWindow::handAtWork() const {
  if (lines_->holding() || brush_->holding() || brush_->waiting() != 0) return true;
  if (readout_->tool(HighlightReadout::On::Song).drawing() || readout_->tool(HighlightReadout::On::Stereo).drawing()) return true;
  for (const Widget* w = tree() != nullptr ? tree()->captured() : nullptr; w != nullptr; w = w->parent())
    if (w == this) return true;
  return false;
}

void VisualizerWindow::follow(bool own) {
  if (!open_ || !follow_->on()) return;
  // (Its own list: also back from what the effects add, from a solo's picture, or from everything in spite of a solo.)
  if (ctx_.selectedTracks() == taken_ && !(own && (addedOnly_ || whole_ || kept_ != nullptr))) {
    waits_ = false;
    return;
  }
  if (own || !handAtWork()) return take();
  waits_ = true;
  requestFrame();  // (looks again: onFrame)
}

void VisualizerWindow::take() {
  waits_ = false;
  taken_ = ctx_.selectedTracks();
  addedOnly_ = whole_ = false, hovered_ = {};
  picked();
  const PlotMode hand = tools_->mode() != PlotMode::Find ? tools_->mode() : refused_;
  keepTool_ = true;
  if (kept_ == nullptr) refresh();
  else takeInSolo();
  keepTool_ = false;
  // Nothing to draw on for a while (a frozen track, tracks of different groups): with the next selection it is in hand again.
  if (hand != PlotMode::Find && tools_->mode() == PlotMode::Find && put_ == PlotMode::Find) tools_->setMode(hand);
  refused_ = tools_->mode() == PlotMode::Find && put_ == PlotMode::Find ? hand : PlotMode::Find;
}

// While the pictures follow a solo that was made in the card (visualizer_solo.cpp): the card is about the new selection, as it is without
// that solo. The solo goes on in it if one of its tracks is still there; and one track that was selected is what is seen.
void VisualizerWindow::takeInSolo() {
  const std::unique_ptr<Kept> was = std::exchange(kept_, nullptr);
  const bool own = tools_->mode() == was->left;
  unsoloed_ = true;
  refresh();
  unsoloed_ = false;
  if (readout_->soloLeft()) readout_->endSolo();
  (void)followSolo();
  if (kept_ == nullptr) return;
  if (own) kept_->tool = was->tool, kept_->put = was->put;
  if (const doc::TrackId one = kept_->pick.only(); one.valid() && pick_.reveal(port_.sources(), soloed(), one)) refresh();
}

void VisualizerWindow::takeSelection() {
  if (!follow_->on() || kept_ != nullptr) return;
  if (whole_ && master_) {
    pick_ = {};
    (void)pick_.reveal(port_.sources(), solo_, {});
    master_ = true;
    return;
  }
  pick_ = SourcePick::selected(port_.sources(), solo_, taken_);
  if (whole_ && !pick_.only().valid()) pick_.inSpiteOfSolo();  // (a group's EQ was asked for)
  const doc::TrackId master = masterTrack();
  master_ = master.valid() && taken_.size() == 1 && taken_.front() == master;
}

void VisualizerWindow::select(doc::TrackId t) {
  const doc::TrackId to = t.valid() ? t : masterTrack();
  auto* arr = to.valid() && tree() != nullptr ? dynamic_cast<ArrangementView*>(tree()->find("main/body/top/track-area/arrangement")) : nullptr;
  if (ctx_.selectedTracks() != std::vector{to}) {  // (else a selected clip of it stays selected)
    if (arr != nullptr) arr->selectTrack(to, ui::mod::kNone, false);
    else ctx_.setSelectedTrack(to);
  }
  follow(true);
}

bool VisualizerWindow::choose(doc::TrackId t, ui::Mods mods) {
  // (Follow off: the names pick what is seen in here, one at a time.)
  auto* arr = follow_->on() && t != kAddedTrack && tree() != nullptr ? dynamic_cast<ArrangementView*>(tree()->find("main/body/top/track-area/arrangement")) : nullptr;
  if (arr == nullptr) return false;
  arr->selectTrack(t, mods, false);
  follow(true);
  return true;
}

doc::TrackId VisualizerWindow::above() const {
  const doc::TrackId group = pick_.splitGroup();
  if (pick_.only().valid()) return group;
  for (const VisualizerSource& s : port_.sources())
    if (group.valid() && s.track == group) return s.parent;
  return {};
}

}  // namespace pq::views::visualizer
