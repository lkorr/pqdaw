#pragma once

// SP.2: the audition shared by the browser (BrowserPanel) and the Tab sample picker (SamplePicker): what the preview
// strip (views/src/browser/browser_parts.h Waveform / PreviewStrip) draws and drives — the auditioned sample's overview
// and short-sample frames, its length and playhead, scrub, the Library's preview switches — and the overview loader
// both use (one worker, the newest request wins, results through the context's UI poster; without a poster — tests,
// scenes — loaded at once).
//
// UI thread only (the loader's worker apart).

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "pq/media/waveform.h"
#include "pq/views/view_context.h"

namespace pq::views {

class PreviewSource {
public:
  virtual ~PreviewSource() = default;
  virtual ViewContext& previewContext() const = 0;
  virtual const media::WaveformOverview* previewOverview() const noexcept = 0;
  virtual const media::SampleWindow* previewSamples() const noexcept = 0;
  virtual bool hasPreviewItem() const noexcept = 0;  // a sample is selected / auditioned (else the strip says so)
  virtual double previewLength() const noexcept = 0;  // seconds (0: none)
  virtual double previewPosition() = 0;               // seconds (< 0: not playing)
  virtual void scrubTo(double seconds) = 0;
  virtual bool previewOn() const noexcept = 0;
  virtual void setPreviewOn(bool on) = 0;
  virtual bool sync() const noexcept = 0;
  virtual void setSync(bool on) = 0;
  // What the empty waveform says.
  virtual std::string_view previewHint() const noexcept { return "Select a sample to preview it"; }
};

// The overview of the auditioned file (and, at most kPreviewSampleFrames long, its frames: WF.1).
class OverviewLoader {
public:
  inline static constexpr uint64_t kPreviewSampleFrames = uint64_t{1} << 19;
  OverviewLoader() = default;
  ~OverviewLoader();  // cancels and joins the worker
  OverviewLoader(const OverviewLoader&) = delete;
  OverviewLoader& operator=(const OverviewLoader&) = delete;
  // Starts loading `path` (the same path again: nothing); `onReady` runs on the UI thread once it arrived (not for a
  // request a newer one or clear() replaced).
  void request(ViewContext& ctx, const std::string& path, std::function<void()> onReady);
  void clear();
  const media::WaveformOverview* overview() const noexcept { return overview_.get(); }
  const media::SampleWindow* samples() const noexcept { return samples_.get(); }
  const std::string& path() const noexcept { return path_; }

private:
  media::OverviewPtr overview_;
  media::SampleWindowPtr samples_;
  std::string path_;
  uint64_t gen_ = 0;
  std::shared_ptr<std::atomic<bool>> cancel_;  // the newest job's flag
  std::unique_ptr<media::AnalysisWorker> worker_;
  std::shared_ptr<char> life_ = std::make_shared<char>();
};

}  // namespace pq::views
