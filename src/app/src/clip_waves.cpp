// SX.4: the rendered waveforms' source (pq/app/clip_waves.h).
#include "pq/app/clip_waves.h"

#include <algorithm>
#include <memory>
#include <thread>

#include "pq/app/project_link.h"

namespace pq::app {

namespace {

views::ClipWaveFn sourceOver(std::shared_ptr<media::SamplePool> owned, media::SamplePool* pool, ClipRenderSettings base) {
  return [owned = std::move(owned), pool, base](const doc::Project& p, const views::ClipWaveRequest& q)
             -> Result<std::vector<std::vector<float>>> {
    ClipRenderSettings s = base;
    s.sampleRate = q.config.sampleRate;
    s.blockFrames = q.config.blockFrames;
    s.envelope = false;
    s.cancel = q.cancel;
    s.threads = clipWaveThreads();  // BR.R
    // BR.V: what the asking view shows first, each finished part handed over.
    s.focusFrom = q.focusFrom;
    s.focusTo = q.focusTo;
    s.focusPoint = q.focusPoint;
    if (q.progress)
      s.progress = [&q](const ClipRenderSettings::Part& part) {
        q.progress(views::ClipWaveRequest::Part{part.totalFrames, part.channels, part.frame0, part.frames, part.planar});
      };
    return renderClipAlone(p, q.clip, q.samplePath, *pool, s);
  };
}

}  // namespace

uint32_t clipWaveThreads() noexcept { return std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u); }

views::ClipWaveFn clipWaveSource(ProjectLink& link) {
  return sourceOver(nullptr, &link.samplePool(), link.clipRenderSettings());
}

views::ClipWaveConfig clipWaveConfig(const ProjectLink& link) {
  const ClipRenderSettings s = link.clipRenderSettings();
  return views::ClipWaveConfig{s.sampleRate, s.blockFrames};
}

views::ClipWaveFn sceneClipWaveSource() {
  auto pool = std::make_shared<media::SamplePool>();
  media::SamplePool* raw = pool.get();
  return sourceOver(std::move(pool), raw, ClipRenderSettings{});
}

}  // namespace pq::app
