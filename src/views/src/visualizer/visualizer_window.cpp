#include "visualizer_window.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "../common/paint.h"
#include "../panel/cable_source.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/shell/shell.h"
#include "pq/views/visualizer.h"
#include "edge_filter.h"
#include "eq_brush_tool.h"
#include "eq_lines.h"
#include "eq_shape.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "response_card.h"

namespace pq::views {

using namespace pq::ui;

namespace visualizer {

// ---- the window ----------------------------------------------------------------------------------------------------------

namespace {
constexpr const char* kStereoInfo = "Shows or hides the stereo image: where every track sits between left and right.";
constexpr const char* kNoRoom = "There is no room for the stereo image: make the window higher.";
}  // namespace

VisualizerWindow::VisualizerWindow(ViewContext& ctx, VisualizerPort& port) : FloatingWindow("visualizer", "Visualizer", kMinW, kMinH), ctx_(ctx), port_(port) {
  addBar();
  legend_->onHover = [this](doc::TrackId t) {
    hovered_ = t;
    applySources();
  };
  addFollow();
  legend_->onPick = [this](doc::TrackId t, bool open) {
    ++picks_;
    if (follow_->on() && t != kAddedTrack) return select(!open && !addedOnly_ && pick_.only() == t ? above() : t);
    if (follow_->on() && pick_.only().valid()) select(above());  // (it is of all of them)
    picked();
    if (t == kAddedTrack) {
      if (pick_.only().valid()) pick_.toggleOnly(pick_.only());
      addedOnly_ = !addedOnly_;
      hovered_ = {};
      refresh();
      return;
    }
    addedOnly_ = false;
    if (open) pick_.split(t);
    else pick_.toggleOnly(t);
    hovered_ = {};
    refresh();
  };
  legend_->onChoose = [this](doc::TrackId t, ui::Mods mods) { return choose(t, mods); };
  back_->onBack = [this] {
    ++picks_;
    if (follow_->on()) return select({});
    picked();
    addedOnly_ = false;
    (void)pick_.back();
    refresh();
  };
  const ViewPrefs& p = ctx.viewPrefs();
  stereoToggle_ = &add<Toggle>("show-stereo", "Stereo Image", ToggleStyle::Choice, p.visualizerStereo);
  printToggle_ = &add<Toggle>("show-spectrogram", "Spectrogram", ToggleStyle::Choice, p.visualizerSpectrogram || !p.visualizerStereo);
  stereoToggle_->setInfo("Stereo Image", kStereoInfo);
  printToggle_->setInfo("Spectrogram", "Shows or hides the spectrogram of the song.");
  for (Toggle* t : {stereoToggle_, printToggle_}) t->setFocusable(false);
  stereoToggle_->onToggle = [this](bool on) { setShown(View::Stereo, on); };
  printToggle_->onToggle = [this](bool on) { setShown(View::Spectrogram, on); };
  addTools();
  split_ = &add<Splitter>("views", Splitter::Axis::Vertical, p.visualizerSplit);
  split_->setLimits(static_cast<int32_t>(StereoPane::kMinH), kUnbounded, static_cast<int32_t>(PrintPane::kMinH));
  split_->onUserMoved = [this] { remember(); };
  stereo_ = &split_->add<StereoPane>(ctx, port);
  stereo_->setResponse(clamped(p.visualizerResponse));
  stereo_->onAdjust = [this](bool button) {
    if (!openResponse() && button) (void)closeResponse();
  };
  print_ = &split_->add<PrintPane>(ctx, port);
  print_->setEdges(edges_.get());
  stereo_->onAway = print_->onAway = [this] { updateLooking(); };
  stereo_->onPointed = print_->onPointed = [this](std::optional<uint32_t> source) {
    doc::TrackId t;
    for (const VisualizerSource& s : port_.sources())
      if (source && s.source == *source) t = s.track;
    if (source && after_ && *source == chain_.added) t = kAddedTrack;
    legend_->setLit(t);
  };
  barEdge_ = &add<BarEdge>(*bar_);  // (over the pictures and the bar)
  barEdge_->onSizing = [this] {
    if (kept_ != nullptr) kept_->barH = 0;  // (a solo of the card keeps the pictures' place: until this)
  };
  barEdge_->onSized = [this] { remember(); };
  readout_ = &add<HighlightReadout>(ctx, port, *stereo_, *print_);  // (the last one: over both)
  readout_->onHover = legend_->onHover;
  readout_->onPick = [this](doc::TrackId t) {
    ++picks_;
    if (t == kAddedTrack || follow_->on()) {
      legend_->onPick(t, false);
      return;
    }
    selectTrack(t);
    if (!showBeside(t)) legend_->onPick(t, false);
  };
  readout_->onEq = [this](doc::TrackId t, Vec2 at) { cardMenu(at, t); };
  print_->onMenu = [this](Vec2 at, const PointedAt& what) { pointedMenu(at, what); };
  readout_->onSolo = [this] { (void)followSolo(); };
  addAdded();
  readout_->setFind(tools_->finding());
  readout_->onFind = [this](const FindSettings& f, bool done) {
    tools_->setFind(f);
    if (done) remember();
  };
  turn().setHighlight(&readout_->tool(HighlightReadout::On::Song));
  turn().setMotion(&bands_);
  turn().setPlaneOn(plane_->on());
  turn().setSlope(ctx.viewPrefs().visualizerTilt);
  turn().onSlope = [this] { remember(); };
  turn().handDb = [this] { return print_->tool() != nullptr ? tools_->settings().strength : 0.0; };
  turn().setMode(ctx.viewPrefs().visualizerTurn, false);
  turn().onMode = [this] {
    applyTurn();
    remember();
  };
  applyTurn();
  applyViews();
  steps_ = std::make_unique<ViewSteps>(ctx, static_cast<SteppingView&>(*this));
  docSub_ = ctx.subscribe([this](const doc::StoreEvent& e) {
    // (Another project's tracks may have the ids of this one's: what was picked means nothing there.)
    if (e.kind != doc::StoreEventKind::Reset && followSolo()) return;
    kept_ = nullptr;
    addedOnly_ = whole_ = false;
    if (e.kind == doc::StoreEventKind::Reset) taken_ = ctx_.selectedTracks(), pick_ = {};
    // What is soloed is what the user listens to now: it is shown, whatever was picked here before (but for what is selected: refresh()).
    pick_.resolo(port_.sources(), solo_, soloed());
    picked();
    refresh();
  });
  port_.changed = [this] {
    settleAdded();
    refresh();
    settle();
    stereo_->printsChanged();
    print_->printsChanged();
    readout_->printsChanged();
  };
}

VisualizerWindow::~VisualizerWindow() { closed(); }

void VisualizerWindow::closed() {
  if (!std::exchange(open_, false)) return;
  eqSub_ = {}, handSub_ = {}, selectionSub_ = {};
  turn().onMode = nullptr;
  turn().handDb = nullptr;
  turn().setEdited({});
  turn().setMotion(nullptr);
  print_->setTool(nullptr);
  print_->setEdges(nullptr);
  lines_->setTarget({});
  brush_->setTarget({});
  brush_->finish();
  bands_.follow(BandMotion::kMaster, nullptr);
  if (observing_ != nullptr) observing_->removeObserver(this);
  observing_ = nullptr;
  port_.changed = nullptr;
  port_.hearAdded({});
  updateLooking();
  docSub_ = {};
  steps_ = nullptr;
}

void VisualizerWindow::updateLooking() {
  const bool on = open_ && (placed(*stereo_) || placed(*print_));
  if (std::exchange(looking_, on) == on) return;
  bar_->setWatched(on);
  port_.look(on);
  followBands();
  if (sign_ != nullptr && !sign_->text().empty()) requestFrame();  // (settleAdded: this is in the middle of a layout)
}

void VisualizerWindow::onFrame(double now) {
  if (waits_) follow();
  settleAdded();
  brush_->turn(now);  // (strokes that were let go: some of the work on them; it asks for the next frame as long as there are any)
}

// A press anywhere but on the picture that is being painted on, in the whole application: whatever it does works on a document that
// has all the strokes in it, as a command does (doc::LateEdits; ViewContext's actions). The next stroke does not wait for them.
void VisualizerWindow::onPointerDown(Vec2 at) {
  if (brush_->waiting() == 0) return;
  if (tools_->mode() == PlotMode::EqBrush)
    for (const Widget* w = tree()->hitTest(at); w != nullptr; w = w->parent())
      if (w == print_) return;
  (void)ctx_.settledDoc();
}

bool VisualizerWindow::shown(View v) const noexcept { return v == View::Stereo ? stereo_->visible() : print_->visible(); }

void VisualizerWindow::setShown(View v, bool on) {
  // One of them always stays: hiding the last one shows the other.
  Toggle& self = v == View::Stereo ? *stereoToggle_ : *printToggle_;
  Toggle& other = v == View::Stereo ? *printToggle_ : *stereoToggle_;
  self.setOn(on);
  if (!on) other.setOn(true);
  applyViews();
  remember();
  if (v != View::Stereo || !on || tree() == nullptr) return;
  tree()->layoutNow();
  if (!stereo_->visible()) ctx_.setStatus(kNoRoom);
}

void VisualizerWindow::applyViews() {
  stereo_->setVisible(stereoToggle_->on());
  print_->setVisible(printToggle_->on());
  tools_->setVisible(printToggle_->on());
  readout_->viewsChanged();
  for (Toggle* t : {marks_, plane_, turns_[0], turns_[1], turns_[2]}) t->setVisible(printToggle_->on());
  marksMenu_->setVisible(printToggle_->on());
  for (Toggle* t : sounds_) t->setVisible(printToggle_->on());
  view_->setVisible(printToggle_->on());
  split_->invalidateArrange();
  invalidateArrange();
}

// ---- the names, with the mixer (VS.34) ------------------------------------------------------------------------------------

void VisualizerWindow::addBar() {
  bar_ = &add<SourceBar>(ctx_);
  legend_ = &bar_->names();
  bar_->setHigh(static_cast<float>(ctx_.viewPrefs().visualizerMixerH));
  back_ = &add<Legend>("back");
  back_->setInfo("Back", "Shows everything again: what is behind the names below.");
  mixer_ = &add<Toggle>("mixer", "Mixer", ToggleStyle::Accent, ctx_.viewPrefs().visualizerMixer);
  mixer_->setInfo("Mixer", "The mixer of what is shown, along the bottom: volume, pan, mute, solo and level of every track, of the group they are in and of the master. It is the "
                           "same as in the arrangement. Switched off, only the names are there.");
  mixer_->setFocusable(false);
  mixer_->onToggle = [this](bool on) {
    bar_->setMixing(on);
    refresh();
    remember();
  };
  bar_->setMixing(mixer_->on());
  // The keys are the picture's again, as after the tools' own controls.
  bar_->onWorked = [this] {
    if (tree() != nullptr && print_->visible()) tree()->setFocus(print_);
  };
  bar_->group().setUp(true);
  bar_->group().setInfo("Group", "The group these tracks are in, with its own volume and pan: turned down or off, it dims its tracks in the picture too, and its pan moves them in the stereo image. Click its name to see all of its tracks again, or the way out of it.");
  bar_->group().onPick = [this](doc::TrackId group, bool) {
    ++picks_;
    if (follow_->on()) return select(pick_.only().valid() || addedOnly_ ? group : above());
    back_->onBack();
  };
  bar_->master().setInfo("Master", "The master track. Its volume is for listening and does not dim the picture. Click its name to see everything there is.");
  bar_->master().onPick = [this](doc::TrackId, bool) {
    ++picks_;
    if (follow_->on()) return select({});
    picked();
    addedOnly_ = false;
    pick_ = {};
    refresh();
  };
}

// With the mixer under the names a solo takes nobody away: from strip to strip is how one goes on listening, and a second one is
// soloed beside the first. (A group that is soloed shows its members: they are what is listed, under the group's own strip.)
std::vector<uint32_t> VisualizerWindow::inBar() const {
  if (!bar_->mixing() || solo_.empty()) return shown_;
  std::vector<uint32_t> all = shownSources(port_.sources(), {}, pick_);
  return std::all_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return std::find(all.begin(), all.end(), i) != all.end(); }) ? all : shown_;
}

