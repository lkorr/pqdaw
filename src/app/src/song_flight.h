#pragma once

// SS.3: the way to another song (docs/plans/SS.md section 2): its file is read and parsed on a thread of its own while the view flies there; when both
// are done it is opened, in one piece, on the UI thread. What asks: ProjectTabs::flyTo and what follows it there; what opens it: ShellApp.
//
//   start    a take that runs ends; the read begins; Flight::begin
//   land     the view is there: opened now, or as soon as it was read
//   fail     it cannot be read: Flight::stopped says why, also while the view still flies
//   cancel   the view changed its mind. end: the window was sent elsewhere (Flight::stopped hears that)
//
// Nothing of the open project is touched by any of it before `open`, and `open` is called at most once a flight. A song that is open in a
// tab already is not read, nor is a Live Set (its import works on a project that is open: all of it is `open`'s).
//
// One read at a time: a file nobody wants any more is given up within a megabyte, or when its parse is through, and only then the next begins.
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

#include "pq/document/serialize.h"
#include "pq/views/project_tabs.h"

namespace pq::app {

// A project as doc::loadProject has read it.
struct ReadProject {
  doc::LoadedProject project;
  std::vector<std::string> repairs;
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
  };
  explicit SongFlight(Host host);
  ~SongFlight();  // (a read that runs is waited for: a megabyte, or its parse)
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
