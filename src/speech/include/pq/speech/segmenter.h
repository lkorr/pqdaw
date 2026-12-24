#pragma once

// Cuts a 16 kHz mono microphone stream into phrases at the speaker's pauses (DC.1), so text appears while they talk.
//
// Every 20 ms frame's level is compared with the room: the quietest frame of the last 3 s is the noise floor, a frame
// 9 dB above it (and above -60 dBFS) is voice. A phrase starts 0.3 s before its first voice, ends after a pause of
// 0.7 s and keeps 0.25 s of it; less than 0.2 s of voice in all (a click, a key) is no phrase. Someone who does not pause is
// cut after 20 s at the quietest frame of the last 4 s, so no word is split and nothing is lost. A phrase knows how long the
// pause before it was (DC.2): a thought may go on behind a short one.
//
// Pure logic, no threads. Not for the audio engine: a phrase allocates.

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace pq::speech {

inline constexpr uint32_t kSampleRate = 16000;  // what the recogniser takes

class Segmenter {
public:
  static constexpr size_t kFrame = 320;  // 20 ms
  struct Phrase {
    std::vector<float> samples;
    // Seconds without voice since the phrase before it, about 0 where that one was cut; infinite: there was none.
    float pause = std::numeric_limits<float>::infinity();
  };

  // Appends the phrases that ended within `samples` to `out`.
  void push(std::span<const float> samples, std::vector<Phrase>& out);
  // The microphone stops: the phrase under way, if there is one.
  void finish(std::vector<Phrase>& out);

  float levelDb() const noexcept { return levelDb_; }  // the last frame, dBFS (RMS)
  bool speaking() const noexcept { return voiced_ > 0; }

private:
  static constexpr size_t kFloorFrames = 150, kPreRoll = 15, kPause = 35, kTail = 12, kMinVoiced = 10, kMaxFrames = 1000,
                          kCutWindow = 200;
  void frame(std::span<const float, kFrame> x, std::vector<Phrase>& out);
  void emit(size_t frames, std::vector<Phrase>& out);  // the first `frames` frames as a phrase; the rest stays

  std::vector<float> pending_;   // less than a frame, between two pushes
  std::vector<float> samples_;   // the pre-roll, then the phrase
  std::vector<float> levels_;    // one per frame of samples_
  std::array<float, kFloorFrames> recent_{};
  size_t recentCount_ = 0, recentAt_ = 0;
  size_t voiced_ = 0;     // voiced frames in samples_; 0 = no phrase under way
  size_t lastVoice_ = 0;  // the frame after the last voiced one
  float levelDb_ = -120.0f;
  static constexpr uint64_t kNever = ~uint64_t{0};
  float pauseBefore() const noexcept;
  uint64_t now_ = 0;           // frames so far
  uint64_t begins_ = 0;        // the first voiced frame of the phrase under way
  uint64_t ended_ = kNever;    // the frame after the last voiced one of the phrase before it
};

}  // namespace pq::speech