// ---- the EQ (VS.4) ---------------------------------------------------------------------------------------------------------

void VisualizerWindow::addTools() {
  tools_ = &add<ToolStrip>();
  PaintSettings last;  // (the tool in hand is not remembered: a window opens finding)
  last.strength = static_cast<double>(ctx_.viewPrefs().visualizerLineDb), last.width = static_cast<double>(ctx_.viewPrefs().visualizerLineWidth);
  tools_->setSettings(last);
  tools_->setFind({ctx_.viewPrefs().visualizerFindRegion, static_cast<double>(ctx_.viewPrefs().visualizerFindSize)});
  lines_ = std::make_unique<EqLines>(ctx_, *tools_);
  lines_->onEq = [this](doc::DeviceId) {
    choose(lines_->target());
    applyTool();
  };
  brush_ = std::make_unique<EqBrushTool>(ctx_, *tools_);
  lines_->lost = brush_->lost = [this] { takeBack(); };
  brush_->setPerPass(static_cast<double>(ctx_.viewPrefs().visualizerBrushDb));
  edges_ = std::make_unique<EdgeFilter>(ctx_, *lines_);
  brush_->turnWanted = [this] {
    requestFrame();
    if (observing_ == nullptr && tree() != nullptr) (observing_ = tree())->addObserver(this);
  };
  brush_->onEq = [this](const doc::PaintTarget& t) {
    choose(t);
    applyTool();
  };
  lines_->thresholdAt = [this](double hz, double q, uint32_t type, double gainDb) -> std::optional<double> {
    const std::optional<Loudness> loud = loudAt(target(), {dsp::bandHears(type), hz, q, {}}, 0.0, 1e15);
    return loud ? std::optional(thresholdFor(*loud, gainDb, doc::kBandRatio)) : std::nullopt;
  };
  lines_->nowDb = [this](doc::DeviceId band) { return bands_.now(band); };
  brush_->thresholdsFor = [this](const doc::PaintTarget& at, const doc::BrushFit& fit) {
    std::vector<double> out;
    const LaneTime time = measuredAt(at.track);
    for (const doc::BrushTrack& t : fit.tracks) {
      double most = 0.0;
      for (const doc::Breakpoint& g : t.gain) most = std::max(most, std::fabs(doc::paintUnits(doc::BandRole::Gain, static_cast<double>(g.value))));
      LevelBand band;
      band.at = [&t, &time](double heard) {
        const double tick = time.lane(heard);
        return std::pair{doc::paintUnits(doc::BandRole::Frequency, static_cast<double>(evalAutomation(std::span<const doc::Breakpoint>(t.frequency), tick))),
                         doc::paintUnits(doc::BandRole::Q, static_cast<double>(evalAutomation(std::span<const doc::Breakpoint>(t.q), tick)))};
      };
      const std::optional<Loudness> loud = loudAt(at, band, time.heard(static_cast<double>(fit.from)), time.heard(static_cast<double>(fit.to)));
      out.push_back(loud ? thresholdFor(*loud, most, doc::kBandRatio) : doc::kBandThresholdDb);
    }
    return out;
  };
  tools_->setDynamicOffered(true);
  tools_->onListensTo = [this](Vec2 at) { openSourceMenu(at); };
  tools_->onMode = [this](PlotMode m) {
    if (m == PlotMode::EqLine) put_ = PlotMode::Find;  // (another one instead of the brush that Front put away)
    invalidateArrange();  // (the strip's height)
    applyTool();
    if (m == PlotMode::EqLine) lines_->select(lines_->selected());  // (taken in the turned view while the strip was the brush's)
    if (m != PlotMode::Find && tools_->mode() == m && turn().mode() == TurnMode::Turned)
      ctx_.setStatus(m == PlotMode::EqLine ? "EQ Line: the left button draws on the land, the right one turns it." : "EQ Brush: the left button raises or lowers the land, the right one turns it.");
  };
  tools_->onShape = [this](uint32_t type) {
    if (tools_->mode() == PlotMode::EqLine) lines_->shapePicked(type);
    if (tools_->mode() == PlotMode::EqBrush) brush_->shapePicked();
    if (turn().on()) turn().markDirty();
  };
  tools_->onEq = [this](Vec2 at) { openEqMenu(at); };
  constexpr const char* kTurns[3][3] = {
      {"flat", "Flat", "The spectrogram from above: time runs to the right, pitch upwards. The view to paint in exactly. Drag with the "
       "middle button to move it, with the right one to turn it."},
      {"turned", "3D",
       "The spectrogram as a landscape: its front edge is what sounds now, what came before runs away from it. Drag "
       "with the right button to turn it, from Flat and Front as well, with the middle one to move it, and zoom with the wheel; press 3D again for this view of "
       "it. With EQ Line or EQ Brush in hand the left button raises and lowers the land."},
      {"front", "Front", "The spectrum of what sounds now, from the front, with the EQ over it as its own panel shows it: drag its bands. The right button turns it, "
       "the middle one moves it, the wheel zooms."}};
  for (size_t i = 0; i < 3; ++i) {
    turns_[i] = &add<Toggle>(kTurns[i][0], kTurns[i][1], ToggleStyle::Choice, i == 0);
    turns_[i]->setInfo(kTurns[i][1], kTurns[i][2]);
    turns_[i]->setFocusable(false);
    turns_[i]->onToggle = [this, i](bool) {
      turn().setMode(static_cast<TurnMode>(i));
      applyTurn();  // (the one that is on stays on)
    };
  }
  addSounds();
  marks_ = &add<Toggle>("marks", "EQ Marks", ToggleStyle::Accent, ctx_.viewPrefs().visualizerMarks != MarkLook::Off);
  marks_->setInfo("EQ Marks",
                  "Shows where the EQ acts: every EQ line and brush stroke leaves a mark in the spectrogram, however it is turned, blue for a cut and amber "
                  "for a boost. A dynamic one is hatched and fills up as far as it works. Off: only the one you point at or have selected is seen. The arrow "
                  "beside it has other looks, and a line along each.");
  marks_->setFocusable(false);
  marks_->onToggle = [this](bool) {
    applyTool();
    remember();
  };
  look_ = ctx_.viewPrefs().visualizerMarks != MarkLook::Off ? ctx_.viewPrefs().visualizerMarks : ctx_.viewPrefs().visualizerMarkLook;
  markLines_ = ctx_.viewPrefs().visualizerMarkLines;
  marksMenu_ = &add<EqChip>("marks-look", "EQ Marks");
  marksMenu_->set({{}, "How the marks of the EQ lines and strokes look: as a cloud, with an outline, or as lines of equal gain.", false, true});
  marksMenu_->onOpen = [this](Vec2 at) { openMarksMenu(at); };
  view_ = &add<EqChip>("view", "View");
  view_->set({"View", "What is seen in the spectrogram: which sound it is, and what of the EQ. In a wider window each of them has a button.", false, true, {}, 0});
  view_->onOpen = [this](Vec2 at) { openViewMenu(at); };
  plane_ = &add<Toggle>("eq-plane", "EQ Plane", ToggleStyle::Accent, ctx_.viewPrefs().visualizerPlane);
  plane_->setFocusable(false);
  plane_->onToggle = [this](bool on) {
    turn().setPlaneOn(on);
    remember();
  };
  // Turned with the mouse: the keys are the spectrogram's again (Delete takes the selected line away; in the control it would set its
  // default). A click alone leaves them with the control, to type a value.
  const auto turned = [this] {
    remember();
    if (const Widget* c = tree() != nullptr ? tree()->captured() : nullptr; c != nullptr && c->parent() == tools_) tree()->setFocus(print_);
  };
  tools_->onFind = [this, turned](ToolStrip::Phase p) {
    readout_->setFind(tools_->finding());
    if (p == ToolStrip::Phase::End) turned();
  };
  tools_->onSettings = [this, turned](ToolStrip::Phase p) {
    if (turn().on()) turn().markDirty();
    // Let go: whichever has the document's gesture ends it, also if the tool was put away under the hand (the track was frozen).
    const bool over = p == ToolStrip::Phase::End || p == ToolStrip::Phase::Cancel;
    if (over || tools_->mode() == PlotMode::EqLine) lines_->settingsTurned(p);
    if (over || tools_->mode() == PlotMode::EqBrush) brush_->settingsTurned(p);
    if (p == ToolStrip::Phase::End) turned();
  };
  eqSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    if (e.kind == doc::StoreEventKind::Reset) takeBack(), chosen_.clear(), bands_.clear();  // (the new project's tracks may have the old one's numbers)
    lines_->documentChanged();
    brush_->documentChanged();
    applyTool();  // (frozen, a first instrument, another EQ at the end)
    if (eqsMoved()) applySources();
  });
  handSub_ = ctx_.observe([this](uint32_t bits) {
    if ((bits & view_change::kAutomation) != 0 && eqsMoved()) applySources();
  });
}

// ---- which sound (VS.12) ---------------------------------------------------------------------------------------------------

namespace {
constexpr const char* kSummedInfo =
    "Shows everything as the one sound it is together, as loud as it really is: what two tracks take from each other is not there. The colour is a blend "
    "of the tracks', by how much each one puts into it; grey is sound of none of them, such as a track that is not shown or was changed since.";
constexpr const char* kAfterInfo =
    "Shows the sound behind the effects and the volume of the group, or of the master track at the top level, instead of in front of them. \"Added\" among the "
    "names is what the effects put in themselves, such as a reverb's tail. What leaves them is only listened to while this is on: play the song for it.";
constexpr const char* kEstimateInfo =
    " The effects only ever hear the tracks together, so how loud one track is behind them is an estimate: its own sound, times what they do to all of them. "
    "Summed shows the real sound.";
constexpr const char* kMarksInfo =
    "Marks the places where tracks cancel each other out: clearly more goes in than is left in the sum, which is shown with it (Summed). Point at one to read how "
    "much is missing and whose it is. It compares them in front of the effects, so an effect, a volume or a muted track is never taken for it.";
}  // namespace

void VisualizerWindow::addSounds() {
  const ViewPrefs& p = ctx_.viewPrefs();
  const bool on[3] = {p.visualizerSummed, p.visualizerAfter, p.visualizerCancelled && p.visualizerSummed};
  constexpr const char* kNames[3][2] = {{"summed", "Summed"}, {"after", "After"}, {"cancelled", "Cancelled"}};
  for (size_t i = 0; i < 3; ++i) {
    sounds_[i] = &add<Toggle>(kNames[i][0], kNames[i][1], ToggleStyle::Accent, on[i]);
    sounds_[i]->setFocusable(false);
    sounds_[i]->onToggle = [this, i](bool to) { setSound(static_cast<Sound>(i), to); };
  }
}

