#pragma once

// The faces' voice reader over the engine's voice taps (TMM.5, the TMM.2 / TMM.4 join; docs/plans/MM.md "Per-voice
// dots without probes"): adapts pq::VoiceTapReader (pq/core/voice_tap.h: per voice slot the newest sampled value and
// a history) to views::VoiceTapReader (pq/views/meta/meta_face.h: the voices sounding now, each with its newest phase
// and the phases sampled since the last read).
//
// The tap is looked up through `resolve` at every read (a recompile may give the instance a new tap object; the host's
// lookup is a map find); the pq::VoiceTapReader is registered with it while this object exists (so the audio thread
// samples into it: about one record copy per block per tap), and re-created when the tap changes.
//   serial()  the tap's records written so far (summed over its voice groups: relaxed loads, no lock): changes with
//             every block a voice of the instance runs, and once more when the voices shown have gone stale (no
//             record for longer than the reader's staleness window), so the face reads them gone.
//   live()    a voice was sounding at the last read, or records arrived since: the host keeps polling while true.
//             BR22.F: serial() and live() are asked by the hosts of VISIBLE faces only (a paint, a poll): each is a look
//             at the tap (pq/core/tap_activity.h), which keeps a moving signal running while nothing is heard.
//   fresh()   records arrived since the last read (the host's cheap check whether to wake its faces).
// TMM.16: with a table resolver (an instance that reads a frame table: the Wavetable), heardTable() is the table its
// slot plays now, and a newly published table counts as news like a record: serial() changes, fresh() is true until
// the next read, and live() stays true for kTableLinger seconds after the last table (a preview's full table follows
// a pause in a drag by ≈ 0.1 s + its build: the host keeps polling until it has been drawn).
// SM.13: with a grain resolver (a Granular Sampler: its GrainTap), grains() is the live grains as of the last read; the
// grain tap's records count as news like the voice tap's, and it has a reader of this object only while the voice tap
// has one (a hidden face, park: none — the granulator's write is one relaxed load).
// UI thread only.

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "pq/core/grain_tap.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/views/meta/meta_face.h"

namespace pq::views {

class TapVoices final : public VoiceTapReader {
public:
  using Resolve = std::function<std::shared_ptr<pq::VoiceTap>()>;  // the instance's tap now (null: none)
  // TMM.16: the instance's frame-table slot now and the params its live path applies (null slot: none).
  struct TableSlotRef {
    std::shared_ptr<dsp::FrameTableSlot> slot;
    std::vector<uint8_t> modulated;
  };
  using TableResolve = std::function<TableSlotRef()>;
  // TMM.17: the engine's sample rate now (FaceVoice::rate: a voice's increment × it is its frequency; null or 0:
  // unknown). Asked once per read.
  using RateResolve = std::function<double()>;
  // TMM.13-fix1 M12: a counter the host bumps whenever what `resolve` / `table` return may have changed (the link's
  // meta-slot generation). With one, a read re-resolves only when it moved (the lookups take the host's lock and
  // copy the modulated flags); without one, every read re-resolves.
  using GenerationResolve = std::function<uint64_t()>;
  // SM.13: the instance's grain tap now (null: none).
  using GrainResolve = std::function<std::shared_ptr<pq::GrainTap>()>;
  static constexpr double kTableLinger = 2.0;
  static constexpr uint32_t kMaxGrains = 512;  // grains kept per read (the face draws at most this many dots)
  explicit TapVoices(Resolve resolve, TableResolve table = {}, RateResolve rate = {}, GenerationResolve generation = {},
                     GrainResolve grains = {});
  ~TapVoices() override;

  uint32_t read(std::span<FaceVoice> out) override;
  uint64_t serial() const noexcept override;
  bool live() const noexcept override;
  bool fresh() const noexcept;
  HeardTable heardTable() const override;
  uint32_t grains(std::span<FaceGrain> out) const override;
  // SM.10: faces that say whether they are shown; while every one is hidden the tap has no reader of this object.
  void shown(const void* face, bool on) override;
  void forget(const void* face) override;
  bool hidden() const noexcept { return hidden_; }
  // (tests) the faces that said, and how many of them are shown
  size_t faces() const noexcept { return shownBy_.size(); }
  size_t facesShown() const noexcept {
    size_t n = 0;
    for (const auto& e : shownBy_) n += e.second ? 1u : 0u;
    return n;
  }

  // The tap read now (tests).
  const pq::VoiceTap* tap() const noexcept { return tap_.get(); }
  const pq::GrainTap* grainTap() const noexcept { return grainTap_.get(); }  // SM.13 (tests)
  // TMM.13-fix1 M12: lets go of the tap and the table slot (the instance is gone: nothing of it stays alive here); the
  // next read resolves again (an undo brings it back).
  void park() noexcept;
  // Lookups made (tests).
  uint64_t resolves() const noexcept { return resolves_; }

private:
  uint64_t written() const noexcept;  // records of the current tap (0 without one)
  // Re-resolves the tap (an instance compiled after the face was bound gets its tap; a recompile may give a new one);
  // a new tap gets a new reader. serial() and fresh() follow too, so a tap that appears later is seen.
  void look() const noexcept;  // BR22.F: follow(), and the tap is looked at
  void follow() const noexcept;
  uint64_t tableGeneration() const noexcept;  // the slot's publishes (0 without one); notes when it changed
  Resolve resolve_;
  TableResolve tableResolve_;
  RateResolve rateResolve_;
  GenerationResolve genResolve_;
  GrainResolve grainResolve_;
  mutable std::shared_ptr<pq::GrainTap> grainTap_;           // SM.13
  mutable std::unique_ptr<pq::GrainTapReader> grainReader_;
  std::vector<FaceGrain> grains_;                            // the live grains of the last read
  mutable uint64_t gen_ = 0;          // genResolve_() at the last lookup
  mutable bool resolved_ = false;     // a lookup was made since construction / park()
  mutable uint64_t resolves_ = 0;
  mutable TableSlotRef table_;
  mutable uint64_t readGen_ = 0;            // tableGeneration() at the last read
  mutable uint64_t seenGen_ = 0;            // ... when last looked at
  mutable double lastTableChange_ = -1e300;
  mutable std::shared_ptr<pq::VoiceTap> tap_;
  mutable std::unique_ptr<pq::VoiceTapReader> reader_;
  mutable uint64_t tapSerial_ = 0;     // bumped when the tap object changes (serial() changes with it)
  mutable uint64_t readWritten_ = 0;   // written() at the last read
  mutable bool active_ = false;        // a voice sounded at the last read
  double lastRecord_ = -1e300;         // when records last arrived (seen by a read)
  mutable std::vector<uint64_t> seen_; // per voice slot: the record serial of its last read
  std::vector<float> hist_;
  std::vector<std::pair<const void*, bool>> shownBy_;  // SM.10: the faces that said, and whether each is shown
  bool hidden_ = false;
  void updateHidden();
};

}  // namespace pq::views
