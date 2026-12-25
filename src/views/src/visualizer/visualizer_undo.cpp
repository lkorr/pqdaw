// VS.32: the Visualizer's own undo steps (view_steps.h): what is a step here, what it is called, and the way back.
//
//   a step    how the picture is seen (turned, moved, zoomed, Flat | 3D | Front), its time and frequency, the highlights, the switches that
//             say what is in the pictures: Summed, After, Ø, Marks, its look and Lines, EQ Plane, Ahead, Follow Playhead, Tilt, Stereo Image, Spectrogram, Follow Selection, Mixer.
//             Whose sound is shown, where a name in here was clicked (picks_), with the selection of the arrangement that went with it
//   not one   what is done in the mixer along the bottom (those are edits); what is selected in the arrangement itself, though it is shown here; the solo in the highlight's card; the tools and their
//             settings; the window's place and the height of its halves; where the picture went by itself, after the playhead
//   with one  the start marker, where the step moved it: a highlight that is drawn does. By itself it is no more a step here than anywhere else.
// On the way back the camera glides (TurnView::goTo, PrintPane::goTo). It is where it is going already for the next step.

#include <array>
#include <cmath>
#include <utility>

#include "eq_brush_tool.h"
#include "eq_lines.h"
#include "pq/document/model.h"
#include "pq/views/arrangement/arrangement.h"
#include "visualizer_window.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {
ArrangementView* arrangementOf(const UiTree* tree) {
  return tree != nullptr ? dynamic_cast<ArrangementView*>(tree->find("main/body/top/track-area/arrangement")) : nullptr;
}
}  // namespace

struct VisualizerWindow::Seen final : ViewState {
  TurnView::Place turn;
  PrintPane::Place print;
  uint32_t moves = 0, pages = 0;  // PrintPane's
  Ticks start = 0;
  std::shared_ptr<const HighlightShape> song, stereo;
  HighlightReadout::On on = HighlightReadout::On::None;
  MarkLook marks = MarkLook::Off, look = MarkLook::Cloud;
  enum Switch : size_t { Image, Spectrogram, Summed, After, Cancelled, Plane, Ahead, Runs, Follow, Mixer, Lines, kSwitches };
  std::array<bool, kSwitches> on_{};
  float slope = 0.0f;
  uint32_t picks = 0;
  struct Shown {
    SourcePick pick;
    bool master = false, addedOnly = false;
    bool operator==(const Shown&) const = default;
  };
  Shown shown, own;  // own: without a solo of the card that the pictures follow (Kept)
  bool whole = false;
  ArrangementView::Selection selection;

  // The camera was moved, not only the pane it is in.
  bool turnedFrom(const Seen& was) const noexcept {
    return turn.mode != was.turn.mode || (!(turn.pose == was.turn.pose) && turn.home == was.turn.home && !(turn.atHome && was.turn.atHome));
  }
  bool timeFrom(const Seen& was) const noexcept { return moves != was.moves && (print.origin != was.print.origin || print.pxPerTick != was.print.pxPerTick); }
  bool rowsFrom(const Seen& was) const noexcept { return print.row0 != was.print.row0 || print.row1 != was.print.row1; }
};

ViewStatePtr VisualizerWindow::viewState() const {
  auto s = std::make_shared<Seen>();
  s->turn = turn().place();
  s->print = print_->place();
  s->moves = print_->moves(), s->pages = print_->pages();
  s->start = ctx_.startMarker();
  s->song = readout_->tool(HighlightReadout::On::Song).settled(), s->stereo = readout_->tool(HighlightReadout::On::Stereo).settled();
  s->on = readout_->on();
  s->marks = marks_->on() ? look_ : MarkLook::Off, s->look = look_;
  s->on_ = {stereoToggle_->on(), printToggle_->on(), soundToggle(Sound::Summed).on(), soundToggle(Sound::After).on(), soundToggle(Sound::Marks).on(), plane_->on(), print_->ahead(), print_->runs(), follow_->on(), mixer_->on(), markLines_};
  s->slope = turn().slope();
  s->picks = picks_, s->shown = s->own = {pick_, master_, addedOnly_}, s->whole = whole_;
  if (addedShown_ && addedOnly_) s->shown = s->own = {addedShown_->first, master_, addedShown_->second};  // (VS.52: nobody picked that)
  if (kept_ != nullptr) s->own = {kept_->pick, kept_->master, kept_->addedOnly};
  if (const ArrangementView* arr = arrangementOf(tree()); arr != nullptr) s->selection = arr->selection();
  else s->selection.tracks = ctx_.selectedTracks();
  return s;
}

