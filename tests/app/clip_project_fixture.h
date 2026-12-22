#pragma once

// MT.6: an audio-clip project for the clip-slot tasks (ProjectConfig::clipTasks): `tracks` audio tracks, each one clip
// of its own `seconds`-long two-partial tone (a WAV written into `dir`), in warp mode `warp` (Complex: the stretch
// pool's vocoder), transposed +1 … +5 semitones (track by track: every Complex voice stretches), with Utility and
// Saturator after it (light effects). No doctest: tests/app/test_parallel_playback.cpp (the determinism oracle) and
// bench/engine/bench_parallel.cpp (mt/clips16) both build it.

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/model.h"
#include "pq/document/store.h"
#include "pq/media/wav_file.h"

namespace clip_fixture {

struct Project {
  pq::doc::DocumentStore store;
  std::filesystem::path dir;
  std::vector<pq::doc::TrackId> tracks;
};

inline std::string utf8(const std::filesystem::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// Null (and *err set) when an edit or a file write fails.
inline std::unique_ptr<Project> make(const std::filesystem::path& dir, uint32_t tracks, pq::doc::AudioWarp warp,
                                     double seconds, std::string* err) {
  using namespace pq::doc;
  auto p = std::make_unique<Project>();
  p->dir = dir;
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  constexpr double kRate = 48000.0;
  auto apply = [&](const ops::EditResult& e) {
    if (!e.ok()) {
      *err = e.error().message;
      return false;
    }
    if (pq::Status st = p->store.dispatch(e->command); !st.ok()) {
      *err = st.error().message;
      return false;
    }
    return true;
  };
  for (uint32_t t = 0; t < tracks; ++t) {
    auto tr = ops::createTrack(*p->store.current(), p->store.ids(), TrackKind::Audio);
    if (!apply(tr)) return nullptr;
    const TrackId id = tr->tracks.at(0);
    p->tracks.push_back(id);
    // The sample: two partials and a slow tremolo, its own fundamental per track.
    const auto frames = static_cast<int64_t>(kRate * seconds);
    const double f0 = 110.0 * std::exp2(static_cast<double>(t % 12) / 12.0);
    std::vector<std::vector<float>> ch(1, std::vector<float>(static_cast<size_t>(frames)));
    for (int64_t i = 0; i < frames; ++i) {
      const double x = static_cast<double>(i) / kRate;
      ch[0][static_cast<size_t>(i)] = static_cast<float>(
          (0.25 * std::sin(2.0 * std::numbers::pi * f0 * x) + 0.1 * std::sin(2.0 * std::numbers::pi * 3.01 * f0 * x)) *
          (0.75 + 0.25 * std::sin(2.0 * std::numbers::pi * 0.7 * x)));
    }
    const std::filesystem::path wav = dir / ("tone" + std::to_string(t) + ".wav");
    if (pq::Status st = pq::media::writeWav(wav, ch, static_cast<uint32_t>(kRate)); !st.ok()) {
      *err = st.error().message;
      return nullptr;
    }
    SampleRef s;
    s.id = p->store.ids().sample();
    s.path = utf8(wav);
    s.size = std::filesystem::file_size(wav);
    s.frames = frames;
    s.rate = kRate;
    s.channels = 1;
    s.displayName = wav.filename().string();
    const ops::NewAudioClip nc{id, 0, s.id, "Take"};
    auto c = ops::addAudioClips(*p->store.current(), p->store.ids(), std::span<const SampleRef>(&s, 1),
                                std::span<const ops::NewAudioClip>(&nc, 1));
    if (!apply(c)) return nullptr;
    const ClipRef clip = c->clips.at(0);
    const std::span<const ClipRef> one(&clip, 1);
    if (!apply(ops::setWarpMode(*p->store.current(), one, warp))) return nullptr;
    AudioTranspose tp;
    tp.unit = TransposeUnit::Cents;
    tp.cents = 100.0 * static_cast<double>(1 + t % 5);
    if (!apply(ops::setAudioClipTranspose(*p->store.current(), one, tp))) return nullptr;
    for (const char* key : {"utility", "saturator"}) {
      const ModuleInfo* m = findModule(key);
      if (m == nullptr) {
        *err = std::string("no module ") + key;
        return nullptr;
      }
      if (!apply(ops::addDevice(*p->store.current(), p->store.ids(), id, std::string(kModuleItemPrefix) + std::string(m->key),
                                DeviceKind::AudioEffect, kAppend)))
        return nullptr;
    }
  }
  return p;
}

}  // namespace clip_fixture
