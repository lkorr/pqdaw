#pragma once

// SS.2: the pictures of the songs in the songs folder (song_picture.h), for whoever draws the map (project_patch/space_layer.h; one for all
// tabs, SongSpace::pictures()). It is told what was seen in a frame, and how large. From that it follows: whose picture file is read, how much
// of it, and whose picture is drawn anew, by the app's helper process (Maker): one that has none, one of an older file, in another look or for a
// window of quite another shape. Until then the old one is shown, or none.
//
// NOTHING IS DONE FOR A SONG NOBODY LOOKS AT, and in the song itself nothing at all. One that is only a few pixels large (kWorth) shows the picture
// it has, but none is drawn for it: from far out a folder of hundreds would keep the helper busy for minutes.
//
// Of each picture seen there is a small copy (kCell px, and its halves) on a shared page; one that is larger on the screen has the half of the picture that is
// as large as it is there, or the next larger one, as a texture of its own: at most kOwn of them and kOwnBytes, and with the pages kBytes. One that
// finds no room is not read again before there is some: the map rests however many are in sight. Files are read and unpacked on a thread of
// its own, made for the first, asleep between them. rest(): the view is back in the song: only the small ones are kept, on kPagesKept pages, and the
// maker goes no further than the one it is at.
//
// The files are the store's own (`dir` holds nothing else): one that belongs to no song of the map and is older than kKeptDays is deleted, once a run.
//
// UI thread, but for the thread's own part.

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "pq/library/song_map.h"
#include "pq/ui/texture_pool.h"
#include "pq/views/song_picture.h"

namespace pq::views {

class SongPictures {
public:
  static constexpr uint32_t kCell = 128;       // px: no side of the small copies is longer
  static constexpr float kWorth = 40.0f;       // logical px wide
  static constexpr size_t kPages = 16, kPagesKept = 4, kOwn = 32;  // a page: 40 small copies, 4 MB, made when the others are full
  static constexpr uint64_t kOwnBytes = 80u << 20, kBytes = 96u << 20;
  static constexpr int kKeptDays = 30;
  static constexpr uint64_t kFrameBytes = 8u << 20;  // handed to the GPU in one frame (one larger than that: alone)

  struct Wanted {
    uint32_t item = 0;  // library::SongMap's
    std::string song;   // its folder; a Live Set: the .als
    std::filesystem::path file;
    SongStamp of;       // the song as it is now
    std::string look;   // SongLook::text(), and the canvas's shape in steps of kShape: with `of`, what the answer is about
    long shape = 0;
    friend bool operator==(const Wanted&, const Wanted&) = default;
  };
  struct Canvas {  // the circuit's, as the pictures are drawn for it: device px, the UI scale's factor
    uint32_t w = 0, h = 0;
    float scale = 1.0f;
    float unit = 1.0f;  // device px a logical one of the window it is seen in
    friend bool operator==(const Canvas&, const Canvas&) = default;
  };
  struct Maker {
    // These, the first one first, instead of those asked for before (none: nothing more); one that is being drawn is finished. For each that it
    // comes to it calls made() with it, on the UI thread.
    virtual void make(std::vector<Wanted> songs, const SongLook& look, const Canvas& canvas) = 0;

  protected:
    ~Maker() = default;
  };
  using Poster = std::function<void(std::function<void()>)>;  // runs it on the UI thread, soon; from any thread

  // `dir`: where the files are (empty: there are none). `changed`: there is more to show. Without a poster (tests) the files are read at once,
  // and take() takes them.
  SongPictures(std::filesystem::path dir, Poster post, std::function<void()> changed);
  ~SongPictures();
  SongPictures(const SongPictures&) = delete;
  SongPictures& operator=(const SongPictures&) = delete;

  void setMaker(Maker* m) noexcept { maker_ = m; }  // null: what is there is shown, nothing is drawn

  struct Seen {
    uint32_t item = 0;
    float px = 0.0f;  // how wide the whole picture was, or would have been, in device px
  };
  void look(const library::SongMap& map, std::span<const Seen> seen, const SongLook& look, const Canvas& canvas);
  void made(const Wanted& w, bool ok);
  void rest();
  void stop();  // nobody looks any more: what is not begun yet is not drawn. The textures stay
  void take();  // what the thread has read since