std::string VisualizerWindow::stepName(const ViewState& from, const ViewState& to, const PointerEvent* by) const {
  const Seen &a = static_cast<const Seen&>(from), &b = static_cast<const Seen&>(to);
  if (b.picks != a.picks)
    if (std::string shown = shownName(a, b); !shown.empty()) return shown;
  const bool twice = by != nullptr && by->type == PointerType::Down && by->button == PointerButton::Middle && by->clickCount == 2;
  if (b.turn.mode != a.turn.mode) return b.turn.mode == TurnMode::Flat ? "Flat View" : b.turn.mode == TurnMode::Front ? "Front View" : b.turn.atHome ? "3D View" : "Turn View";
  constexpr const char* kSwitched[Seen::kSwitches] = {"Stereo Image", "Spectrogram", "Summed", "After", "Cancelled", "EQ Plane", "Ahead", "Follow Playhead", "Follow Selection", "Mixer", "Lines"};
  if (b.on_[Seen::Cancelled] && !a.on_[Seen::Cancelled]) return kSwitched[Seen::Cancelled];  // (it brings Summed)
  for (size_t i = 0; i < Seen::kSwitches; ++i)
    if (a.on_[i] != b.on_[i]) return kSwitched[i];
  if (a.marks != b.marks) return "EQ Marks";
  if (a.slope != b.slope) return "Tilt";
  for (const auto& [was, is] : {std::pair{a.song.get(), b.song.get()}, std::pair{a.stereo.get(), b.stereo.get()}}) {
    if (*was == *is) continue;
    if (is->empty()) return "Clear Highlight";
    const HighlightShape::Bounds &x = was->bounds(), &y = is->bounds();
    const auto alike = [](double p, double q) { return std::fabs(p - q) <= 1e-6 * (std::fabs(p) + std::fabs(q)); };
    const bool same = was->points().size() == is->points().size() && was->isBox() == is->isBox() && alike(x.x1 - x.x0, y.x1 - y.x0) && alike(x.row1 - x.row0, y.row1 - y.row0);
    return same && !was->empty() ? "Move Highlight" : "Highlight";
  }
  if (b.turnedFrom(a)) {
    if (twice || b.turn.atHome) return "Reset View";
    if (a.turn.pose.yaw != b.turn.pose.yaw || a.turn.pose.pitch != b.turn.pose.pitch) return "Turn View";
    return a.turn.pose.zoom != b.turn.pose.zoom ? "Zoom View" : "Move View";
  }
  if (const bool time = b.timeFrom(a), rows = b.rowsFrom(a); time || rows) {
    if (twice) return "Reset View";
    return (time && a.print.pxPerTick != b.print.pxPerTick) || (rows && std::fabs((b.print.row1 - b.print.row0) - (a.print.row1 - a.print.row0)) > 1e-6) ? "Zoom View" : "Move View";
  }
  return {};
}

void VisualizerWindow::goTo(const ViewState& from, const ViewState& to) {
  const Seen &a = static_cast<const Seen&>(from), &b = static_cast<const Seen&>(to);
  const auto differs = [&](Seen::Switch s) { return a.on_[s] != b.on_[s]; };
  // Which halves there are first: the rest is seen in them.
  const bool views = differs(Seen::Image) || differs(Seen::Spectrogram);
  if (views) {
    stereoToggle_->setOn(b.on_[Seen::Image]), printToggle_->setOn(b.on_[Seen::Spectrogram]);
    applyViews();
    if (tree() != nullptr) tree()->layoutNow();  // (the camera goes back in the pane it was in)
  }
  constexpr std::pair<Seen::Switch, Sound> kOfSound[] = {{Seen::Summed, Sound::Summed}, {Seen::After, Sound::After}, {Seen::Cancelled, Sound::Marks}};
  bool sources = false;
  for (const auto& [s, sound] : kOfSound)
    if (differs(s)) soundToggle(sound).setOn(b.on_[s]), sources = true;
  if (differs(Seen::Plane)) plane_->setOn(b.on_[Seen::Plane]), turn().setPlaneOn(b.on_[Seen::Plane]);
  if (differs(Seen::Ahead)) print_->setAhead(b.on_[Seen::Ahead]);
  if (differs(Seen::Runs)) print_->setRuns(b.on_[Seen::Runs]);
  if (a.slope != b.slope) turn().setSlope(b.slope);
  if (a.marks != b.marks || differs(Seen::Lines)) {
    look_ = b.look, markLines_ = b.on_[Seen::Lines];
    marks_->setOn(b.marks != MarkLook::Off);
    applyTool();
  }
  if (sources) refresh();
  if (differs(Seen::Mixer)) mixer_->setOn(b.on_[Seen::Mixer]), mixer_->onToggle(b.on_[Seen::Mixer]);
  if (differs(Seen::Follow)) follow_->setOn(b.on_[Seen::Follow]), follow_->onToggle(b.on_[Seen::Follow]);
  if (a.picks != b.picks || a.shown.addedOnly != b.shown.addedOnly || differs(Seen::Follow)) showAgain(a, b);  // (After ends what shows only the added)
  if (const bool song = !(*a.song == *b.song), stereo = !(*a.stereo == *b.stereo); song || stereo) {
    const std::shared_ptr<const HighlightShape> inSong = song ? b.song : readout_->tool(HighlightReadout::On::Song).settled(), inImage = stereo ? b.stereo : readout_->tool(HighlightReadout::On::Stereo).settled();
    readout_->put(*inSong, *inImage, b.on);
  }
  if (a.start != b.start && ctx_.startMarker() == a.start) ctx_.placeStart(b.start);  // (else somebody has put it elsewhere since)
  if (b.turnedFrom(a) || views) turn().goTo(b.turn);
  PrintPane::Place at = print_->place();
  if (b.timeFrom(a)) {
    at.origin = b.print.origin, at.pxPerTick = b.print.pxPerTick, at.back = b.print.back;
    if (print_->pages() != a.pages && ctx_.playing()) {
      // It went on with the song since: only the zoom goes back, about the playhead, which stays in view.
      const double now = static_cast<double>(print_->playhead().value_or(ctx_.startMarker())), was = print_->place().origin;
      at.origin = now - (now - was) * print_->place().pxPerTick / at.pxPerTick;
    }
  }
  if (b.rowsFrom(a)) at.row0 = b.print.row0, at.row1 = b.print.row1;
  print_->goTo(at);
  remember();
}

