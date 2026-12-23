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
//   too late       frames the rings no longer hold when the worker comes are not silence, they are unknown: like a solo, no
//                  column whose window reaches into them is printed, and the print from before stays as it is.
//
// UI thread only, but for what Worker does by itself.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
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

// The tracks (ids, sorted) whose `out` a solo changes: silenced by it, or a sum that misses something it silences (a group
// of which only some members sound, a return, what hears one of those by a cable). Empty: nothing is soloed.
std::vector<uint32_t> tracksChangedBySolo(const doc::Project& p);

class VisualizerService final : public views::VisualizerPort, private SourceWatch {
public:
  static constexpr double kSettleSeconds = 0.05;
  static constexpr size_t kPaintStates = 256;  // of a track that are remembered; what is older is outdated
  static constexpr uint32_t kLooseRevision = 1;  // the tracks' own begin after it
  struct Options {
    // Runs a function on the UI thread, later. Null: nothing is posted; onTurn (a playhead read) or pump() does the work.
    std::function<void(std::function<void()>)> post;
    bool thread = true;  // false: the caller runs the worker's turns (work()); tests
    double landSeconds = 3.0;  // an edit that has not landed is asked after at every turn for so long, then twice a second
    dsp::PrintStore::Config store;
  };
  // Not owned; the link outlives this. `p`: what the link plays now.
  VisualizerService(ProjectLink& link, doc::Snapshot p, Options options);
  ~VisualizerService() override;

  void look(bool on) override;
  bool looking() const noexcept { return looking_; }  // UI thread
  std::span<const views::VisualizerSource> sources() override;
  dsp::PrintStore& prints() override { return store_; }
  const dsp::SourceColumn* newest(uint32_t source) override;

  // What waits for the UI thread: edits that landed, the revisions the worker found, `changed`. Posted or called at each
  // playhead read; cheap when there is nothing.
  void pump();
  // Without a thread: one turn of the worker, and pump(). False: nothing moved.
  bool work();

  struct Stats {
    uint64_t wakeups = 0;     // turns of the worker
    uint64_t columns = 0;     // printed
    uint64_t transforms = 0;  // FFTs run (of the sources there are now)
    uint64_t lost = 0;        // frames the worker came too late for, over all sources (not printed)
    uint64_t compared = 0;    // documents compared for revisions
    double compareMs = 0.0;   // the longest of them
    bool parked = true;       // the worker waits for audio or work (without a timeout, but for an edit that has not landed)
  };
  Stats stats() const;

private:
  class Worker;
  struct Fresh;
  struct Row;
  void onEdit(const doc::StoreEvent& e) override;
  void onEngine() override;
  void onPlugins(std::span<const doc::DeviceId> devices) override;
  void onTurn() override { pump(); }
  void open();
  void close();
  void sync(bool reset);            // rows_ and list_ from doc_
  void publishTaps();
  void addTap(Row& r);
  void solo(uint64_t frame);        // tracksChangedBySolo of doc_: what must not be printed from `frame` on
  // And what only loosely: the tracks whose EQs do something else in doc_ than in `before`, or since other automation is
  // overridden by hand (those get a new revision: no document says so).
  void painted(const doc::Project& before, uint64_t frame);
  void label(size_t row);           // its EQs in doc_, for what is printed at its revision (every edit compared)
  void ask();                       // the worker compares doc_ (and pluginsMoved_) for revisions
  void land();                      // the rows' states, once every edit is known to play
  void schedule();                  // a pump() on the UI thread, one at a time
  uint64_t now() const noexcept;    // the tap frame

  ProjectLink& link_;
  Options opt_;
  dsp::PrintStore store_;
  doc::Snapshot doc_;
  bool looking_ = false, stale_ = true, landing_ = false, dirty_ = false;
  std::vector<doc::ParamRef> overridden_;    // ProjectLink::overriddenAutomation() as of the last painted()
  std::vector<doc::DeviceId> pluginsMoved_;  // their own state, while nobody looked: compared at the next open
  uint64_t asked_ = 0, answered_ = 0;  // documents given to the worker to compare, and back
  uint64_t latencySerial_ = 0;
  std::shared_ptr<engine::SourceClock> clock_;
  std::vector<Row> rows_;                        // the project's order
  std::vector<views::VisualizerSource> list_;    // parallel to rows_
  double editedAt_ = -1e9;                       // seconds (steady): the last edit
  std::shared_ptr<std::atomic<bool>> posted_ = std::make_shared<std::atomic<bool>>(false);  // a pump() is on its way
  std::unique_ptr<Worker> worker_;               // last: its thread ends first
};

}  // namespace pq::app
