#pragma once

// SS.2: the pictures of the songs in the songs folder (pq/views/song_picture.h) are drawn by a second pqdaw without a window: the real circuit
// view with the song in it. A song can take seconds and hundreds of MB, and a file that breaks something breaks it there; this window stays
// as smooth as it was. It runs below normal priority, one song after another, and goes when nobody has wanted one for a while (its memory with it).
//
//   pqdaw --song-pictures <look> <scale>      SongLook::text(), the UI scale's factor
//   its stdin, a line a song                  width TAB height TAB picture file TAB song     (its folder, or the .als; UTF-8; it ends with its stdin)
//   its stdout, a line each                   ok TAB milliseconds TAB picture file   |   no TAB reason TAB picture file

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "pq/views/song_pictures.h"

namespace pq::app {

int songPictureChildMain(const char* look, const char* scale);

// Asks it. A song that breaks it, or that takes longer than kPatience, has no picture, and the next one gets a new helper; kGiveUp of those in a
// row: there is none for the rest of the run. Such a song is noted beside its picture (".no": the size and time of its file), and while it is that
// file not tried again for kAgainDays: else the same few would come first in every run, and end it for all others. The helper ends with this
// process, however that ends.
// A song whose file is only in a cloud (a placeholder) has none: looking at the map downloads nothing. Once somebody has opened it, it is asked
// for again as any that failed: when it was saved, or in the next run.
class SongPictureMaker final : public views::SongPictures::Maker {
public:
  static constexpr double kPatience = 90.0, kIdle = 20.0;  // seconds
  static constexpr int kGiveUp = 4;
  static constexpr int kAgainDays = 7;
  // From a thread of its own, once for each song that was asked for and not taken back by a later make().
  using Made = std::function<void(const views::SongPictures::Wanted& song, bool ok, const std::string& why)>;

  explicit SongPictureMaker(std::string exe, Made made, double patience = kPatience, double idle = kIdle);
  ~SongPictureMaker();
  SongPictureMaker(const SongPictureMaker&) = delete;
  SongPictureMaker& operator=(const SongPictureMaker&) = delete;

  void make(std::vector<views::SongPictures::Wanted> songs, const views::SongLook& look, const views::SongPictures::Canvas& canvas) override;
  static std::string thisExe();  // UTF-8
  uint32_t started() const noexcept;  // helpers so far (tests)

private:
  struct Child;
  void work();
  bool ended() const;  // the app goes

  std::string exe_;
  Made made_;
  double patience_, idle_;
  std::thread thread_;
  mutable std::mutex mutex_;  // of what follows
  std::condition_variable wake_;
  std::deque<views::SongPictures::Wanted> queue_;
  std::optional<views::SongPictures::Wanted> inHand_;  // being drawn, for `handLook_` and `handCanvas_`
  std::string handLook_;
  views::SongPictures::Canvas handCanvas_;
  std::string look_;
  views::SongPictures::Canvas canvas_;
  uint32_t started_ = 0;
  bool stop_ = false;
};

}  // namespace pq::app
