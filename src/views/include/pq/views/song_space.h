#pragma once

// SS.1: the songs folder of the app, one for all open projects (AppServices → ViewContext::setSongSpace): which songs there are, where each
// lies (library::SongMap), and which one is being opened from among them. What draws it and is clicked on: each circuit's own SpaceLayer
// (src/project_patch/space_layer.h).
//
// NOTHING HERE TOUCHES A SONG. The folder is listed; what is written is songs.json, beside the tags.
//
// WHEN THE DISK IS READ. songs.json when a circuit is first shown (a few hundred KB for a thousand songs). The folder itself only when
// someone looks out past the song (look()), at most every kLookAgain seconds and kRest times as rarely as it takes, and after the open song was saved somewhere. With a poster (the app) both the
// reading and the writing are on one worker thread, made for the first of them and asleep between them; without one (tests) done at once.
//
// UI thread only, but for the worker's own part.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "pq/library/song_map.h"
#include "pq/ui/overlay.h"
#include "pq/views/song_pictures.h"

namespace pq::views {

class SongSpace {
public:
  enum class State : uint8_t {
    None,     // no songs folder is chosen
    Unread,   // … it was not looked at in this run: what is remembered of it is shown
    Reading,
    Ready,
    Missing,  // it is not there (a drive that is not connected): everything keeps its place
  };
  struct Listener {
    virtual void songSpaceChanged() = 0;  // the map, the state or the folder
    virtual void songOpened() = 0;        // `going` was taken: its project is shown
    virtual void songPicturesChanged() {}  // SS.2: there is more to show of them

  protected:
    ~Listener() = default;
  };
  using Poster = std::function<void(std::function<void()>)>;  // runs it on the UI thread, soon; from any thread

  // `file`: songs.json; `folder`: the songs folder (UTF-8, "" none); `pictures`: where the songs' pictures are kept (empty: none).
  SongSpace(std::filesystem::path file, std::string folder, Poster post = {}, std::filesystem::path pictures = {});
  ~SongSpace();
  SongSpace(const SongSpace&) = delete;
  SongSpace& operator=(const SongSpace&) = delete;

  const std::string& folder() const noexcept { return folder_; }
  void setFolder(std::string folder);  // … and reads it
  std::function<void(const std::string&)> onFolder;  // set to another one: for the settings file
  State state() const noexcept { return state_; }

  // What is remembered (once a run; cheap after that). Whoever draws the map calls it first.
  void remember();
  const library::SongMap& map() const noexcept { return map_; }
  // Someone looks at it: the folder is read again when that was a while ago (`now`: whatever it was).
  void look(bool now = false);
  static constexpr double kLookAgain = 3.0, kRest = 20.0;  // seconds; … or so many times what the last reading took
  // … which is this, in seconds (a tree of ten thousand folders takes one, a share many).
  static double again(double took) noexcept { return took * kRest > kLookAgain ? took * kRest : kLookAgain; }
  SongPictures& pictures() noexcept { return pictures_; }  // SS.2
  uint32_t scans() const noexcept { return scans_; }  // so far (tests)

  // ---- edits (SongMap's; each is saved)
  bool move(uint32_t item, float x, float y);
  bool arrange(uint32_t folder, library::SongArrange how);  // Shuffle: another one each time
  bool resetLayout(uint32_t folder);
  std::optional<uint32_t> undo();
  std::optional<uint32_t> redo();
  void showLiveSets(bool on);

  // ---- to another song: who asks for it leaves this, and the circuit of the project that comes up takes it and shows itself
  struct Going {
    std::string path;  // the song's folder; the .als
    bool liveSet = false;
    // The window the circuit was seen in: in the other project's tab it is the same one.
    std::optional<ui::FloatingWindow::Geometry> window{};
    bool filled = false;
    // SS.3: its island as it was seen last, in logical px of that circuit's canvas: the song comes up lying just there, and the island fades.
    uint32_t item = library::SongMap::kNone;
    ui::Rect at{};
    bool into = false;    // SS.7: it was zoomed into: the view stays as close as it is
    float canvas = 0.0f;  // SS.2: SongPictureHead::canvas of the picture it was seen as: it comes up laid out as that shows it. 0: there was none
  };
  std::optional<Going> going;
  // Held by the circuit that took it until its view has come to rest: what would hold up a frame and can wait (a plugin's load) waits for that.
  std::weak_ptr<const bool> arriving;
  void opened();  // taken
  // After what was asked of the app so far (ProjectTabs) has been done. False: it cannot say (no poster).
  bool afterwards(std::function<void()> fn);

  void addListener(Listener* l) { listeners_.push_back(l); }
  void removeListener(Listener* l) { std::erase(listeners_, l); }

private:
  void changed();
  bool edited(bool did);
  void read();
  void took(uint64_t serial, library::SongTree tree, double seconds);
  void write();
  void run(std::function<void()> job);  // on the worker (no poster: here)
  void work();

  std::string folder_;
  Poster post_;
  State state_ = State::None;
  library::SongMap map_;
  bool remembered_ = false;
  uint64_t serial_ = 0;    // of the scan whose result counts
  double lastRead_ = -1e9, readTook_ = 0.0;
  uint32_t scans_ = 0;
  std::vector<Listener*> listeners_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  SongPictures pictures_;

  std::shared_ptr<std::atomic<bool>> cancel_;  // the running scan's
  std::thread worker_;
  std::mutex mutex_;  // of what follows
  std::condition_variable wake_;
  std::deque<std::function<void()>> jobs_;
  std::shared_ptr<const std::string> unwritten_;  // the newest text for songs.json: one write for a row of edits
  bool stop_ = false;
};

}  // namespace pq::views
