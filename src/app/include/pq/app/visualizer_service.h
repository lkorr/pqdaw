#pragma once

// VS.1 (docs/plans/VS.md): the Visualizer's sources over the playing project: views::VisualizerPort on the engine's
// source taps (pq/engine/source_taps.h), one dsp::SourceAnalyzer per track and ONE worker thread for all of them, which
// prints what it hears onto the song's time (dsp::PrintStore).
//
//   open, closed   look(true) makes a ring per track and hands them to the program (no compile); look(false) takes them
//                  back and drops rings and analysers. The prints stay until their tracks are gone.
//   the worker     turns 60 times a second while audio comes in. When none has come for a moment (the engine sleeps) it
//                  prints the tail that is still in the analysis windows and then waits without a timeout; the UI's next
//                  playhead read that finds the taps moving wakes it (the rings hold over half a second). While the song
//                  stands still and live inputs keep the engine awake, they are not analysed.
//   where          a column's song position is that of its stream frames minus the bus's latency (PrintClock), so tracks
//                  behind latent devices line up with the others and a Track Delay shows where it is heard.
//   what state     every column is printed as what the audio thread played THEN, not as what the document says now. An
//                  edit raises the revision its track shows at once (its old print is outdated), but columns carry the new
//                  one only from the frame on at which the edit is known to have landed (ProjectLink::editsLanded, plus
//                  kSettleSeconds for fades and smoothers): a column of the old sound can be marked outdated once too
//                  often, never the other way round.
//   what waits     (VS.54) for a compile only what it is for: the tracks the worker names for the edits since the last one that worked
//                  (Row::change). While one fails, those stay as they were printed last, outdated; all others go on. A plugin
//                  that is being made (PluginPool "deferred": one after the other, for half a minute after a song was opened,
//                  a compile after each) holds back what it is heard in, from the start: without it that is silent or lacks an effect.
//                  When it is there (or did not load: then the song sounds like that) those are outdated, and printed as soon as what
//                  plays has it. One that is switched off, or on a track that is, is not waited for.
//   closed while   the song plays: what is in the windows then is not printed; the older print of that place stays.
//   solo           while a solo is on, only tracks are printed whose `out` is what it would be without it
//                  (tracksChangedBySolo). The others' prints stay as they are, and are not outdated: solo is not an edit.
//                  From the edit that silences a track until it is heard again, a window's reach on both sides, nothing
//                  of it is printed.
//   its EQs        (VS.4) an edit of an EQ alone whose doing is known exactly does not outdate a track's print:
//                  VisualizerSource::paint says what its EQs were at each revision, and the window makes the print of then the
//                  sound of now. So such an edit must never be printed as the state before it. From the edit until it is known
//                  to have landed (about 0.4 beat; all through a drag) what is heard is printed as LOOSE: at revision 1, which
//                  is always outdated and under which no EQ is known, and only where nothing up to date is printed. So a loop
//                  that is tuned while it plays fills up all the same, and the next pass without an edit prints it properly.
//   sums           (VS.12) what a group's or the master's members put into its chain is summed here, sample by sample, each member as late
//                  as the engine makes it (latency_plan.h), and analysed as one more source: nothing in the engine is there for it.
//                  The master's always, while somebody looks, a group's while its tracks are what is shown (chain(), shows()):
//                  whoever presses Summed after playing the song has it. What
//                  leaves the chain is the group's own source, or the master's `out` (its chain and fader in it: what the
//                  device gets), which is tapped only while After is on. As long as it is, both are cut into the same windows, the
//                  chain's latency apart, and dsp::ChainFit tells what the chain did to everything alike from what it added.
//                    solo      a sum that misses something a solo silences is not printed: the print of the whole song stays.
//                    edits     any edit of a member outdates the sum; one of the chain itself only what comes after it. An exact EQ's
//                              cannot be told in advance there (the phases), but it outdates only where it does something else, and
//                              an undo makes the older print right again: the revisions stay as they were printed, and what each of
//                              them was made of is remembered (Past). The same goes for groups, returns and the master, which hear
//                              such a track through their effects: there everything from its first difference on.
//   added alone    (VS.52) hearAdded(): the engine plays what a chain adds, from the same rings (pq/engine/added_solo.h). Who goes into
//                  the chain and how late is found out here as for the sums, anew when the edits it waits for have landed;
//                  until then as it was, which is what plays. The prints go on: they are of the buses, which nothing changes.
//   too late       frames the rings no longer hold when the worker comes are not silence, they are unknown: like a solo, no
//                  column whose window reaches into them is printed, and the print from before stays as it is.
//
// UI thread only, but for what Worker does by itself.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "pq/app/source_watch.h"
#include "pq/document/model.h"
#include "pq/dsp/print_store.h"
#include "pq/views/visualizer_port.h"

namespace pq::engine {
struct SourceClock;
}

