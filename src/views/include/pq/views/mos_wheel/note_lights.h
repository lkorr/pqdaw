#pragma once

// What shows the notes that sound in a tuning (TU.2; TW.2b took it out of MosCircle, so that the tuning ring glows the same
// way): NoteLights is what CircleNotes tells about them, NoteGlows their envelopes (the MOS explorer's: attack 15 ms, decay
// 100 ms, sustain 1, a perceptual release of 1.5 s) as a level and a colour per degree.
//
// UI thread only.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "pq/ui/color.h"

namespace pq::views {

class NoteLights {
public:
  // A note sounds: `degree` is any degree index of the tuning shown (wrapped by its notes per equave), `hz` its frequency (its
  // colour). The same `id` again restarts that note. `holdSeconds` > 0: it releases by itself that long after its onset.
  virtual void noteOn(uint64_t id, int64_t degree, double hz, double holdSeconds = 0.0) = 0;
  virtual void noteOff(uint64_t id) = 0;  // its release starts (no-op for an unknown or released id)

protected:
  ~NoteLights() = default;
};

class NoteGlows {
public:
  static constexpr double kAttack = 0.015, kDecay = 0.1, kRelease = 1.5;
  static constexpr float kSustain = 1.0f;

  void on(uint64_t id, int64_t degree, ui::Rgba colour, double holdSeconds) {
    std::erase_if(glows_, [id](const Glow& g) { return g.id == id; });
    Glow g;
    g.id = id;
    g.rawDegree = degree;
    g.colour = colour;
    g.hold = holdSeconds;
    glows_.push_back(g);
  }
  // Whether a note begins its release (frames are due).
  bool off(uint64_t id) noexcept {
    bool any = false;
    for (Glow& g : glows_)
      if (g.id == id && g.held) {
        g.held = false;
        g.releasePending = true;
        any = true;
      }
    return any;
  }
  void allOff() noexcept {
    for (Glow& g : glows_)
      if (g.held) {
        g.held = false;
        g.releasePending = true;
      }
  }
  bool empty() const noexcept { return glows_.empty(); }
  bool held(uint64_t id) const noexcept {
    for (const Glow& g : glows_)
      if (g.id == id) return g.held;
    return false;
  }

  // The envelopes at `now` over `n` degrees: per degree the brightest of its notes; finished notes are dropped. True while one
  // still moves (an onset or a release): a held note at its sustain is steady and needs no frames, and one with a hold says in
  // wake() when it releases (SW.6).
  bool step(double now, int32_t n) {
    level_.assign(static_cast<size_t>(std::max(0, n)), 0.0f);
    colour_.assign(level_.size(), 0);
    for (Glow& g : glows_) {
      if (g.start < 0.0) g.start = now;
      if (g.held && g.hold > 0.0 && now - g.start >= g.hold) {
        g.held = false;
        g.releasePending = true;
      }
      if (g.releasePending) {
        g.releasePending = false;
        g.releaseStart = now;
        g.releaseLevel = g.lastEnv > 0.0f ? g.lastEnv : kSustain;
      }
    }
    bool moving = false;
    wake_ = -1.0;
    std::erase_if(glows_, [&](Glow& g) {
      const double el = now - g.start;
      float env;
      if (el < kAttack) env = static_cast<float>(el / kAttack);
      else if (el < kAttack + kDecay) env = 1.0f - (1.0f - kSustain) * static_cast<float>((el - kAttack) / kDecay);
      else env = kSustain;
      if (!g.held) {
        const double t = (now - g.releaseStart) / kRelease;
        if (t >= 1.0) return true;
        // The perceptual brightness of the audio's exponential decay, tapered to zero over the tail.
        env = g.releaseLevel * static_cast<float>(std::pow(std::pow(0.001, t), 0.3) * (1.0 - t * t));
      }
      if (g.held) g.lastEnv = env;
      if (!g.held && env < 0.005f) return true;
      if (!g.held || el < kAttack + kDecay) {
        moving = true;
      } else if (g.hold > 0.0) {
        const double left = g.start + g.hold - now;
        if (wake_ < 0.0 || left < wake_) wake_ = left;
      }
      if (n > 0) {
        const auto d = static_cast<size_t>(((g.rawDegree % n) + n) % n);
        if (env > level_[d]) {
          level_[d] = env;
          colour_[d] = g.colour;
        }
      }
      return false;
    });
    return moving;
  }

  // As of the last step().
  double wake() const noexcept { return wake_; }  // > 0: seconds until the next timed hold releases
  bool lit() const noexcept {
    return std::any_of(level_.begin(), level_.end(), [](float v) { return v > 0.0f; });
  }
  float level(int32_t degree) const noexcept {
    return degree >= 0 && static_cast<size_t>(degree) < level_.size() ? level_[static_cast<size_t>(degree)] : 0.0f;
  }
  ui::Rgba colour(int32_t degree) const noexcept {
    return degree >= 0 && static_cast<size_t>(degree) < colour_.size() ? colour_[static_cast<size_t>(degree)] : 0;
  }

private:
  struct Glow {
    uint64_t id = 0;
    int64_t rawDegree = 0;       // as given (re-wrapped when the degree count changes)
    ui::Rgba colour = 0;
    double start = -1.0;         // frame time of the onset (−1: stamped at the next frame)
    double releaseStart = -1.0;  // frame time the release began
    double hold = 0.0;           // > 0: releases by itself this long after the onset
    float releaseLevel = 1.0f, lastEnv = 0.0f;
    bool held = true;
    bool releasePending = false;  // off() before the onset was stamped
  };
  std::vector<Glow> glows_;
  std::vector<float> level_;
  std::vector<ui::Rgba> colour_;
  double wake_ = -1.0;
};

}  // namespace pq::views
