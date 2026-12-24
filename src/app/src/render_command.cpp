// --render (T3.17): `pqdaw --project <dir> --render out.wav [--seconds N]`, the project rendered offline through
// exactly the playback path (ProjectLink → Engine → ProjectProgram + Timeline), deterministic. EX.1: on the export
// core's private link (pq/app/export_render.h makeOfflineLink, settleOffline), so it equals a master export.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "pq/core/file_io.h"
#include "pq/app/commands.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/document/clip_time.h"
#include "pq/document/region_groove.h"
#include "pq/document/serialize.h"
#include "pq/engine/wav_file.h"

namespace pq::app {

namespace {

class WavSink final : public engine::AudioSink {  // without the stream's first `skip` frames: the output's latency
public:
  WavSink(std::filesystem::path path, uint64_t skip) : path_(std::move(path)), skip_(skip) {}
  Status begin(uint32_t ch, uint32_t sr, uint64_t) override {
    at_.resize(ch);
    return w_.open(path_, ch, sr);
  }
  Status write(const float* const* ch, uint32_t frames) override {
    const auto n = static_cast<uint32_t>(std::min<uint64_t>(skip_, frames));
    skip_ -= n;
    if (n == frames) return Ok{};
    for (size_t c = 0; c < at_.size(); ++c) at_[c] = ch[c] + n;
    return w_.write(at_.data(), frames - n);
  }
  Status end() override { return w_.close(); }

private:
  std::filesystem::path path_;
  uint64_t skip_;
  std::vector<const float*> at_;
  engine::WavWriter w_;
};

// M3 review L5: a project's default length is refused above this (a clip near the end of the tick range made
// --render write ~10^10 s); --seconds renders any length up to its own 24 h limit.
constexpr double kMaxDefaultRenderSeconds = 4.0 * 3600.0;

double defaultRenderSeconds(const doc::Project& p) {
  Ticks end = 0;
  const doc::RegionWarps grooves(p);
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::ClipSlot& c : t.clips) end = std::max(end, doc::playedEnd(grooves.noteWarp(t.id), c));
  });
  const double s = p.timeline->tempoMap.ticksToSeconds(end) + 2.0;  // + release tails
  return std::max(s, 2.0);
}

}  // namespace

int runRender(const CliOptions& o) {
  std::vector<std::string> repairs;  // AQ.4: as the app opens it
  auto loaded = doc::loadProject(o.project, {.fileName = {}, .repairs = &repairs});
  if (!loaded) {
    std::fprintf(stderr, "pqdaw: %s\n", loaded.error().message.c_str());
    return 1;
  }
  for (const std::string& r : repairs) std::fprintf(stderr, "pqdaw: %s\n", r.c_str());
  const double seconds = o.secondsGiven ? o.seconds : defaultRenderSeconds(*loaded->project);
  if (!o.secondsGiven && !(seconds <= kMaxDefaultRenderSeconds)) {
    std::fprintf(stderr, "pqdaw: the project is %.0f s long (its last clip ends there): pass --seconds to render that much "
                         "(the default is at most %.0f s)\n", seconds, kMaxDefaultRenderSeconds);
    return 1;
  }
  // EX.1: the export core's private link (JIT images waited for) and its settled start: an export of the same range
  // renders exactly this (bit for bit), and a render no longer depends on when the JIT images arrive.
  const LinkConfig cfg;
  auto link = makeOfflineLink(loaded->project, cfg.sampleRate, o.project, o.seed);  // seeded (M3 review M16)
  if (!link) {
    std::fprintf(stderr, "pqdaw: %s\n", link.error().message.c_str());
    return 1;
  }
  if (auto settled = (*link)->settleOffline(0, kSettleMinSeconds, kSettleMaxSeconds); !settled) {
    std::fprintf(stderr, "pqdaw: %s\n", settled.error().message.c_str());
    return 1;
  }
  const auto frames = static_cast<uint64_t>(std::llround(seconds * cfg.sampleRate));
  const uint64_t latency = (*link)->outputLatency();
  WavSink sink{pathFromUtf8(o.outPath), latency};
  auto st = (*link)->renderOffline(0, latency + frames, sink);
  if (!st) {
    std::fprintf(stderr, "pqdaw: %s\n", st.error().message.c_str());
    return 1;
  }
  const LinkStats& ls = (*link)->stats();
  std::printf("rendered: %s, %.3f s (%llu frames, %u ch, %.0f Hz) in %.3f s (%.1fx realtime); %llu units compiled\n",
              o.outPath.c_str(), seconds, static_cast<unsigned long long>(frames), st->numChannels, cfg.sampleRate,
              st->wallSeconds, st->realtimeFactor, static_cast<unsigned long long>(ls.unitCompiles));
  return 0;
}

}  // namespace pq::app