void VisualizerWindow::setSound(Sound s, bool on) {
  sounds_[static_cast<size_t>(s)]->setOn(on);
  // What cancels is seen in the sum: the one brings the other, and goes with it.
  if (s == Sound::Marks && on) soundToggle(Sound::Summed).setOn(true);
  if (s == Sound::Summed && !on) soundToggle(Sound::Marks).setOn(false);
  refresh();
  remember();
}

bool VisualizerWindow::goesIn(const VisualizerSource& s) const noexcept {
  return !container_.valid() || std::find(chain_.members.begin(), chain_.members.end(), s.source) != chain_.members.end();
}

void VisualizerWindow::readChain() {
  Toggle &summed = soundToggle(Sound::Summed), &after = soundToggle(Sound::After);
  const std::span<const VisualizerSource> all = port_.sources();
  const PaintedOn on = paintedOn(all, shown_, master_);
  // The group they are all in; at the top level the master.
  doc::TrackId into;
  std::string noSum, noAfter;
  if (shown_.empty()) noSum = noAfter = "There is no track to show.";
  else {
    into = all[shown_[0]].parent;
    if (std::any_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return all[i].parent != into; })) {
      noAfter = "These tracks are in different groups, so they go through no effects together. Show the tracks of one group, or all of them.";
      into = {};
    } else if (!into.valid() && ctx_.doc()->master) into = ctx_.doc()->master->id;
    if (on.what == PaintedOn::What::Nothing)
      noSum = "These tracks are no whole group: their sum on its own is not in the song, so it is not analysed. Show the tracks of one group, or all of them.";
    else if (on.what == PaintedOn::What::One || pick_.only().valid() || addedOnly_) noSum = "Only one sound is shown: it is its own sum.";
  }
  const bool wantsSum = summed.on() && noSum.empty(), wantsAfter = after.on() && noAfter.empty();
  container_ = {};
  // The sum of what is shown is recorded whether Summed is on or not: who presses it after playing the song has it. What leaves the
  // chain only while After is on.
  port_.shows(into, after.on());
  const VisualizerChain* c = into.valid() ? port_.chain(into, wantsAfter) : nullptr;
  if (wantsSum || wantsAfter) {
    const bool there = c != nullptr && std::any_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return std::find(c->members.begin(), c->members.end(), all[i].source) != c->members.end(); });
    if (there) chain_ = *c, container_ = into;
    else {
      const std::string none = std::string("None of these tracks goes into ") + (into == ctx_.doc()->master->id ? "the master track." : "its group.");
      if (wantsSum) noSum = none;
      if (wantsAfter) noAfter = none;
    }
  }
  summing_ = wantsSum && container_.valid(), after_ = wantsAfter && container_.valid();
  if (leaveAdded(into)) return readChain();  // VS.52
  if (!after_ && std::exchange(addedOnly_, false)) return readChain();  // (it is not one sound any more: there may be a sum)
  summed.setEnabled(noSum.empty());
  summed.setInfo("Summed", noSum.empty() ? kSummedInfo : noSum);
  after.setEnabled(noAfter.empty());
  whereAfter_ = into.valid() ? paintedName(*ctx_.doc(), into) : std::string();
  const std::string name = whereAfter_.empty() ? "After" : "After " + whereAfter_;
  after.setText(name);
  after.setInfo(name, noAfter.empty() ? std::string(kAfterInfo) + (summing_ ? "" : kEstimateInfo) : noAfter);
  print_->setAfter(after_ ? whereAfter_ : std::string());
  soundToggle(Sound::Marks).setEnabled(noSum.empty());
  soundToggle(Sound::Marks).setInfo("Cancelled", noSum.empty() ? kMarksInfo : noSum);
}

doc::PaintTarget VisualizerWindow::target() const {
  return chosenOn(on_.what == PaintedOn::What::Master ? (ctx_.doc()->master ? ctx_.doc()->master->id : doc::TrackId{}) : on_.track);
}

doc::PaintTarget VisualizerWindow::chosenOn(doc::TrackId track) const {
  for (const doc::PaintTarget& t : chosen_)
    if (t.track == track) return t;
  return {track};
}

void VisualizerWindow::choose(const doc::PaintTarget& t) {
  std::erase_if(chosen_, [&](const doc::PaintTarget& c) { return c.track == t.track; });
  chosen_.push_back(t);
}

void VisualizerWindow::applyTurn() {
  for (size_t i = 0; i < 3; ++i) turns_[i]->setOn(static_cast<size_t>(turn().mode()) == i);
  const bool front = turn().mode() == TurnMode::Front;
  plane_->setEnabled(turn().mode() == TurnMode::Turned);
  plane_->setInfo("EQ Plane", turn().mode() == TurnMode::Flat ? "Seen from above there is no height to show the EQ in. Press 3D for its plane over the land."
                              : front                         ? "Seen from the front the plane is the EQ's curve itself. Press 3D to see it run back through the song."
                                                              : "Shows the EQ over the land: a hill where it boosts, a dent where it cuts, as deep as its dB, over the sound it acts on. Its front "
                                                                "edge is the EQ's curve: drag its bands there. It is away while the EQ does nothing in the whole song.");
  if (front && tools_->mode() == PlotMode::EqBrush) put_ = PlotMode::EqBrush;
  applyTool();
  if (front || put_ == PlotMode::Find) return;
  put_ = PlotMode::Find;
  if (turn().turnedByLeft()) return;  // (taken out of Front by hand: the same drag once more would paint)
  if (tools_->mode() == PlotMode::Find) tools_->setMode(PlotMode::EqBrush);  // (back in hand, if it can be and no other one was taken)
}

uint32_t VisualizerWindow::numberOf(doc::TrackId track) const noexcept {
  for (const VisualizerSource& s : port_.sources())
    if (s.track == track) return s.source;
  return BandMotion::kMaster;
}

// The edit that is being made here goes back, whoever has it in hand: a tool, an edge of the flat picture, a node or an end of the EQ on the
// land, a control of the strip. For whatever takes away what is edited while a button is held: its track is frozen or gone, another one is
// drawn on, its EQ or the edit before was taken away (EqLines::lost, EqBrushTool::lost), another project is opened.
void VisualizerWindow::takeBack() {
  turn().takeBack();
  if (!lines_->holding() && !brush_->holding()) return;
  if (lines_->holding()) (void)lines_->cancel();
  if (brush_->holding()) (void)brush_->cancel();
  // (The rest of a drag in the strip would change what is there now.)
  if (UiTree* t = tree(); t != nullptr && t->captured() != nullptr && t->captured()->parent() == tools_) t->releaseCapture();
}

void VisualizerWindow::applyTool() {
  const uint32_t mine = ++applied_;
  const doc::PaintTarget t = target();
  const std::string refusal = t.track.valid() ? doc::paintRefusal(*ctx_.doc(), t, ctx_.paintEq(t)) : on_.refusal;
  if (!refusal.empty()) {
    takeBack();  // (first: a control of the strip that is put away under the hand keeps what it was turned to)
    if (mine != applied_) return applyTool();  // (what is refused here went back with it: a freeze in the hand's own gesture)
  }
  tools_->setEq(eqText(t, refusal));
  followBands();
  const bool turned = turn().mode() != TurnMode::Flat;
  tools_->setRefusal(refusal);
  tools_->setRefusal(PlotMode::EqBrush, turn().mode() == TurnMode::Front ? "Seen from the front there is no time to paint in. Press 3D or Flat for the brush; EQ Line works here too." : "");
  if (refusal.empty() && !keepTool_) refused_ = PlotMode::Find;  // (it could be taken again, and was not)
  tools_->setHint(turned ? "Here the left button works on the land, the right one turns it, the middle one, or Shift and the right one, moves it, and the wheel zooms." : "");
  const bool line = tools_->mode() == PlotMode::EqLine, brush = tools_->mode() == PlotMode::EqBrush;
  lines_->setTarget(t);  // (whatever is in hand: its filters come in from the picture's edges, and turned there is the plane)
  edges_->setRefusal(refusal);
  brush_->setTarget(brush ? t : doc::PaintTarget{});
  // A gesture that was going on ended there, and what else went back with it (a solo, a new track) has changed whose EQ it is: this was
  // called on the way, and what is known here is older. Once more: nothing is held now.
  if (mine != applied_) return applyTool();
  const LaneTime time = drawnTime();
  brush_->setTime(time);
  const doc::PaintEq* eq = ctx_.paintEq(t);
  if (line || brush) {
    const bool there = eq && std::any_of(eq->bands.begin(), eq->bands.end(), [](const doc::PaintBand& b) { return b.dynamic; });
    tools_->setDynamicThere(there, std::exchange(roomOf_, t.track) != t.track);
  }
  // Whose dynamic bands, and whether they come after what was printed: the EQ of the one source that is shown is in its print.
  // (After: a group's and the master's are in theirs too.)
  turn().setEdited(turned ? TurnView::Edited{t.track.valid() ? lines_.get() : nullptr, numberOf(t.track), on_.what != PaintedOn::What::One && !after_, time} : TurnView::Edited{});
  print_->setMarks(marks_->on() ? look_ : MarkLook::Off, eq ? eq->id : doc::DeviceId{}, markLines_);
  PlotTool* tool = line ? static_cast<PlotTool*>(lines_.get()) : brush ? brush_.get() : nullptr;
  if (tool != nullptr) tool->previewChanged = [this] { applySources(); };
  print_->setTool(tool);
  if (turn().on()) turn().markDirty();  // (the plane has room for what it does)
}

namespace {
std::string blockName(const doc::Project& p, doc::DeviceId id, const char* none) {
  const doc::Device* d = doc::findDevice(p, id).device;
  return d == nullptr || d->name.empty() ? std::string(none) : d->name;
}
// Where in the chain, for a sentence and for the menu.
std::string placeOf(const doc::Project& p, const doc::PaintEq& e) {
  if (e.nested) return "in " + blockName(p, doc::findDevice(p, e.id).device->group, "a group");
  return e.next.valid() ? "before " + blockName(p, e.next, "another device") : "at the end";
}
const char* whyNot(doc::EqForm f) {
  return f == doc::EqForm::Split ? "It works on left and right, or mid and side, apart: set it to Stereo to draw on it."
                                 : "It was rebuilt inside: its bands are not one after the other any more.";
}
}  // namespace