std::string VisualizerWindow::shownName(const Seen& a, const Seen& b) const {
  if (a.shown == b.shown && a.whole == b.whole && a.selection.tracks == b.selection.tracks) return {};
  if (b.shown.addedOnly) return "Show Added";
  const auto name = [&](doc::TrackId t) {
    const doc::Track* const track = doc::findTrackPtr(*ctx_.doc(), t);
    return track != nullptr ? track->name : std::string("Track");
  };
  if (b.shown.pick.only().valid()) return "Show " + name(b.shown.pick.only());
  const doc::TrackId was = a.shown.pick.splitGroup(), is = b.shown.pick.splitGroup();
  if (is == was) return "Show All";
  const std::span<const VisualizerSource> all = port_.sources();
  doc::TrackId up = was;  // … or a group that one is in
  for (size_t n = 0; up.valid() && up != is && n <= all.size(); ++n) {
    const auto at = std::find_if(all.begin(), all.end(), [&](const VisualizerSource& s) { return s.track == up; });
    up = at != all.end() ? at->parent : doc::TrackId{};
  }
  return up == is ? "Leave " + name(was) : "Open " + name(is);
}

// What was selected goes back too where a name in here selected something else: with Follow on that is what is shown. (What is gone since is left out.)
void VisualizerWindow::showAgain(const Seen& a, const Seen& b) {
  if (a.picks != b.picks && a.selection.tracks != b.selection.tracks) {
    ArrangementView::Selection s = b.selection;
    const doc::Project& p = *ctx_.doc();
    std::erase_if(s.tracks, [&](doc::TrackId t) { return doc::findTrackPtr(p, t) == nullptr; });
    std::erase_if(s.clips, [&](const doc::ClipRef& c) {
      const doc::Track* const t = doc::findTrackPtr(p, c.track);
      return t == nullptr || std::none_of(t->clips.begin(), t->clips.end(), [&](const doc::ClipSlot& x) { return x.id == c.clip; });
    });
    if (ArrangementView* arr = arrangementOf(tree()); arr != nullptr) arr->setSelection(std::move(s));
    else ctx_.setSelectedTracks(std::move(s.tracks));
  }
  if (follow_->on()) follow(true);
  const Seen::Shown& to = kept_ != nullptr ? b.shown : b.own;
  if (kept_ != nullptr) kept_->pick = b.own.pick, kept_->master = b.own.master, kept_->addedOnly = b.own.addedOnly;
  if (follow_->on()) {
    if (addedOnly_ == to.addedOnly && whole_ == b.whole) return;
  } else {
    picked();
    pick_ = to.pick, master_ = to.master, hovered_ = {};
  }
  addedOnly_ = to.addedOnly, whole_ = b.whole;
  refresh();
}

bool VisualizerWindow::hasFocus() const {
  const UiTree* t = tree();
  const Widget* f = t != nullptr ? t->focus() : nullptr;
  const OverlayLayer* layer = OverlayLayer::of(*this);
  const Widget* card = layer != nullptr ? layer->find("response-card") : nullptr;  // (the stereo image's settings are the window's)
  const auto in = [&](const Widget* w) { return w != nullptr && (f == w || w->isAncestorOf(*f)); };
  return f != nullptr && (in(this) || in(card));
}

bool VisualizerWindow::held() const {
  const UiTree* t = tree();
  const Widget* c = t != nullptr ? t->captured() : nullptr;
  return c != nullptr && (c == this || isAncestorOf(*c));
}

}  // namespace pq::views::visualizer
