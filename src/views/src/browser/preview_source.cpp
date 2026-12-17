// SP.2: the overview loader shared by the browser and the sample picker — see pq/views/browser/preview_source.h.

#include "pq/views/browser/preview_source.h"

#include <filesystem>

#include "pq/views/waveforms.h"

namespace pq::views {

OverviewLoader::~OverviewLoader() {
  if (cancel_) cancel_->store(true, std::memory_order_relaxed);  // a running build ends; the worker joins
  worker_.reset();
}

void OverviewLoader::clear() {
  overview_.reset();
  samples_.reset();
  path_.clear();
  ++gen_;  // a job in flight no longer lands
  if (cancel_) cancel_->store(true, std::memory_order_relaxed);
}

void OverviewLoader::request(ViewContext& ctx, const std::string& path, std::function<void()> onReady) {
  if (path.empty() || path == path_) return;
  overview_.reset();
  samples_.reset();
  path_ = path;
  const uint64_t gen = ++gen_;
  media::OverviewRequest req;
  req.path = std::filesystem::path(std::u8string(path.begin(), path.end()));
  req.cacheDir = ctx.waveforms().sharedCacheDir();  // the app's shared cache (none in tests and scenes)
  req.cacheLimitBytes = req.cacheDir.empty() ? 0 : (1ull << 30);
  if (!ctx.uiPoster()) {  // tests, scenes: here
    if (auto o = media::loadOrBuildOverview(req)) {
      overview_ = *o;
      if (overview_->frames() <= kPreviewSampleFrames)  // WF.1
        if (auto w = media::readSampleWindow(req.path, 0, static_cast<int64_t>(overview_->frames()))) samples_ = *w;
    }
    if (onReady) onReady();
    return;
  }
  // One worker (M5 review H6: it was a detached thread per selection, so holding Down ran N full decodes at once). A
  // newer request makes queued jobs return at once and cancels a running build. (BR.U: at normal priority — in
  // Windows' background mode the preview's waveform did not appear while the cores were busy.)
  if (!worker_) worker_ = std::make_unique<media::AnalysisWorker>();
  if (cancel_) cancel_->store(true, std::memory_order_relaxed);
  cancel_ = std::make_shared<std::atomic<bool>>(false);
  worker_->post([req, gen, cancel = cancel_, post = ctx.uiPoster(), alive = std::weak_ptr<char>(life_), this,
                 onReady = std::move(onReady)] {
    if (cancel->load(std::memory_order_relaxed)) return;  // a newer request came first
    auto o = media::loadOrBuildOverview(req, {}, cancel.get());
    if (!o || cancel->load(std::memory_order_relaxed)) return;
    media::SampleWindowPtr samples;  // WF.1: a short sample's frames (the strip draws them)
    if ((*o)->frames() <= kPreviewSampleFrames)
      if (auto w = media::readSampleWindow(req.path, 0, static_cast<int64_t>((*o)->frames()))) samples = *w;
    post([o = *o, samples, gen, alive, this, onReady] {
      if (!alive.lock() || gen != gen_) return;
      overview_ = o;
      samples_ = samples;
      if (onReady) onReady();
    });
  });
}

}  // namespace pq::views