// What the strip says of the EQ. `refusal`: why it cannot be drawn on.
std::optional<EqChip::Text> VisualizerWindow::eqText(const doc::PaintTarget& t, const std::string& refusal) const {
  if (!t.track.valid()) return std::nullopt;
  const doc::Project& p = *ctx_.doc();
  const std::string of = paintedName(p, t.track);
  const std::optional<doc::PaintHome> home = ctx_.paintHome(t);
  const doc::PaintEq* e = home ? &home->eq : nullptr;
  EqChip::Text out;
  out.track = of;
  for (size_t i = 0; i < shownTracks_.size(); ++i)
    if (shownTracks_[i] == t.track) out.colour = packed(rgbOf(rampAt(shownColours_[i], 0.5f)));
  if (!e) {
    out.name = "new EQ";
    out.info = refusal.empty() ? "What you draw makes a new EQ on " + of + ". Click to pick one that is there." : refusal;
    return out;
  }
  out.live = e->active;
  out.name = blockName(p, e->id, "EQ") + (e->active ? "" : " (off)");
  out.info = "The EQ that is drawn on: " + placeOf(p, *e) + (e->nested ? " on " : e->next.valid() ? " on " : " of ") + of + ". Click to pick another one, or to make a new one.";
  if (!home->joins.empty())  // (VS.46)
    out.info += home->joins.size() == 1 ? " What you draw next puts the other EQ that drawing made here into it."
                                        : " What you draw next puts the other EQs that drawing made here into it.";
  if (!refusal.empty()) out.info += " " + refusal;
  if (!e->active) out.info += " It is switched off: nothing of it is heard.";
  if (e->form != doc::EqForm::Plain) return out;
  const bool container = on_.what != PaintedOn::What::One && !after_;  // (what it does is in no print)
  if (e->place == doc::EqPlace::Beside)
    out.info += container ? " Only a part of the sound goes through it, so the picture does not show what it does." : " Only a part of the sound goes through it, so the picture shows an edit only once it is played.";
  else if (e->place == doc::EqPlace::Under)
    out.info += container ? " \xE2\x89\x88 What comes after it answers to its sound, and that is not in the picture."
                          : " \xE2\x89\x88 What comes after it answers to its sound, so the picture of an edit is an estimate until it is played.";
  const bool dynamic = std::any_of(e->bands.begin(), e->bands.end(), [](const doc::PaintBand& b) { return b.active && b.dynamic; });
  if (dynamic) out.info += container ? " \xE2\x89\x88 Its dynamic bands answer to the sound: what they do is not in the levels of the flat picture. EQ Marks, 3D and Front show it." : " \xE2\x89\x88 Its dynamic bands answer to the sound: the picture shows what they do once it is played.";
  if (!e->outputKnown || !e->mixKnown || std::any_of(e->bands.begin(), e->bands.end(), [](const doc::PaintBand& b) { return b.active && b.moved; }))
    out.info += " A cable or automation moves a part of it: the picture leaves that part out.";
  out.estimate = !e->exact() || !e->told();
  return out;
}

void VisualizerWindow::openEqMenu(Vec2 at) {
  const doc::PaintTarget now = target();
  if (!now.track.valid()) return;
  const doc::Snapshot p = ctx_.doc();
  const std::optional<doc::PaintHome> home = ctx_.paintHome(now);
  const doc::DeviceId current = home ? home->eq.id : doc::DeviceId{};
  std::vector<MenuItem> items;
  const auto pick = [this](const doc::PaintTarget& t) {
    choose(t);
    applyTool();
    if (tools_->mode() == PlotMode::Find) tools_->setMode(PlotMode::EqLine);
  };
  bool off = false;
  for (const doc::PaintEq& e : ctx_.paintEqs(now.track)) {
    MenuItem i = MenuItem::item(blockName(*p, e.id, "EQ") + (e.active ? "" : " (off)"), [pick, to = doc::PaintTarget{now.track, e.id}] { pick(to); }, placeOf(*p, e));
    i.checked = e.id == current;
    i.enabled = e.form == doc::EqForm::Plain;
    i.info = i.enabled ? "Draw on this one." : whyNot(e.form);
    if (home && std::find(home->joins.begin(), home->joins.end(), e.id) != home->joins.end()) i.info = "Drawing made this one too: what you draw next puts it into the one that is ticked.";
    off = off || (i.checked && !e.active);
    items.push_back(std::move(i));
  }
  if (off)
    items.push_back(MenuItem::item("Switch On", [this, current] {
      if (const Status st = ctx_.store().dispatch(doc::SetDeviceActive{current, true}); !st.ok()) ctx_.setStatus(st.error().message);
    }));
  if (!items.empty()) items.push_back(MenuItem::sep());
  MenuItem fresh = MenuItem::item("New EQ at the end", [pick, to = doc::PaintTarget{now.track, {}, true}] { pick(to); });
  fresh.checked = !current.valid();
  fresh.enabled = doc::paintRefusal(*p, doc::PaintTarget{now.track, {}, true}).empty();
  fresh.info = "It is made with the first line, after everything else on the track, but before a limiter that ends it.";
  items.push_back(std::move(fresh));
  (void)openContextMenu(*this, at, std::move(items));
}

// ---- the sound that is pointed at (cut_here.h) ------------------------------------------------------------------------------

namespace {
std::string signedDb(double db) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%s%.3g dB", db < -0.05 ? "\xE2\x88\x92" : db > 0.05 ? "+" : "", std::fabs(db) < 0.05 ? 0.0 : std::fabs(db));
  return buf;
}
std::string hzOf(double hz) {
  char buf[24];
  stereo::hzText(static_cast<float>(hz), buf, sizeof buf);
  return buf;
}
}  // namespace

// Where a cut goes: the EQ that is drawn on, unless it is switched off: it would do nothing.
doc::PaintTarget VisualizerWindow::cutTarget(doc::TrackId track) const {
  const doc::PaintTarget t = chosenOn(track);
  const std::optional<doc::PaintEq> eq = t.eq.valid() ? doc::paintEq(*ctx_.doc(), t) : std::nullopt;
  return eq && !eq->active ? doc::PaintTarget{track} : t;
}

void VisualizerWindow::selectTrack(doc::TrackId t) {
  if (auto* arr = tree() != nullptr ? dynamic_cast<ArrangementView*>(tree()->find("main/body/top/track-area/arrangement")) : nullptr) arr->selectTrack(t, mod::kNone, false);
  else ctx_.setSelectedTrack(t);
}

void VisualizerWindow::pointedMenu(Vec2 at, const PointedAt& what) {
  const auto nothing = [&](const char* why) {
    MenuItem i = MenuItem::item(why);
    i.enabled = false;
    (void)openContextMenu(*this, at, {std::move(i)});
  };
  if (!listed()) return;
  if (!what.source) return nothing(what.other ? "What sounds here is of no track that is shown" : "Nothing sounds here");
  if (after_ && *what.source == chain_.added) return nothing("This is what the effects add: no track's own sound");
  for (const VisualizerSource& s : port_.sources()) {
    if (s.source != *what.source) continue;
    CutPlace place;
    place.hz = what.hz;
    // A sound that lasts longer than the bar: the bar.
    const TimeSigMap& sigs = ctx_.doc()->timeline->sigMap;
    const int64_t bar = sigs.ticksToBarBeat(static_cast<Ticks>(std::max(0.0, what.tick))).bar;
    const auto start = static_cast<double>(sigs.barToTicks(bar)), end = static_cast<double>(sigs.barToTicks(bar + 1)), whole = end - start;
    const double row = static_cast<double>(dsp::sourceRowOf(static_cast<float>(what.hz)));
    std::string moment;
    if (const auto m = momentOf(port_.prints(), s.source, what.tick, row, std::max(0.0, what.tick - whole), what.tick + whole)) {
      const bool held = m->second - m->first > whole;
      const HighlightShape::Time t = held ? HighlightShape::Time{start, end} : HighlightShape::Time{m->first, m->second};
      place.parts.push_back({t.x0, t.x1, place.hz, place.octaves});
      moment = barsOf(sigs, std::span(&t, 1)) + (held ? ": the bar you point at, as the sound there lasts longer." : ": as long as the sound there lasts.");
    }
    return openCutMenu(at, VisualizerSource(s), std::move(place), false, s.name + " at " + hzOf(what.hz), moment, "Nothing of it is known there: play the song once.");
  }
}

void VisualizerWindow::cardMenu(Vec2 at, doc::TrackId track) {
  const std::optional<HighlightReadout::Place> h = readout_->place();
  if (!h || !listed()) return;
  for (const VisualizerSource& s : port_.sources()) {
    if (s.track != track) continue;
    const auto middle = [](double lo, double hi) { return std::sqrt(lo * hi); };
    const auto width = [](double lo, double hi) { return std::max(0.1, std::log2(hi / std::max(1.0, lo))); };
    CutPlace place;
    place.hz = middle(h->lowHz, h->highHz), place.octaves = width(h->lowHz, h->highHz), place.drawn = true;
    std::vector<HighlightShape::Time> times;
    for (const HighlightReadout::Place::Part& p : h->parts) {
      times.push_back({p.from, p.to});
      place.parts.push_back({readout_->inPrint(p.from), readout_->inPrint(p.to), middle(p.lowHz, p.highHz), width(p.lowHz, p.highHz)});
    }
    return openCutMenu(at, VisualizerSource(s), std::move(place), true, s.name + ", " + hzOf(h->lowHz) + " \xE2\x80\x93 " + hzOf(h->highHz), barsOf(ctx_.doc()->timeline->sigMap, times),
                       "The stereo image has no bars: highlight the sound in the spectrogram to cut it only there.");
  }
}

void VisualizerWindow::openCutMenu(Vec2 at, const VisualizerSource& of, CutPlace place, bool card, const std::string& sound, const std::string& section, const std::string& noSection) {
  const doc::Snapshot p = ctx_.doc();
  const LaneTime time = timeOf(of.track);
  for (CutPart& part : place.parts) part.from = time.lane(part.from), part.to = time.lane(part.to);
  place.parts = sectionOf(std::move(place.parts));
  const bool has = !place.parts.empty();
  const doc::PaintTarget to = cutTarget(of.track);
  const std::string refusal = doc::paintRefusal(*p, to);
  const std::optional<doc::PaintEq> eq = refusal.empty() ? doc::paintEq(*p, to) : std::nullopt;
  std::vector<MenuItem> items;
  const auto heading = [&](std::string text) -> MenuItem& {
    MenuItem head = MenuItem::item(std::move(text));
    head.enabled = false;
    items.push_back(std::move(head));
    return items.back();
  };
  MenuItem& head = heading(sound);
  for (size_t i = 0; i < shownTracks_.size(); ++i)
    if (shownTracks_[i] == of.track) head.swatch = packed(rgbOf(rampAt(shownColours_[i], 0.5f)));
  for (const HighlightReadout::Source& s : readout_->sources())  // (who has a row while the pictures show only what is soloed)
    if (card && s.track == of.track) head.swatch = packed(rgbOf(rampAt(s.colour, 0.5f)));
  if (card && has) (void)heading("Bars " + section);
  items.push_back(MenuItem::sep());
  const char* pans = card && readout_->on() == HighlightReadout::On::Stereo ? " At every pan position: an EQ of a track does not tell left from right." : "";
  const std::string where = " at " + (card ? sound.substr(of.name.size() + 2) : hzOf(place.hz));
  const auto offer = [&](Cut how, const std::string& label, const std::string& said, const std::string& info) {
    const bool loud = whenLoud(how), song = how == Cut::Song || how == Cut::SongLoud;
    const CutLoudness known = loud && refusal.empty() && (song || has) ? loudFor(to, eq, place, how) : CutLoudness{};
    const std::string why = !refusal.empty() ? refusal : !song && !has ? noSection
                            : loud && std::none_of(known.begin(), known.end(), [](const std::optional<Loudness>& l) { return l.has_value(); })
                                ? song ? "Nothing of it was played yet, so nobody knows how loud it gets: play the song once." : "It was not played there yet, or nothing sounds there, so nobody knows how loud it gets: play these bars once."
                                : "";
    const CutSize size = cutSize(eq, place, how, known);
    const std::string by = (loud && !size.apart ? "up to " : "") + signedDb(size.apart ? -kCutStepDb : size.db) + (size.apart ? " more" : "");
    MenuItem i = MenuItem::item(label, [this, track = of.track, place, how, text = of.name + ": " + by + where + said] { cut(track, place, how, text); }, by);
    i.enabled = why.empty() && size.more == CutSize::More::Yes;
    i.info = !why.empty() ? why : size.more == CutSize::More::End ? "It is cut by 24 dB there already: that is all a band of an EQ does."
             : size.more == CutSize::More::Steady ? "It takes all it can of the loud moments there: the sound is about as loud all the time. To cut it more, cut it always." : info + pans;
    items.push_back(std::move(i));
  };
  const std::string on = " on " + of.name, seen = " The picture shows it once it is played.";
  if (card) {
    const std::string only = " Only in bars " + section + ": nothing changes in the rest of the song.";
    offer(Cut::Section, "Cut in this section", ", only in bars " + section + ".", "A stroke of the EQ Brush" + on + "." + only + " Once more here: the same stroke takes more.");
    offer(Cut::SectionLoud, "Cut in this section when it gets loud", " when it gets loud, only in bars " + section + ".", "A dynamic stroke of the EQ Brush" + on + ": it acts only while the sound there is loud." + only + seen);
    items.push_back(MenuItem::sep());
  } else {
    offer(Cut::Section, "Cut only this moment", ", only there.", "A stroke of the EQ Brush" + on + ". Bars " + section);
  }
  offer(Cut::Song, "Cut in the whole song", ", in the whole song.", "An EQ line" + on + ". Once more here: the same line takes more.");
  offer(Cut::SongLoud, "Cut in the whole song when it gets loud", " when it gets loud, in the whole song.",
        "A dynamic EQ line" + on + ". It acts only while the sound there is loud; how loud, it has from what was played." + seen);
  items.push_back(MenuItem::sep());
  if (card) {
    items.push_back(MenuItem::item("EQ Line on " + of.name, [this, track = of.track] {
      ++picks_;
      drawOn(track, {});
    }));
    items.back().info = "Shows this track alone, with the tool in hand.";
  } else {
    if (pick_.only() != of.track) items.push_back(MenuItem::item("Show only " + of.name, [this, track = of.track] { legend_->onPick(track, false); }));
    if (of.group && hasMembers(port_.sources(), of.track)) items.push_back(MenuItem::item("Show its tracks", [this, track = of.track] { legend_->onPick(track, true); }));
    if (!follow_->on()) items.push_back(MenuItem::item("Select the track", [this, track = of.track] { selectTrack(track); }));
  }
  (void)openContextMenu(*this, at, std::move(items));
}

