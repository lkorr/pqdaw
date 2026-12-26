#pragma once

// SS.3: the way to another song (docs/plans/SS.md section 2): its file is read and parsed on a thread of its own while the view flies there, and
// SS.8: its cable plan and its circuits' lowering made; when both are done it is opened, in one piece, on the UI thread. What asks: ProjectTabs::flyTo and what follows it there; what opens it: ShellApp.
//
//   start    a take that runs ends; the read begins; Flight::begin
//   land     the view is there: opened now, or as soon as it was read
//   fail     it cannot be read: Flight::stopped says why, also while the view still flies
//   cancel   the view changed its mind. end: the window was sent elsewhere (Flight::stopped hears that)
//
// Nothing of the open project is touched by any of it before `open`, and `open` is called at most once a flight. A song that is open in a
// tab already is not read, nor is a Live Set (its import works on a project that is open: all of it is `open`'s).
//
// One read at a time: a file nobody wants any more is given up within a megabyte, or when its parse, its plan or its lowering is through, and only
// then the next begins.
// One that was saved between its read and the landing is read again.
//
// UI thread; the reading thread is made for the first flight and sleeps between them.

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/lower.h"
#include "pq/document/serialize.h"
#include "pq/views/project_tabs.h"
#include "pq/views/view_context.h"

namespace pq::app {

// A project as doc::loadProject has read it, and (SS.8) what its circuits ask for first, for a context with that device library.
struct ReadProject {
  std::shared_ptr<const doc::DeviceLibrary> devices;  // null: nothing was made. (Before what points into it: it goes after that)
  doc::LoadedProject project;
  std::vector<std::string> repairs;
  std::shared_ptr<const doc::CablePlan> plan;
  std::shared_ptr<const doc::LoweredProject> lowered;  // null: it does not lower (the circuit says why)

  // The plan and the lowering go to `ctx`, whose document is `of` (`project` as it was read), or will be. Nothing, if it has another library.
  void giveTo(views::ViewContext& ctx, const doc::Snapshot& of) { (void)ctx.setNext(of, devices.get(), std::move(plan), std::move(lowered)); }
};

class SongFlight {
public:
  using Flight = views::ProjectTabs::Flight;
  struct Host {
    std::function<void(std::function<void()>)> post;             // onto the UI thread, soon; from any thread
    std::function<bool(const std::string& dir)> isOpen;          // in a tab
    std::function<void()> endTake;                               // of the project that is shown
    // Shows it, and what is said of it; why not, in words. `read`: null for a Live Set and for what is open in a tab.
    std::function<std::string(const Flight&, ReadProject* read)> open;
    std::shared_ptr<const doc::DeviceLibrary> devices{};  // SS.8: the one of the tab it will be opened in. Null: only read
  };
  explicit SongFlight(Host host);
  ~SongFlight();  // (a read that runs is waited for: a megabyte, its parse, or what is made of it)
  SongFlight(const SongFlight&) = delete;
  SongFlight& operator=(const SongFlight&) = delete;

  // All but state() may replace the tree that is shown, or end what calls: none from inside its dispatch, but cancel().
  void start(Flight f);
  void land();
  void cancel();
  void end();
  views::ProjectTabs::FlightState state() const;

private:
  using Stamp = std::pair<uint64_t, int64_t>;  // the project file's size and time
  struct Job {
    std::string dir;
    std::shared_ptr<doc::LoadProgress> progress;
    std::function<void(Result<ReadProject>, Stamp)> done;  // on the UI thread
  };
  struct Now {
    Flight flight;
    bool landed = false, again = false;
    std::shared_ptr<doc::LoadProgress> reading;  // null: not, or done
    std::optional<ReadProject> read;
    Stamp stamp{};
  };
  static Stamp stampOf(const std::string& dir);
  void read();
  void finish();
  void drop();  // the flight, and its read
  void work();

  Host host_;
  std::optional<Now> now_;
  uint64_t serial_ = 0;  // of now_
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  std::thread worker_;
  std::mutex mutex_;  // of what follows
  std::condition_variable wake_;
  std::optional<Job> job_;  // the next
  bool stop_ = false;
};

}  // namespace pq::app