namespace pq::app {

class ProjectLink;
struct ClipStep;

// The tracks (ids, sorted) whose `out` a solo changes: silenced by it, or a sum that misses something it silences (a group
// of which only some members sound, a return, what hears one of those by a cable). Empty: nothing is soloed.
std::vector<uint32_t> tracksChangedBySolo(const doc::Project& p, const std::vector<doc::TrackId>* soloed = nullptr);

class VisualizerService final : public views::VisualizerPort, private SourceWatch {
public:
  static constexpr double kSettleSeconds = 0.05;
  static constexpr size_t kPaintStates = 256;  // of a track that are remembered; what is older is outdated
  static constexpr uint32_t kLooseRevision = 1;  // the tracks' own begin after it
  static constexpr size_t kMostPasts = 32;     // states of a sum, a group, … that are remembered
  static constexpr uint32_t kMostSums = 64;      // chains that are printed; their numbers in the store come after the engine's slots
  struct Options {
    // Runs a function on the UI thread, later. Null: nothing is posted; onTurn (a playhead read) or pump() does the work.
    std::function<void(std::function<void()>)> post;
    bool thread = true;  // false: the caller runs the worker's turns (work()); tests
    double landSeconds = 3.0;  // an edit that has not landed is asked after at every turn for so long, then twice a second
    dsp::PrintStore::Config store;
    size_t parkedBytes = size_t{64} << 20;  // what the prints of a project that is not shown are brought down to (park()), and of one
    double closedSeconds = 60.0;                // that is shown, so long after look(false): what is opened again sooner is as it was
    // OPT C3: of a loop, a pass that sounds like the one before is not analysed. The first pass that counts begins a whole one, and so many
    // seconds, after the last edit, jump or start: what rang on from before is over then (a release, an echo; feedback says itself how long).
    double tailSeconds = 8.0;
  };
  // Not owned; the link outlives this. `p`: what the link plays now.
  VisualizerService(ProjectLink& link, doc::Snapshot p, Options options);
  ~VisualizerService() override;

  void look(bool on) override;
  bool looking() const noexcept { return looking_; }  // UI thread
  // Another project is shown now: look(false), and older parts of the prints grow coarser (PrintStore::shrink). look(true) goes on.
  void park();
  std::span<const views::VisualizerSource> sources() override;
  dsp::PrintStore& prints() override { return store_; }
  const dsp::SourceColumn* newest(uint32_t source) override;
  const views::VisualizerChain* chain(doc::TrackId container, bool after) override;
  void shows(doc::TrackId container, bool after) override;
  void hearAdded(doc::TrackId container) override;
  doc::TrackId addedHeard() const override;

  // What waits for the UI thread: edits that landed, the revisions the worker found, `changed`. Posted or called at each
  // playhead read; cheap when there is nothing.
  void pump();
  // Without a thread: one turn of the worker, and pump(). False: nothing moved.
  bool work();

  struct Stats {
    uint64_t wakeups = 0;     // turns of the worker
    uint64_t columns = 0;     // printed
    uint64_t transforms = 0;  // FFTs run (of the sources there are now)
    uint32_t standing = 0;    // sources that are not analysed at the moment: their print of an earlier pass of the loop stands
    uint64_t lost = 0;        // frames the worker came too late for, over all sources (not printed)
    uint64_t compared = 0;    // documents compared for revisions
    double compareMs = 0.0;   // the longest of them
    bool parked = true;       // the worker waits for audio or work (without a timeout, but for an edit that has not landed)
  };
  Stats stats() const;

private:
  class Worker;
  struct Fresh;
  struct Told;
  struct Row;
  struct Sum;
  struct Added;
  void onEdit(const doc::StoreEvent& e) override;
  void onListen() override { onEdit({doc::StoreEventKind::Dispatch, doc_, doc_, doc::ChangeSet{}}); }
  void onEngine() override;
  void onPlugins(std::span<const doc::DeviceId> devices) override;
  void onPluginMade(doc::DeviceId device) override;
  void onTurn() override { pump(); }
  void open();
  void close();
  void sync(bool reset, uint64_t change = 0);  // rows_ and list_ from doc_; `change`: Row::change of those that are new (0: the last compile asked for)
  void publishTaps();
  double holds(const Row& r) const;  // how many frames its ring has room for, at least
  void addTap(Row& r);
  Row* rowOf(doc::TrackId t);
  bool listens(const Row& r) const;  // its `out` is tapped: every track's; the master's once what leaves it is asked for
  bool leaveMaster();
  bool fitTaps(const doc::Snapshot& plays);    // `plays`: the document that does; null: who goes into what is heard alone stays as it is
  bool planAdded(const doc::Snapshot& plays);  // who goes into the chain that is heard alone, and how late; true: it is another plan now
  void endAdded();                   // the song is heard again
  void sumMaster();
  void clear(const Sum& s);         // its prints: its numbers are free
  Sum* sumOf(doc::TrackId t);       // the one there is, or a new one (all kMostSums taken: instead of the one longest not shown); null: no such chain
  void sums();                      // who goes into each and how late, for the worker (what plays: once an edit has landed)
  void outdateSums();               // those a member of which was edited
  void clipsMoved(std::vector<ClipStep> clips);  // VS.31: they left their places in the prints, or came to them
  struct Heard;
  struct Past;
  void labelAll();                  // label(), and what of the older prints of groups, returns and the master is still right
  double delayOf(const Row& r) const;   // its Track Delay, frames
  Heard heardFrom(const Row& r) const;  // one track, through anything
  std::vector<const Row*> rowsIn(uint32_t track) const;  // itself, then all that is heard in it
  double wake(uint32_t track) const;
  void heardIn(uint32_t track, std::vector<Heard>& out) const;  // all that is heard in a track, by whatever way, itself aside
  // `now` is what is heard in what is printed from `revision` on, in the place of the last one of `past`. Returns which of the older
  // prints, from revision `oldest` on, are still right.
  std::shared_ptr<const views::StillRights> renew(std::vector<Past>& past, uint32_t revision, std::vector<Heard> now, uint32_t oldest) const;
  void solo(uint64_t frame);        // tracksChangedBySolo of doc_: what must not be printed from `frame` on
  // And what only loosely: the tracks whose EQs do something else in doc_ than in `before`, or since other automation is
  // overridden by hand (those get a new revision: no document says so).
  void painted(const doc::Project& before, uint64_t frame);
  void label(size_t row);           // its EQs and its fader in doc_, for what is printed at its revision (every edit compared)
  void rights(size_t row);          // which of its prints are right now (Row::current, still)
  void ask(uint64_t since);         // the worker compares doc_ (and moved_) for revisions; `since`: Asked::since
  void land();                      // the rows' states, once every edit is known to play
  void repeats();                   // OPT C3: tells the worker who sounds the same in every pass of the loop
  void schedule();                  // a pump() on the UI thread, one at a time
  uint64_t now() const noexcept;    // the tap frame