// How loud it is there: to what is there already, or to what would be. Of a section that of each part by itself: what is loud in one may be
// what another one rests at.
CutLoudness VisualizerWindow::loudFor(const doc::PaintTarget& t, const std::optional<doc::PaintEq>& eq, const CutPlace& place, Cut how) const {
  if (!whenLoud(how)) return {};
  if (how == Cut::SongLoud) {
    const doc::PaintBand* b = lineThere(eq, place, true);
    return {loudAt(t, {dsp::bandHears(4), b != nullptr ? b->frequency.at(0.0) : place.hz, b != nullptr ? b->q.at(0.0) : qOfWidth(place.octaves), {}}, 0.0, 1e15)};
  }
  const std::vector<doc::PaintedStroke> strokes = eq && eq->active ? doc::paintedStrokes(*eq) : std::vector<doc::PaintedStroke>{};
  const LaneTime time = measuredAt(t.track);
  CutLoudness out;
  for (size_t i = 0; i < place.parts.size(); ++i) {
    const CutPart& part = place.parts[i];
    const doc::PaintedStroke* s = strokes.empty() ? nullptr : strokeThere(*eq, strokes, place, i, true);
    out.push_back(loudAt(t, {dsp::bandHears(4), s != nullptr ? s->parts[0].hz : part.hz, s != nullptr ? s->parts[0].q : qOfWidth(part.octaves), {}}, time.heard(part.from), time.heard(part.to)));
  }
  return out;
}

void VisualizerWindow::cut(doc::TrackId track, const CutPlace& place, Cut how, const std::string& said) {
  doc::PaintTarget t = cutTarget(track);
  const doc::ops::EditResult r = cutHere(*ctx_.doc(), ctx_.store().ids(), t, place, how, loudFor(t, doc::paintEq(*ctx_.doc(), t), place, how));
  if (!r.ok()) return ctx_.setStatus("Cut Here: " + r.error().message);
  if (r->empty()) return;
  {
    const ViewContext::NoTouch still(ctx_);
    if (const Status st = ctx_.store().dispatch(r->command); !st.ok()) return ctx_.setStatus("Cut Here: " + st.error().message);
  }
  if (!r->devices.empty() && r->devices.front().valid()) choose(t = {track, r->devices.front()});
  ctx_.setStatus(said);
  if (how == Cut::Section || how == Cut::SectionLoud) brush_->letStrokesOn(t);
  applyTool();
}

// ---- dynamic bands (VS.11) -------------------------------------------------------------------------------------------------

void VisualizerWindow::followBands() {
  const doc::PaintTarget t = target();
  bands_.follow(numberOf(t.track), open_ && looking_ ? ctx_.paintEq(t) : nullptr, timeOf(t.track));
  if (bands_.following() && bandTimer_ == 0) bandTimer_ = requestReadoutTimer();
}

void VisualizerWindow::onTimer(uint32_t id) {
  if (id != bandTimer_) return FloatingWindow::onTimer(id);
  bandTimer_ = 0;
  if (!bands_.following()) return;
  if (bands_.poll()) {
    lines_->moved(), turn().wake();
    if (!ctx_.playing()) print_->printsChanged();  // (their marks, up to where it stopped; while it plays the picture looks by itself)
  }
  bandTimer_ = requestReadoutTimer();
}

// (Measured in a print of its own, or in those of a group's members, which are before its Track Delay.)
LaneTime VisualizerWindow::measuredAt(doc::TrackId track) const { return track != target().track || on_.what == PaintedOn::What::One ? timeOf(track) : LaneTime{}; }

// How loud the sound is to a band there, where the EQ of `t` hears it (band_level.h): of what is drawn. A stroke that lands when
// something else is shown: of its own track's print. Nothing: there is none (the master's, a group's without one).
std::optional<Loudness> VisualizerWindow::loudAt(const doc::PaintTarget& t, const LevelBand& band, double from, double to) const {
  const bool shown = t.track == target().track;
  if (shown && on_.what != PaintedOn::What::One) return loudUnder(port_.prints(), levels_, band, from, to, ctx_.sampleRate());
  const doc::Track* track = doc::findTrackPtr(*ctx_.doc(), t.track);
  std::vector<LevelSource> own;
  if (!shown)
    for (const VisualizerSource& s : port_.sources())
      if (s.track == t.track) own.push_back({s.source, nullptr, nullptr});
  if (track == nullptr || (!shown && own.empty())) return std::nullopt;
  const std::shared_ptr<const doc::TrackEqs> there = ctx_.trackEqs(*pictured(), t.track);
  const doc::PaintEq* const eq = doc::paintEqIn(there->eqs, t);
  const doc::DeviceId before = eq != nullptr ? eq->id : doc::DeviceId{};
  // The print is behind the EQ and, VS.46, behind those that come after it.
  std::vector<RowGainPtr> behind;
  for (bool reached = false; const doc::PaintEq& e : there->eqs) {
    reached = reached || e.id == before;
    if (reached && e.active && (e.id == before || e.exact())) behind.push_back(std::make_shared<const EqShape>(e, ctx_.sampleRate()));
  }
  // (The prints are behind the fader: it is taken out as it was when they were made. One that cannot be told: as it is now.)
  double db = static_cast<double>(track->mixer.volumeDb);
  if (shown) {
    own = levels_;
    if (RowGainPtr eqs; own.size() == 1 && eqs_.behindEqs(t.track, eqs)) own[0].now = std::move(eqs), db = 0.0;
    for (LevelSource& s : own) s.over = {};  // (its groups come after it)
  }
  return loudUnder(port_.prints(), own, band, from, to, ctx_.sampleRate(), behind.empty() ? nullptr : gainHeard(gainProduct(std::move(behind)), timeOf(t.track)), db);
}

void VisualizerWindow::openSourceMenu(Vec2 at) {
  const doc::PaintBand* b = lines_->selectedBand();
  if (b == nullptr || !b->dynamic) return;
  std::vector<MenuItem> items = panel::cableSourceMenu(*ctx_.doc(), ctx_.deviceLibrary(), b->sidechain, std::string(doc::kMainPort),
                                                       [this, band = *b](std::optional<panel::PickedSource> s) -> std::function<void()> { return [this, band, s] { listenTo(band, s); }; });
  if (items.empty()) return;
  items.front().info = "The line acts when the sound that comes into the EQ is loud at its frequency.";
  (void)openContextMenu(*this, at, std::move(items));
}

// One undo step: the cable, and a Threshold that makes the line act on what it hears from then on (nothing printed of that: it stays).
// A track's print is taken behind its devices and its fader: for its sound before them (Pre FX) it is about right.
void VisualizerWindow::listenTo(const doc::PaintBand& b, const std::optional<panel::PickedSource>& source) {
  const doc::Snapshot p = ctx_.doc();
  const doc::ops::EditResult cable = doc::ops::setCableSource(*p, ctx_.store().ids(), ctx_.deviceLibrary(), b.sidechain, std::string(doc::kMainPort),
                                                              source ? std::optional(source->ends) : std::nullopt);
  if (!cable.ok()) return ctx_.setStatus("Sidechain: " + cable.error().message);
  if (cable->empty()) return;
  const LevelBand band{dsp::bandHears(b.type), b.frequency.at(0.0), b.q.at(0.0), {}};
  std::optional<Loudness> loud;
  if (!source || source->own) {
    loud = loudAt(target(), band, 0.0, 1e15);
  } else {
    for (const VisualizerSource& s : port_.sources())
      if (s.track == source->track) loud = loudUnder(port_.prints(), std::array{LevelSource{s.source, nullptr, nullptr}}, band, 0.0, 1e15, ctx_.sampleRate());
  }
  if (const Status st = ctx_.store().beginGesture("Sidechain"); !st.ok()) return ctx_.setStatus(st.error().message);
  Status st = ctx_.store().dispatch(cable->command);
  if (st.ok() && loud) {
    doc::ops::PaintBandEdit e;
    e.band = b.id;
    e.thresholdDb = thresholdFor(*loud, b.gain.at(0.0), doc::kBandRatio);
    if (const doc::ops::EditResult r = doc::ops::paintBands(*ctx_.doc(), ctx_.store().ids(), target(), std::array{e}, "Sidechain"); r.ok() && !r->empty()) st = ctx_.store().dispatch(r->command);
  }
  const Status end = st.ok() ? ctx_.store().commitGesture() : ctx_.store().cancelGesture();
  if (!st.ok()) ctx_.setStatus("Sidechain: " + st.error().message);
  else if (!end.ok()) ctx_.setStatus(end.error().message);
}

