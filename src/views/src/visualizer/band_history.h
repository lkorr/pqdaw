#pragma once

// VS.11: what the dynamic bands of the EQ that is painted on do and did (band_motion.h). Nothing is analysed and nothing is in
// the engine for it: a band's share is a display tap (pq/document/modules_eq.h kBandShareOutput, a block like any signal's: it
// costs the audio thread one relaxed load while nobody watches), and beside the share the tap carries the engine's beat. Here the
// share is read off it at every poll, turned into the gain it stands for, and kept per column of the song: a byte.
//
//   where in the song   The tap says at frame f what the band does to the sound that is in it at f. That sound has come through
//                       everything before the band, so it belongs to the beat of frame f − L, L the latency before the tap
//                       (TapRing::latency: the compensation's own numbers). A print's column stands for the same place: its beat
//                       less the source's latency (dsp::SourceAnalyzer). So at() answers for the time a column was heard
//                       at, whatever latency lies before, in and after the EQ. The beat is looked up in the tap itself, f − L
//                       frames back: a loop's end, a change of tempo or a jump of the transport in between is right too.
//                       VS.15: a Track Delay lies between the lanes and where they are heard (lane_time.h). What is kept, and at(), are
//                       in the lanes' ticks: there the Gain is looked up, there an edit says what it changed, and there it stays
//                       right when the delay is changed.
//   known               columns that were played while this was watching; all else is unknown, and so is what a transport that
//                       stands still hears (that is now() only). What is played again replaces what was there, as in a print.
//   now                 The playhead goes on between two polls. Just after what was read last at() answers with that.
//   the gain            at the time: with the Gain (and its lane) the band had then, as the print has it.
//   an edit             of its frequency, width or type: what it did elsewhere says nothing of here, and is forgotten. Of its Gain,
//                       its Threshold and what else says how it answers, or another sidechain: it stays, as it is in the print, but it
//                       is not what the band as it is now was heard() to do (a bit a column).
//
// While nothing is followed it costs nothing. Followed: a watched tap per band (a copy of its block) and, per poll, a pass
// over a 32nd of its frames. Memory: a byte a band and column, 60 KB for 10 minutes at 120 BPM.
//
// UI thread.

#include <array>
#include <bitset>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "band_motion.h"
#include "lane_time.h"
#include "row_gain.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/print_store.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/view_context.h"

namespace pq::views::visualizer {

class BandHistory final : public BandMotion {
public:
  static constexpr uint32_t kStep = 32;       // frames between two readings (the band works in steps of 8: band_dynamics.h)
  static constexpr double kPerDb = 5.0;       // a byte: fifths of a dB
  static constexpr double kPollSeconds = 1.0 / 30.0;

  explicit BandHistory(ViewContext& ctx) : ctx_(ctx) {}
  ~BandHistory() override { follow(source_, nullptr); }
  BandHistory(const BandHistory&) = delete;
  BandHistory& operator=(const BandHistory&) = delete;

  // Whose bands: the EQ of the source with this number, kMaster: the master's (null: nobody's). What was kept of a band stays,
  // for when it is followed again. `time`: where its lanes are heard.
  void follow(uint32_t source, const doc::PaintEq* eq, const LaneTime& time = {});
  bool following() const noexcept { return followed_ != 0; }  // a band there is dynamic: poll() has something to do
  // Reads what is new. At least every few seconds, or what lies between is lost. True: something can be seen that was not.
  bool poll();
  void clear();  // another project: its bands may have the numbers of this one's

  // The gain a band applies now, dB; 0: none, or nothing is known.
  float now(doc::DeviceId band) const noexcept;

  size_t at(uint32_t source, double tick, std::span<BandMove> out) const override;
  size_t heard(uint32_t source, double tick, std::span<BandMove> out) const override;
  uint64_t stamp() const noexcept override { return stamp_; }

private:
  static constexpr int8_t kUnknown = INT8_MIN;
  static constexpr uint32_t kChunk = 4096;  // columns
  struct Chunk {
    std::array<int8_t, kChunk> db;
    std::bitset<kChunk> heard;  // as the band is now
  };
  struct Kept {
    doc::PaintBand band;
    bool followed = false;
    devices::SpectrumFeed* feed = nullptr;
    uint64_t next = 0;         // the first frame that was not read
    double beat = 0.0;         // of the reading before it, in the lanes …
    bool runs = false;         // … after which the song went on
    int64_t column = -1;       // the one that is open: the sum of its readings and how many
    double sum = 0.0;
    uint32_t n = 0;
    float share = 0.0f;        // the newest
    std::vector<std::unique_ptr<Chunk>> columns;
  };
  static void edited(Kept& k, const doc::PaintBand& to);
  bool read(Kept& k);                 // true: at() has something new
  bool close(Kept& k, int64_t from);  // what is open into the columns [from, k.column]
  void release(Kept& k);
  Kept* kept(doc::DeviceId band) noexcept;

  ViewContext& ctx_;
  uint32_t source_ = kMaster;
  LaneTime time_;
  size_t followed_ = 0;
  uint64_t stamp_ = 1;
  std::vector<std::unique_ptr<Kept>> all_;
  std::vector<float> beats_, shares_;
};

}  // namespace pq::views::visualizer