  ProjectLink& link_;
  Options opt_;
  dsp::PrintStore store_;
  doc::Snapshot doc_;
  std::vector<std::pair<uint32_t, uint32_t>> edges_;  // RevisionTracker::edges() of the document last compared
  bool looking_ = false, stale_ = true, landing_ = false, dirty_ = false;
  double landed_ = 0.0;  // the tap frame from which on the last edit is heard (VS.52)
  std::vector<doc::ParamRef> overridden_;    // ProjectLink::overriddenAutomation() as of the last painted()
  uint64_t asked_ = 0, answered_ = 0;  // documents given to the worker to compare, and back
  // VS.54: of those it has not answered yet: how many compiles were asked for (ProjectLink::compilesAsked) before what they are asked about.
  struct Asked {
    uint64_t serial = 0, since = 0;
  };
  std::vector<Asked> open_;
  uint64_t askedDoc_ = 0;  // … up to which of them is about a document (the rest: about plugins alone)
  uint64_t waited_ = 0;    // land(): something waits, and nothing more is to be done while so many compiles have landed; 0: nothing does
  // Plugins that were made, or whose own state moved, until that is heard and what it outdates is known.
  struct Moved {
    doc::DeviceId device;
    uint64_t change = 0;  // the compile that makes it heard (0: it is)
    uint64_t asked = 0;   // of asked_: when the worker was told (0: not yet, nobody looks)
  };
  std::vector<Moved> moved_;
  void pluginMoves(doc::DeviceId device, uint64_t change);
  std::vector<uint32_t> tracksOf(std::vector<doc::DeviceId> devices) const;  // (ids) that have one of them, and it is not switched off
  bool lookBehind(uint64_t landed);  // behind_ as of now; whether its tracks are others
  struct Behind {
    std::vector<uint32_t> tracks;  // (ids, sorted) that wait for a plugin
    doc::Snapshot of;              // … as of
    uint64_t answered = 0;
    std::vector<doc::DeviceId> plugins;
  } behind_;
  uint64_t latencySerial_ = 0;
  // What repeats() told last: the sources (their numbers) with the seconds their feedback takes to fade, and the loop.
  struct Repeat {
    uint32_t slot = 0;
    double settle = 0.0;
    friend bool operator==(const Repeat&, const Repeat&) = default;
  };
  std::vector<Repeat> repeats_;
  Ticks repeatFrom_ = 0, repeatTo_ = 0;
  std::optional<uint64_t> repeatsAt_;  // the tap frame it asked at; none: at once
  bool retell_ = false;                // the worker has sources that it was not told of
  std::shared_ptr<engine::SourceClock> clock_;
  std::vector<Row> rows_;                        // the project's order
  std::vector<views::VisualizerSource> list_;    // parallel to rows_; the master last, which sources() leaves out
  bool master_ = false;                          // it is there
  std::vector<std::unique_ptr<Sum>> sums_;  // the one shown last is the last one
  std::unique_ptr<Added> added_;                 // VS.52: while somebody looks, once it was asked for
  uint32_t bodies_ = 0;                          // the last Row::body
  bool reheard_ = true;                          // outdateSums() has something to look at
  double editedAt_ = -1e9;                       // seconds (steady): the last edit
  std::shared_ptr<std::atomic<bool>> posted_ = std::make_shared<std::atomic<bool>>(false);  // a pump() is on its way
  std::unique_ptr<Worker> worker_;               // last: its thread ends first
};

}  // namespace pq::app