std::vector<MenuItem> VisualizerWindow::markLooks() {
  constexpr const char* kLooks[][2] = {
      {"Cloud", "As much colour as the EQ changes there: it fades to its edges as the band does."},
      {"Outline", "A tint and a line around each, where half of its dB are left."},
      {"Contours", "Lines of equal gain, as the height lines of a map: every dB up to 6, then every 3. In 3D they are the cloud: its peaks would tear the lines."},
      {"Off", "Only the sound itself, and the line or stroke you point at or have selected."}};
  const MarkLook now = marks_->on() ? look_ : MarkLook::Off;
  std::vector<MenuItem> items;
  for (size_t i = 0; i < std::size(kLooks); ++i) {
    const auto look = static_cast<MarkLook>(i);
    if (look == MarkLook::Off) items.push_back(MenuItem::sep());
    MenuItem m = MenuItem::item(kLooks[i][0], [this, look] { setMarks(look); });
    m.checked = look == now, m.info = kLooks[i][1];
    items.push_back(std::move(m));
  }
  const bool lines = markLines_ && marks_->on();
  items.push_back(MenuItem::sep());
  MenuItem m = MenuItem::item("Lines", [this, lines] { setMarkLines(!lines); });
  m.checked = lines, m.info = "A line along the middle of every EQ line and brush stroke too. Without them only the one you point at or have selected has its line.";
  items.push_back(std::move(m));
  return items;
}

void VisualizerWindow::openMarksMenu(Vec2 at) { (void)openContextMenu(*this, at, markLooks()); }

void VisualizerWindow::openViewMenu(Vec2 at) {
  std::vector<MenuItem> items;
  const auto put = [&](const Toggle& t, std::function<void()> press) {
    InfoText of = t.info();  // (it has the button's whole name)
    MenuItem m = MenuItem::item(std::move(of.title), std::move(press));
    m.checked = t.on(), m.enabled = t.enabled(), m.info = std::move(of.body);
    items.push_back(std::move(m));
  };
  for (const Sound sound : {Sound::Marks, Sound::Summed, Sound::After}) put(soundToggle(sound), [this, sound] { setSound(sound, !soundToggle(sound).on()); });
  items.push_back(MenuItem::sep());
  items.push_back(MenuItem::sub("EQ Marks", markLooks()));
  put(*plane_, [this] {
    plane_->setOn(!plane_->on());
    plane_->onToggle(plane_->on());
  });
  (void)openContextMenu(*this, at, std::move(items));
}

void VisualizerWindow::setMarks(MarkLook look) {
  if (look != MarkLook::Off) look_ = look;
  marks_->setOn(look != MarkLook::Off);
  applyTool();
  remember();
}

void VisualizerWindow::setMarkLines(bool on) {
  markLines_ = on;
  if (on) marks_->setOn(true);  // (they are part of the marks)
  applyTool();
  remember();
}

void VisualizerWindow::picked() { master_ = false, wanted_ = {}; }

void VisualizerWindow::drawOn(doc::TrackId track, doc::DeviceId eq) {
  if (!shown(View::Spectrogram)) setShown(View::Spectrogram, true);
  if (eq.valid()) choose({track, eq});
  if (follow_->on()) select(ctx_.doc()->master && ctx_.doc()->master->id == track ? doc::TrackId{} : track);
  wanted_ = track;
  settle();
}

void VisualizerWindow::settle() {
  if (!wanted_.valid()) return;
  const bool master = ctx_.doc()->master && ctx_.doc()->master->id == wanted_;
  if (follow_->on() && kept_ == nullptr) {  // (it is selected: refresh() shows it)
    const std::span<const VisualizerSource> all = port_.sources();
    if (!master && std::none_of(all.begin(), all.end(), [&](const VisualizerSource& s) { return s.track == wanted_; })) return;
    whole_ = master || hasMembers(all, wanted_);
  } else if (!pick_.reveal(port_.sources(), soloed(), master ? doc::TrackId{} : wanted_)) return;
  master_ = master, addedOnly_ = false, wanted_ = {}, hovered_ = {};
  refresh();
  tools_->setMode(PlotMode::EqLine);
  if (turn().mode() == TurnMode::Flat && tools_->mode() != PlotMode::EqLine) ctx_.setStatus("EQ Line: " + doc::paintRefusal(*ctx_.doc(), target()));  // (frozen: it was asked for, so it is said)
}

// Whether the port's list is still the one shown_ is of. If not, `changed` (refresh()) is on its way.
bool VisualizerWindow::listed() const {
  const std::span<const VisualizerSource> all = port_.sources();
  for (size_t i = 0; i < shown_.size(); ++i)
    if (shown_[i] >= all.size() || all[shown_[i]].track != shownTracks_[i]) return false;
  return true;
}

void VisualizerWindow::remember() {
  ViewPrefs p = ctx_.viewPrefs();
  const Geometry& g = geometry();
  p.visualizerX = g.x, p.visualizerY = g.y, p.visualizerW = g.w, p.visualizerH = g.h;
  p.visualizerSplit = split_->position();
  p.visualizerStereo = stereoToggle_->on();
  p.visualizerSpectrogram = printToggle_->on();
  p.visualizerTurn = turn().mode();
  p.visualizerSummed = soundToggle(Sound::Summed).on(), p.visualizerAfter = soundToggle(Sound::After).on(), p.visualizerCancelled = soundToggle(Sound::Marks).on();
  p.visualizerMarks = marks_->on() ? look_ : MarkLook::Off, p.visualizerMarkLook = look_, p.visualizerMarkLines = markLines_;
  p.visualizerPlane = plane_->on(), p.visualizerAhead = print_->ahead(), p.visualizerRuns = print_->runs(), p.visualizerTilt = turn().slope(), p.visualizerFollow = follow_->on(), p.visualizerMixer = mixer_->on(), p.visualizerMixerH = static_cast<uint8_t>(std::lround(bar_->high()));
  p.visualizerResponse = stereo_->response();
  p.visualizerFindRegion = tools_->finding().region, p.visualizerFindSize = static_cast<uint8_t>(tools_->finding().size);
  if (tools_->mode() != PlotMode::EqBrush)  // (the brush has its own in the strip)
    p.visualizerLineDb = static_cast<float>(tools_->settings().strength), p.visualizerLineWidth = static_cast<float>(tools_->settings().width);
  if (brush_ != nullptr) p.visualizerBrushDb = static_cast<float>(brush_->perPass());
  ctx_.setViewPrefs(p);
}

bool VisualizerWindow::openResponse() {
  OverlayLayer* layer = OverlayLayer::of(*this);
  if (layer == nullptr || layer->find("response-card") != nullptr) return false;
  const UiScale s = tree()->uiScale();
  const int32_t w = s.px(ResponseCard::kW), gap = s.px(4.0f);
  const IRect &room = layer->rect(), &win = rect(), &image = stereo_->rect();
  IRect at{win.right() + gap, image.y, 0, 0};
  if (at.x + w > room.right()) at.x = win.x - gap - w;
  if (at.x < room.x) at.x = image.right() - gap - w, at.y += gap;
  auto card = std::make_unique<ResponseCard>(stereo_->response());
  card->onChange = [this](const VisualizerResponse& r) {
    stereo_->setResponse(r);
    remember();
  };
  (void)layer->open(std::move(card), ResponseCard::options(at));  // (the window's end is its end: it was opened after it)
  return true;
}

bool VisualizerWindow::closeResponse() {
  OverlayLayer* layer = OverlayLayer::of(*this);
  Widget* card = layer != nullptr ? layer->find("response-card") : nullptr;
  if (card == nullptr) return false;
  layer->close(*card);
  return true;
}

std::vector<doc::TrackId> VisualizerWindow::soloed() const {
  const CardSolo& card = readout_->solo();
  return ctx_.viewPrefs().visualizerSoloShows && !unsoloed_ ? card.now() : card.before();
}

// Whether drawing would reach further now than on `was`: the hand is still where the line was, and a click there would cut the whole mix.
// Going further in does not, nor does one track instead of another one (to solo or to click along).
bool VisualizerWindow::reachesFurther(doc::TrackId was) const {
  const doc::TrackId now = target().track;
  if (now == was) return false;
  const std::span<const VisualizerSource> all = port_.sources();
  const auto inside = [&](doc::TrackId t, doc::TrackId of) {
    for (size_t up = 0; t.valid() && of.valid() && up <= all.size(); ++up) {
      const auto it = std::find_if(all.begin(), all.end(), [&](const VisualizerSource& s) { return s.track == t; });
      if (it == all.end()) return false;
      if (t = it->parent; t == of) return true;
    }
    return false;
  };
  if (on_.what == PaintedOn::What::One) return inside(was, now);
  return on_.what == PaintedOn::What::Master || (!inside(now, was) && !(was.valid() && ctx_.doc()->master && ctx_.doc()->master->id == was));
}

void VisualizerWindow::refresh() {
  const doc::TrackId was = target().track;
  // Whatever it was that did it: a name, the way back, the card, a solo let go, a track deleted. (put_: turned, it would come back with Flat.)
  const auto putAway = [&] {
    if (!keepTool_ && reachesFurther(was)) put_ = PlotMode::Find, tools_->setMode(PlotMode::Find);
  };
  const std::span<const VisualizerSource> all = port_.sources();
  pick_.prune(all);
  solo_ = soloed();
  takeSelection();
  silenced_ = silenced();
  stereo_->setSilenced(silenced_);
  bool cut = false;
  shown_ = shownSources(all, solo_, pick_, &cut);
  // (What was shown alone is in none of them any more: it went into a group, a return sounds no more. All is shown, for all below.)
  if (pick_.only().valid() && std::none_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return all[i].track == pick_.only(); })) {
    pick_.toggleOnly(pick_.only());
    shown_ = shownSources(all, solo_, pick_, &cut);
  }
  if (lines_->holding() || brush_->holding()) {
    // Something else is drawn on under a line or a stroke that is held: its gesture ends before anything here is made of the new state.
    // That is an edit itself, and what was done elsewhere since the press goes with it (a solo): what is shown is read again.
    std::vector<uint32_t> drawn = shown_;
    if (pick_.only().valid()) std::erase_if(drawn, [&](uint32_t i) { return all[i].track != pick_.only(); });
    const PaintedOn now = paintedOn(all, drawn, master_ && !pick_.only().valid());
    const doc::TrackId track = now.what == PaintedOn::What::Master ? (ctx_.doc()->master ? ctx_.doc()->master->id : doc::TrackId{}) : now.track;
    if (track != (lines_->holding() ? lines_->target() : brush_->target()).track) {
      takeBack();
      refresh();
      putAway();
      return;
    }
  }
  readChain();
  shownTracks_.clear();
  for (const uint32_t i : shown_) shownTracks_.push_back(all[i].track);
  // (Everybody who has a name in the bar gets a colour with the others: they are side by side.)
  const std::vector<uint32_t> named = inBar();
  const std::vector<Oklch> colours = colourAll(named);
  std::vector<Legend::Item> items;
  for (size_t i = 0; i < named.size(); ++i) {
    const VisualizerSource& s = all[named[i]];
    const bool out = std::find(shown_.begin(), shown_.end(), named[i]) == shown_.end();
    items.push_back({s.track, s.name, colours[i], s.group && hasMembers(all, s.track), s.sounds && (out || goesIn(s)), out});
  }
  std::optional<Legend::Item> group;  // that they are all in
  if (const doc::TrackId in = named.empty() ? doc::TrackId{} : all[named[0]].parent; in.valid() && std::all_of(named.begin(), named.end(), [&](uint32_t i) { return all[i].parent == in; }))
    if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), in)) group = Legend::Item{in, t->name, oklchOf(t->colour.rgb)};
  if (after_) items.push_back({kAddedTrack, kAddedName, kAddedColour});
  std::string back;
  for (const VisualizerSource& s : all)
    if (s.track == pick_.splitGroup() && pick_.splitGroup().valid()) back = s.name;
  // The highlight's numbers are about everything shown, also while one is looked at alone.
  std::vector<HighlightReadout::Source> measured;
  for (size_t i = 0; i < shown_.size(); ++i)
    if (goesIn(all[shown_[i]]))
      measured.push_back({all[shown_[i]].source, all[shown_[i]].revision, all[shown_[i]].track, all[shown_[i]].name, shownColours_[i], all[shown_[i]].still,
                          std::find(silenced_.begin(), silenced_.end(), all[shown_[i]].source) != silenced_.end()});
  if (after_) measured.push_back({chain_.added, chain_.afterRevision, kAddedTrack, kAddedName, kAddedColour, chain_.afterStill});
  std::string of = !back.empty() ? "in " + back : !pick_.several().empty() ? "selected only" : std::string();
  if (follow_->on() && (pick_.narrows() || pick_.everything())) back = solo_.empty() ? "All" : "Soloed";  // (what the master shows)
  else if (back.empty()) back = pick_.everything() ? "Soloed" : !pick_.several().empty() ? "All" : "";  // (the way back to them)
  if (!solo_.empty() && !pick_.everything() && (of.empty() || shown_ != shownSources(all, {}, pick_))) {
    of = "soloed only";
    for (const VisualizerSource& s : all)
      if (solo_.size() == 1 && s.track == solo_.front() && s.group && hasMembers(all, s.track)) of = "in " + s.name;
  }
  const doc::TrackId alone = addedOnly_ ? kAddedTrack : pick_.only();
  if (kept_ != nullptr) tellCard();
  else readout_->setSources(std::move(measured), alone, std::move(of), cut);
  bar_->set(std::move(items), group, alone);
  back_->set({}, std::move(back), {});
  tellAdded();
  applySources();
  putAway();
  invalidateArrange();
}