  const SongPictureHead* head(uint32_t item) const;  // null: none, or not known yet
  uint64_t version() const noexcept { return version_; }  // another one: other heads
  struct Shown {
    const SongPictureHead* head = nullptr;  // null: nothing to show
    ui::TextureId texture = 0;
    ui::Rect uv{};
    float much = 1.0f;  // 0 … 1: it has just come
  };
  // To be drawn now, `px` wide: the best there is of it.
  Shown shown(uint32_t item, float px, ui::TexturePool& pool);
  bool coming() const noexcept { return coming_; }  // one of those shown since look() was not all there yet: another frame

  std::filesystem::path fileOf(const library::SongItem& it) const;
  // Tests: textures of its own, bytes of them, songs asked for so far.
  size_t own() const noexcept { return own_; }
  uint64_t ownBytes() const noexcept { return bytes_; }
  uint64_t asked() const noexcept { return asks_; }

private:
  static constexpr size_t kLevels = 12;
  static constexpr double kShape = 1.25;  // a canvas so much wider or higher: laid out anew for that
  struct Level {
    enum class State : uint8_t { No, Asked, Read, Up, Failed, NoRoom } state = State::No;  // (NoRoom: read, and all there is was in sight)
    ui::Image image;            // Read: until it is drawn for the first time
    ui::TextureId texture = 0;  // Up: its own (0: it is in a cell)
    uint32_t cell = 0;
    uint64_t used = 0;
  };
  struct Of {
    SongStamp of;
    std::string look;
    long shape = 0;  // of the canvas, in steps of kShape
    friend bool operator==(const Of&, const Of&) = default;
  };
  struct Entry {
    bool known = false, asking = false;  // the file was looked for; … is being looked for
    std::shared_ptr<const SongPictureHead> head;
    std::array<Level, kLevels> levels;
    uint32_t reading = 0;                // which reading of the file its levels are of
    std::optional<Of> wants, made;       // asked of the maker; what it has answered to last: not again for the same
    std::filesystem::path file;          // where its head is from (an .als is another file each time Live saves it)
    double since = -1.0;
  };
  struct Cell {
    uint32_t item = kNoItem;
    size_t level = 0;
  };
  static constexpr uint32_t kNoItem = 0xFFFFFFFFu;
  struct Room {  // for others: what is free, and what was not seen in the last frame
    size_t own = 0, cells = 0;
    uint64_t bytes = 0;
  };

  void run(std::function<void()> job);
  void work();
  void deliver(std::function<void()> result);
  void ask(uint32_t item, Entry& e, size_t level);
  bool upload(uint32_t item, Entry& e, size_t level, ui::TexturePool& pool);
  std::optional<size_t> freeCell(ui::TexturePool& pool);
  bool dropUnseen();  // the one with a texture of its own that was not seen for the longest; false: all are in sight
  uint64_t ownMost() const noexcept;
  Room room() const;
  void drop(Entry& e, size_t level);
  void dropAll(Entry& e);
  void sweep(const library::SongMap& map);
  static size_t smallOf(const SongPictureHead& h) noexcept;
  static size_t levelFor(const SongPictureHead& h, float px) noexcept;

  std::filesystem::path dir_;
  Poster post_;
  std::function<void()> changed_;
  Maker* maker_ = nullptr;
  std::unordered_map<uint32_t, Entry> entries_;
  std::vector<uint32_t> wanted_;  // whose `wants` is set
  SongLook look_;
  std::string lookText_;
  uint64_t version_ = 1, frame_ = 1, asks_ = 0, bytes_ = 0, frameBytes_ = 0;
  size_t own_ = 0, loading_ = 0;
  bool coming_ = false, swept_ = false;

  std::shared_ptr<ui::TexturePool> pool_;
  std::vector<ui::TextureId> pages_;
  std::vector<Cell> cells_;
  size_t mostPages_ = kPages;  // fewer: the renderer gave no more
  uint64_t full_ = 0;          // the frame in which there was no cell for one

  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::thread thread_;
  std::mutex mutex_;  // of what follows
  std::condition_variable wake_;
  std::deque<std::function<void()>> jobs_, results_;
  bool stop_ = false;
};

}  // namespace pq::views
