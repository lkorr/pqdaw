#pragma once

// VS.52: what a chain of effects adds to a sound, as a sound: to be heard alone (pq/engine/added_solo.h).
//
//     added = after - g · before
//
// The picture has the same difference (chain_fit.h), but there a gain per third of an octave is taken out, so an EQ adds nothing.
// Here it is ONE gain for all of a channel's frequencies: what an EQ changed is heard.
//   g        what most of the channel's pitches went through: the middle one of the gains of its bands, by how many octaves each
//            has and how alike it is before and after, not by how loud it is. (By loudness a shelf in the bass would be the gain,
//            and one would hear all the rest turned down instead of the bass.) What changes more than half of the octaves that
//            sound is the gain: of a shelf that lifts all but the bass one hears the bass that is missing. Averaged over
//            ChainFit::kSeconds; times one gain per hop for both channels and all bands, as the picture has it: a fader that moves
//            and what a compressor does to everything alike are taken out too.
//   before   turned, band by band, by the chain's phase where it is one (y is x turned; not where a reverb is added). The
//            half-bands of an oversampled device (oversample.h) turn the treble by about a radian at 15 kHz: without this its
//            dry sound would be left at -10 dB there. So a band is a third of an octave, but no wider than kMostBins: over a wide
//            one the phase turns too far to be one. A part of a frame of latency is such a phase too.
// So a volume, a pan, a turned polarity: silence. An EQ: the changed band, a cut as much as a boost. A reverb or an echo: the tail.
// A drive: its harmonics, and what it squashed at the peaks. A chorus: the wet part.
//
// kFrame frames at a time (Hann, four over each other; what comes out of two equal sounds is zero), so it comes that much later. It
// begins with the first full frame: one that is half silence is a sound cut in two, whose edge lies in every band, as loud as the two
// sounds were just there, and is taken for the chain's gain for a second.
// One thread. hop() is RT-safe: three transforms (ComplexFft) and a few sums over 1024 bins, every kHop frames.

#include <array>
#include <cstdint>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/fft.h"

namespace pq::dsp {

class ChainSolo {
public:
  static constexpr uint32_t kFrame = 2048, kHop = kFrame / 4;

  explicit ChainSolo(double sampleRate);  // allocates
  void restart() noexcept;                // RT-safe: nothing heard yet, nothing known

  // The next kHop frames before and after the chain, of the same moment of the sound (the chain's latency taken out, to a frame).
  // `added`: the kHop frames that are done now; they begin kFrame - kHop frames before the given ones. RT-safe.
  void hop(const float* const before[2], const float* const after[2], float* const added[2]) noexcept;

  // What was taken out of a channel in the newest hop.
  float gain(uint32_t c) const noexcept { return g_[c] * now_; }

private:
  static constexpr uint32_t kBins = kFrame / 2;
  static constexpr size_t kMostBands = 56;  // (37 at 48 kHz)
  struct Lanes {  // a spectrum, left and right apart: kBins each
    AlignedBuffer<float> v = AlignedBuffer<float>(size_t{4} * kBins);
    float* at(uint32_t i) noexcept { return v.data() + size_t{i} * kBins; }  // left re, im, right re, im
    const float* at(uint32_t i) const noexcept { return v.data() + size_t{i} * kBins; }
    float top[2] = {};  // the bin at half the rate
  };
  static void take(AlignedBuffer<float>& last, const float* const in[2]) noexcept;
  void spectrum(const AlignedBuffer<float>& last, Lanes& out) noexcept;
  void cross() noexcept;
  bool learn() noexcept;
  void turn() noexcept;
  void middle(uint32_t c) noexcept;
  void subtract() noexcept;
  void sound(float* const added[2]) noexcept;

  ComplexFft fft_{kFrame};
  AlignedBuffer<float> window_{size_t{2} * kFrame}, z_{size_t{2} * kFrame}, re_{kFrame}, im_{kFrame};
  AlignedBuffer<float> before_{size_t{2} * kFrame}, after_{size_t{2} * kFrame}, sum_{size_t{2} * kFrame};  // the last kFrame frames, L and R in turn
  Lanes x_, y_;                // before; after, then what is left of it
  std::vector<uint32_t> edge_;  // the bands' middles, with the first bin before and the last one behind them
  AlignedBuffer<float> up_{kBins};  // a bin's share of the band above it
  std::array<double, kMostBands> octaves_{};  // how wide a band is
  uint32_t bands_ = 0;
  uint32_t missing_ = kFrame / kHop - 1;  // hops until the first frame is full
  double coef_ = 0.0, slow_ = 0.0, heard_ = 0.0;
  float now_ = 1.0f;                   // the gain of this hop
  std::array<float, 2> g_{1.0f, 1.0f};
  struct Band {
    std::array<float, 2> xx{}, yy{}, re{}, im{};     // this hop's: |x|², |y|², y · conj x
    std::array<double, 2> sxx{}, sre{}, sim{};       // their averages
    std::array<double, 2> hr{1.0, 1.0}, hi{};        // the gain and phase they give
    std::array<double, 2> pxx{}, pyy{}, pre{}, pim{};  // averages over longer, for the phase
    std::array<double, 2> alike{};                   // 1: y is x, but for a gain and a phase; 0: nothing of it
    std::array<float, 2> ur{1.0f, 1.0f}, ui{};       // the phase that is taken out
    float usual = 0.0f;
  };
  std::array<Band, kMostBands> band_;
};

}  // namespace pq::dsp