LaneTime VisualizerWindow::timeOf(doc::TrackId track, doc::TrackId through) const {
  double late = 0.0;
  for (const VisualizerSource& s : port_.sources())
    if (s.track == track || (through.valid() && s.track == through)) late += s.late;
  return LaneTime(ctx_.doc()->timeline, late);
}

LaneTime VisualizerWindow::drawnTime() const { return on_.what == PaintedOn::What::One ? timeOf(on_.track) : after_ && summing_ ? timeOf(container_) : LaneTime{}; }

doc::TrackId VisualizerWindow::chainOf(const PaintedOn& on) const {
  return on.what == PaintedOn::What::Master && ctx_.doc()->master ? ctx_.doc()->master->id : on.what == PaintedOn::What::Group ? on.track : doc::TrackId{};
}

PrintPicture::Chain VisualizerWindow::through(const VisualizerChain& c, const SourceEqs& eqs, LaneTime late, PrintPicture::Source& added) {
  PrintPicture::Chain chain;
  chain.gain = c.gain, chain.added = c.added, chain.after = c.after, chain.revision = c.afterRevision;
  if (c.paint != nullptr) chain.now = eqs.of(), chain.then = eqs.then();
  chain.still = c.afterStill;
  chain.late = std::move(late);
  added = {c.added, c.afterRevision, kAddedColour, false, chain.now, chain.then, c.afterStill};
  return chain;
}

doc::Snapshot VisualizerWindow::pictured() const {
  const doc::Snapshot under = brush_ != nullptr ? brush_->under() : nullptr;
  return under != nullptr ? under : ctx_.doc();
}

void VisualizerWindow::applySources() {
  const std::span<const VisualizerSource> all = port_.sources();
  // Pointed at a name right after an edit: the list may be a newer one already, `changed` (refresh()) is on its way.
  if (!listed()) return;  // (else the tool in hand would get another track's EQ)
  const doc::TrackId only = pick_.only();
  // Of everything shown, also while one is looked at alone: the highlight's numbers are about them all.
  std::vector<PrintPicture::Source> whole(shown_.size());
  for (size_t i = 0; i < shown_.size(); ++i) whole[i].number = all[shown_[i]].source;
  const PaintedOn on = paintedOn(all, shown_, master_);
  const doc::Snapshot of = pictured();
  eqs_.apply(of, [&](doc::TrackId t) { return ctx_.trackEqs(*of, t); }, ctx_.sampleRate(), ctx_.automationOverrides(), all, shown_, after_ ? container_ : chainOf(on), whole);
  eqs_.applyThen(after_ ? chain_.paint : nullptr);
  // VS.12: after the chain, what its EQs did is in what was measured of it, and only their edits since come on top.
  PrintPicture::Chain chain;
  PrintPicture::Source added;
  if (after_) chain = through(chain_, eqs_, summing_ ? timeOf(container_) : LaneTime{}, added);
  chain.sides = eqs_.panned();
  if (kept_ != nullptr) weighCard();
  else {
    std::vector<PrintPicture::Source> measured;
    for (size_t i = 0; i < shown_.size(); ++i)
      if (goesIn(all[shown_[i]])) measured.push_back(whole[i]);
    if (after_) measured.push_back(added);
    readout_->setGains(measured, after_ ? eqs_.outside() : eqs_.together(), chain);
  }
  if (summing_) {
    chain.sum = after_ ? chain_.after : chain_.before;
    if (!after_) chain.revision = chain_.beforeRevision, chain.still = chain_.beforeStill;
    if (soundToggle(Sound::Marks).on()) chain.in = chain_.before, chain.inRevision = chain_.beforeRevision, chain.inStill = chain_.beforeStill;
  }
  bool lit = after_ && hovered_ == kAddedTrack;
  for (const uint32_t i : shown_) lit = lit || (hovered_.valid() && all[i].track == hovered_);
  drawn_.clear();
  std::vector<PrintPicture::Source> out;
  for (size_t i = 0; i < shown_.size() && !addedOnly_; ++i) {
    const VisualizerSource& s = all[shown_[i]];
    if (only.valid() && s.track != only) continue;
    if (!only.valid() && !goesIn(s)) continue;
    drawn_.push_back(shown_[i]);
    out.push_back({s.source, s.revision, shownColours_[i], lit && !only.valid() && s.track != hovered_, whole[i].now, whole[i].then, s.still, whole[i].over});
  }
  on_ = only.valid() ? paintedOn(all, drawn_) : on;
  if (addedOnly_) on_ = {PaintedOn::What::Nothing, {}, "What the effects add has no EQ of its own. Show a track, the tracks of a group, or all of them: click a name."};
  RowGainPtr eqs = only.valid() || after_ ? nullptr : eqs_.of();  // of what they go into
  levels_.clear();
  for (const PrintPicture::Source& s : out) levels_.push_back({s.number, s.now, s.then, s.over});
  applyTool();
  // VS.13: whose marks are to be seen: of what is drawn, and of what that goes into where the picture is of it.
  std::vector<EqMarks::Layer> marked;
  const doc::TrackId behind = after_ && summing_ ? container_ : doc::TrackId{};  // (that sum lies where it is heard, after the Track Delay of the group)
  for (size_t i = 0; i < out.size(); ++i)
    if (!out[i].dimmed) marked.push_back({eqs_.marked(all[drawn_[i]].track), out[i].number, timeOf(all[drawn_[i]].track, behind)});
  const doc::TrackId through = after_ ? container_ : only.valid() ? doc::TrackId{} : chainOf(on);
  if (through.valid()) marked.push_back({eqs_.marked(through), numberOf(through), behind.valid() ? timeOf(behind) : LaneTime{}});
  if (PlotTool* t = print_->tool(); t != nullptr)
    if (RowGainPtr p = t->preview()) {
      const bool one = on_.what == PaintedOn::What::One;
      RowGainPtr& to = one ? out[0].now : after_ ? chain.now : eqs;
      // (after a chain it is with the others' lanes: PrintPicture::Chain::late moves them all)
      to = gainProduct({to, one ? gainHeard(p, timeOf(on_.track)) : p});
      if (EqMarks::Layer* own = marked.empty() ? nullptr : one ? &marked.front() : through.valid() ? &marked.back() : nullptr; own != nullptr) own->gain = gainProduct({own->gain, std::move(p)});  // (in the lanes' ticks: Layer::time)
    }
  // VS.25: the plane is of the EQ in the front edge alone.
  EqMarks::Layer its = marked.empty() ? EqMarks::Layer{} : on_.what == PaintedOn::What::One ? marked.front() : through.valid() ? marked.back() : EqMarks::Layer{};
  const doc::PaintEq* eq = its.gain == nullptr ? nullptr : of != ctx_.doc() && brush_->target() == target() ? brush_->eq() : ctx_.paintEq(target());
  its.gain = plane::gainOf(its.gain, eq != nullptr ? eq->id : doc::DeviceId{});
  turn().setPlane(std::move(its));
  print_->setMarked(std::move(marked));
  // VS.34: over them the mixers of the groups they are in.
  RowGainPtr together = eqs == nullptr ? eqs_.outside() : eqs == eqs_.of() ? eqs_.together() : gainProduct({eqs, eqs_.outside()});
  // The stereo image: each by itself, through what the spectrogram draws it through; what the chain adds is in none of them. While it plays it shows what is
  // heard now, which has no EQs to be made up for, but those mixers: they go with each source.
  const auto dimmed = [&](std::vector<PrintPicture::Source> v) {
    for (PrintPicture::Source& s : v) s.over = s.over * eqs_.overAll();
    return v;
  };
  PrintPicture::Chain beside = chain;
  beside.sides = {};
  if (addedOnly_) {
    std::vector<PrintPicture::Source> faded;
    for (size_t i = 0; i < shown_.size(); ++i) faded.push_back({all[shown_[i]].source, all[shown_[i]].revision, shownColours_[i], true, whole[i].now, whole[i].then, all[shown_[i]].still, whole[i].over});
    stereo_->setSources(dimmed(std::move(faded)), nullptr, beside);
  } else stereo_->setSources(dimmed(out), std::move(eqs), beside);
  if (after_ && !only.valid()) added.now = chain.now, added.dimmed = lit && !addedOnly_ && hovered_ != kAddedTrack, out.push_back(added);
  print_->setSources(out, std::move(together), std::move(chain));
}

bool VisualizerWindow::onKey(const KeyEvent& e) {
  // A press on one of the buttons gives the window the keys: they are the picture's (Delete takes the selected line away). Not
  // setKeepsFocus on the buttons: with the focus in the arrangement Delete would take a clip away there.
  if (barEdge_->onKey(e)) return true;
  if (focused() && print_->visible() && print_->onKey(e)) return true;
  if (e.down && e.key == key::kEscape && (e.mods & mod::kChordMask) == mod::kNone) {
    // What is selected and a tool in hand first, one after the other. (A drag ended before, in the picture.) What is shown stays.
    if (lines_->selected().valid() && (tools_->mode() != PlotMode::Find || turn().mode() == TurnMode::Flat)) return lines_->select({}), true;
    if (tools_->mode() != PlotMode::Find) return tools_->setMode(PlotMode::Find), true;
    if (closeResponse() || readout_->clear()) return true;
    if (addedShown_ && addedOnly_) return hearAdded(false), true;  // VS.52: the picture is of what is heard: both end
    ++picks_;
    if (std::exchange(addedOnly_, false)) {
      refresh();
      return true;
    }
    if (follow_->on()) {
      if (whole_ || pick_.narrows()) return select(whole_ && master_ ? doc::TrackId{} : above()), true;
    } else if (pick_.back()) {
      picked();
      refresh();
      return true;
    }
  }
  return FloatingWindow::onKey(e);
}

