#include "pq/speech/segmenter.h"

#include <algorithm>
#include <cmath>

namespace pq::speech {

void Segmenter::push(std::span<const float> samples, std::vector<Phrase>& out) {
  if (!pending_.empty()) {
    const size_t take = std::min(kFrame - pending_.size(), samples.size());
    pending_.insert(pending_.end(), samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(take));
    samples = samples.subspan(take);
    if (pending_.size() < kFrame) return;
    frame(std::span<const float, kFrame>(pending_.data(), kFrame), out);
    pending_.clear();
  }
  for (; samples.size() >= kFrame; samples = samples.subspan(kFrame)) frame(samples.first<kFrame>(), out);
  pending_.assign(samples.begin(), samples.end());
}

void Segmenter::frame(std::span<const float, kFrame> x, std::vector<Phrase>& out) {
  double sum = 0.0;
  for (const float v : x) sum += static_cast<double>(v) * static_cast<double>(v);
  levelDb_ = static_cast<float>(10.0 * std::log10(sum / static_cast<double>(kFrame) + 1e-12));
  recent_[recentAt_] = levelDb_;
  recentAt_ = (recentAt_ + 1) % kFloorFrames;
  recentCount_ = std::min(recentCount_ + 1, kFloorFrames);
  const float floorDb = std::clamp(*std::min_element(recent_.begin(), recent_.begin() + static_cast<std::ptrdiff_t>(recentCount_)), -69.0f, -35.0f);
  const bool voice = levelDb_ > floorDb + 9.0f;

  samples_.insert(samples_.end(), x.begin(), x.end());
  levels_.push_back(levelDb_);
  if (voice) {
    ++voiced_;
    lastVoice_ = levels_.size();
  }
  if (voiced_ == 0) {  // silence: only the pre-roll is kept
    if (levels_.size() > kPreRoll) {
      samples_.erase(samples_.begin(), samples_.begin() + kFrame);
      levels_.erase(levels_.begin());
    }
    return;
  }
  if (levels_.size() - lastVoice_ >= kPause) {
    if (voiced_ >= kMinVoiced) emit(lastVoice_ + kTail, out);
    else emit(0, out);  // a click: forgotten, the end of it is the next pre-roll
  } else if (levels_.size() >= kMaxFrames) {
    const auto from = levels_.end() - static_cast<std::ptrdiff_t>(kCutWindow);
    emit(static_cast<size_t>(std::min_element(from, levels_.end()) - levels_.begin()) + 1, out);
  }
}

void Segmenter::emit(size_t frames, std::vector<Phrase>& out) {
  if (frames > 0) out.emplace_back(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(frames * kFrame));
  const bool paused = levels_.size() - lastVoice_ >= kPause;
  // After a pause only the pre-roll is left; after a cut everything behind it is the next phrase's start.
  const size_t drop = paused ? std::max(frames, levels_.size() - std::min(levels_.size(), kPreRoll)) : frames;
  samples_.erase(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(drop * kFrame));
  levels_.erase(levels_.begin(), levels_.begin() + static_cast<std::ptrdiff_t>(drop));
  // A cut phrase goes on: what follows counts as voice, so that a last word shorter than kMinVoiced is kept.
  voiced_ = paused || levels_.empty() ? 0 : kMinVoiced;
  lastVoice_ = voiced_ == 0 ? 0 : levels_.size();
}

void Segmenter::finish(std::vector<Phrase>& out) {
  if (voiced_ > 0 && !pending_.empty()) samples_.insert(samples_.end(), pending_.begin(), pending_.end());
  if (voiced_ >= kMinVoiced) out.push_back(std::move(samples_));
  *this = Segmenter{};
}

}  // namespace pq::speech