InfoText VisualizerWindow::info() const {
  return {"Visualizer", "Shows the sound of every track at once, each in its own colour, so you can see where they get in each other's way. "
                        "Draw on it to change the EQ of the track, the group or the whole mix that is shown. It listens only while it is open."};
}

// The buttons are in three groups. What is seen: [Stereo Image] [Spectrogram], in the top row, left of them [Mixer], and at its left [Follow] and
// the way back. From where, and with what in it: [EQ Marks] [EQ Plane] [Flat] [3D] [Front], at the right of the tools. Which sound it is:
// [Cancelled] [Summed] [After Master], left of the first group. In a window too narrow for that (kViewBelow) which sound it is and what of the EQ
// is seen are the menu of one button, [View], left of [Flat]; and where that does not fit beside the tools either it has a line of its own.
// All of this goes by the width alone, and the tools' own controls are under the tools: no button moves when one is pressed.
void VisualizerWindow::fitViews(LayoutPass& pass, int32_t left) {
  const int32_t low = pass.px(StereoPane::kMinH), least = printToggle_->on() ? pass.px(PrintPane::kMinH) : low;
  const bool image = stereoToggle_->on() && (!printToggle_->on() || left >= low + pass.px(4.0f) + least);  // (4: the splitter's handle)
  if (image != stereo_->visible()) {
    stereo_->setVisible(image);
    readout_->viewsChanged();
  }
  stereoToggle_->setInfo("Stereo Image", image || !stereoToggle_->on() ? std::string(kStereoInfo) : std::string(kStereoInfo) + " " + kNoRoom);
  const float high = std::max(kMinH, static_cast<float>(rect().h - left + least) / pass.scale());
  if (high == minHeight()) return;
  setMinHeight(high);
  if (parent() != nullptr) parent()->invalidateArrange();  // (the layer gives it that)
}

void VisualizerWindow::paint(PaintContext& ctx) {
  FloatingWindow::paint(ctx);
  paintChoices(ctx, std::array<const Toggle*, 2>{stereoToggle_, printToggle_});
  paintChoices(ctx, std::array<const Toggle*, 3>{turns_[0], turns_[1], turns_[2]});
}

void VisualizerWindow::arrangeBody(LayoutPass& pass, const IRect& b) {
  constexpr float kButtonGap = 3.0f, kGroupGap = 9.0f, kFollowW = 98.0f, kFollowShortW = 62.0f;
  const int32_t m = pass.px(8.0f), top = pass.px(2.0f), gap = pass.px(4.0f), row = pass.px(Legend::kRowH), high = pass.px(18.0f);
  if (sign_->visible()) {  // VS.52: in the title bar, behind the title
    const int32_t x = rect().x + pass.px(88.0f), end = closeButton().rect().x - pass.px(8.0f);
    pass.place(*sign_, {x, rect().y + (pass.px(kTitleH) - high) / 2, std::clamp(end - x, 0, std::max(0, sign_->width())), high});
  }
  struct Button {
    Control* toggle;
    float width, after = kButtonGap;
  };
  const Button seen[] = {{stereoToggle_, 88.0f, 0.0f}, {printToggle_, 88.0f}};
  const Button mix{mixer_, 44.0f};
  const Button sounds[] = {{&soundToggle(Sound::Marks), 66.0f}, {&soundToggle(Sound::Summed), 58.0f}, {&soundToggle(Sound::After), 92.0f}};
  const Button wide[] = {{marks_, 60.0f, 1.0f}, {marksMenu_, 17.0f, 3.0f}, {plane_, 54.0f, 7.0f}, {turns_[0], 40.0f, 0.0f}, {turns_[1], 32.0f, 0.0f}, {turns_[2], 46.0f}};
  const Button narrow[] = {{view_, 48.0f, 7.0f}, {turns_[0], 40.0f, 0.0f}, {turns_[1], 32.0f, 0.0f}, {turns_[2], 46.0f}};
  const auto widthOf = [](std::span<const Button> group) {
    float w = 0.0f;
    for (const Button& x : group) w += x.width + (&x != &group.back() ? x.after : 0.0f);
    return w;
  };
  // Ends at `right`; returns where it begins. `y`: of its row.
  const auto put = [&](std::span<const Button> group, int32_t right, int32_t y) {
    const float w = widthOf(group);
    const int32_t begin = right - pass.px(w);
    float x = 0.0f;  // (added up in logical px, rounded once)
    for (const Button& g : group) {
      const int32_t a = begin + pass.px(x);
      pass.place(*g.toggle, {a, y + (row - high) / 2, begin + pass.px(x + g.width) - a, high});
      x += g.width + g.after;
    }
    return begin;
  };
  const int32_t right = b.right() - m, whole = std::max(0, b.w - 2 * m), line = b.y + top;
  // The switches are in a menu where they do not all fit: not beside the sounds and the views, or not beside the tools and the EQ. (What the tool in
  // hand has to set has its own row there: no button moves with it.)
  const bool shows = tools_->visible(), menu = b.w < pass.px(kViewBelow) || whole < pass.px(ToolStrip::least() + widthOf(wide) + kGroupGap);
  const std::span<const Button> from = menu ? std::span<const Button>(narrow) : std::span<const Button>(wide);
  const auto away = [&](Control& c) { pass.place(c, {b.x, b.y, 0, 0}); };
  if (menu) {
    for (const Button& x : sounds) away(*x.toggle);
    for (Control* c : {static_cast<Control*>(marks_), static_cast<Control*>(marksMenu_), static_cast<Control*>(plane_)}) away(*c);
  } else away(*view_);
  const float kept = widthOf(from) + kGroupGap;  // of the tools' row
  const bool under = shows && whole < pass.px(ToolStrip::least() + kept);
  const int32_t rows = under ? 2 : 1;
  int32_t free = put(seen, right, line);  // where the room at the left of the top row ends
  if (shows && !menu) free = put(sounds, free - pass.px(kGroupGap), line);
  if (under) (void)put(from, right, line + row);
  mixer_->setVisible(bar_->hasMixer());
  if (mixer_->visible()) free = put(std::span(&mix, 1), free - pass.px(kGroupGap), line);
  follow_->setText(menu ? kFollowShort : kFollowText);
  const int32_t beside = b.x + m + pass.px(menu ? kFollowShortW : kFollowW), h = rows * row;
  pass.place(*follow_, {b.x + m, line + (row - high) / 2, beside - b.x - m, high});
  pass.place(*back_, {beside + pass.px(kButtonGap), line, std::max(0, free - beside - 2 * pass.px(kButtonGap)), row});
  const int32_t toolY = line + h + gap / 2;
  tools_->keepFree(under ? 0.0f : kept);
  const int32_t strip = shows ? std::max(tools_->heightFor(whole, pass.scale()), kept_ != nullptr ? kept_->toolsH : 0) : 0;
  pass.place(*tools_, {b.x + m, toolY, whole, strip});
  if (shows && !under) (void)put(from, right, toolY);
  const int32_t y = line + h + gap + strip;
  const int32_t room = b.bottom() - 1 - y - gap - pass.px(3.0f);  // of the pictures and the bar
  const float pictures = stereoToggle_->on() && printToggle_->on() ? 270.0f : 190.0f;
  const int32_t across = b.right() - pass.px(kGrip) - b.x - m;  // (the window's corner, to size it by, is beside the last control, not over it)
  const int32_t bar = std::max(bar_->heightFor(across, room, pass.px(pictures), pass.scale()), kept_ != nullptr ? kept_->barH : 0), left = room - bar;
  fitViews(pass, left);
  pass.place(*split_, {b.x + 1, y, std::max(0, b.w - 2), std::max(0, left)});
  pass.place(*bar_, {b.x + m, y + std::max(0, left) + gap, across, bar});
  if (barEdge_->visible() != bar_->sizes()) barEdge_->setVisible(bar_->sizes());
  const int32_t grab = pass.px(BarEdge::kH);
  pass.place(*barEdge_, {b.x + m, y + std::max(0, left) + (gap - grab) / 2, across, grab});
  pass.place(*readout_, split_->rect());
  updateLooking();
}

VisualizerWindow* findVisualizer(const Widget& from) noexcept {
  const OverlayLayer* layer = OverlayLayer::of(from);
  return layer != nullptr ? dynamic_cast<VisualizerWindow*>(layer->find("visualizer")) : nullptr;
}

}  // namespace visualizer

bool visualizerOpen(const Widget& from) noexcept { return visualizer::findVisualizer(from) != nullptr; }

namespace {
// A new one over `from`'s tree, at the place it was last; null: there is no port.
visualizer::VisualizerWindow* open(Widget& from, ViewContext& ctx) {
  OverlayLayer* layer = OverlayLayer::of(from);
  UiTree* tree = from.tree();
  VisualizerPort* port = ctx.visualizerPort();
  if (layer == nullptr || tree == nullptr || port == nullptr) return nullptr;
  auto w = std::make_unique<visualizer::VisualizerWindow>(ctx, *port);
  visualizer::VisualizerWindow* raw = w.get();
  const ViewPrefs& p = ctx.viewPrefs();
  FloatingWindow::Geometry g{p.visualizerX, p.visualizerY, p.visualizerW, p.visualizerH};
  if (g.w <= 0.0f || g.h <= 0.0f) {  // the first time: low over the app, wide, the tracks at the top in view
    const float W = static_cast<float>(layer->rect().w) / tree->scale(), H = static_cast<float>(layer->rect().h) / tree->scale();
    g.w = std::clamp(0.72f * W, visualizer::VisualizerWindow::kMinW, 1400.0f);
    g.h = std::clamp(0.62f * H, visualizer::VisualizerWindow::kMinH, 760.0f);
    g.x = std::max(0.0f, std::floor(0.5f * (W - g.w)));
    g.y = std::max(0.0f, std::floor(H - g.h - 34.0f));
  }
  raw->setGeometry(g);
  raw->onGeometry = [&ctx](FloatingWindow& fw) {
    ViewPrefs q = ctx.viewPrefs();
    const FloatingWindow::Geometry& now = fw.geometry();
    q.visualizerX = now.x, q.visualizerY = now.y, q.visualizerW = now.w, q.visualizerH = now.h;
    ctx.setViewPrefs(q);
  };
  OverlayOptions o = FloatingWindow::floatingOptions(g, tree->scale());
  o.onClosed = [raw] {  // (the layer keeps it until the next frame)
    raw->closed();
    raw->readout().endSolo();
  };
  layer->open(std::move(w), std::move(o));
  raw->watch();
  raw->refresh();
  return raw;
}
}  // namespace

void toggleVisualizer(Widget& from, ViewContext& ctx) {
  if (visualizer::VisualizerWindow* there = visualizer::findVisualizer(from)) OverlayLayer::of(from)->close(*there);
  else (void)open(from, ctx);
}

void openVisualizer(Widget& from, ViewContext& ctx, doc::TrackId track, doc::DeviceId eq) {
  visualizer::VisualizerWindow* w = visualizer::findVisualizer(from);
  if (w != nullptr) OverlayLayer::of(from)->raise(*w);
  else w = open(from, ctx);
  if (w != nullptr) w->drawOn(track, eq);
}

void installVisualizer(Shell& shell) {
  ViewContext& ctx = shell.context();
  ctx.setViewAction("view.toggleVisualizer", [&shell, &ctx] { toggleVisualizer(shell.overlay(), ctx); },
                    [&ctx] { return ctx.visualizerPort() != nullptr; });
}

}  // namespace pq::views
